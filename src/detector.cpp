// SPDX-License-Identifier: GPL-2.0-or-later
#include "detector.hpp"
#include <algorithm>
#include <cmath>

namespace mutealarm {

static constexpr double kPi = 3.14159265358979323846;
static constexpr float kAboveBackgroundDb = 9.0f; // voice must stand out from the background by this much
static constexpr float kPitchStrength = 0.55f;    // 1 = perfectly periodic, noise stays well below 0.4
static constexpr float kMaxGapMs = 700.0f;        // a longer pause ends the sentence
static constexpr float kRecentMs = 200.0f;       // only report talking while the voice is there, not in a pause
static constexpr uint32_t kMinStreak = 5;         // voice frames in a row; a key press rings for less than that
static constexpr float kMinVoiceShare = 0.30f;    // share of voice frames within the sentence
static constexpr float kMinLevelSpreadDb = 1.5f;  // speech goes up and down; a steady tone does not

float SpeechDetector::Biquad::run(float x)
{
	const float y = b0 * x + z1;
	z1 = b1 * x - a1 * y + z2;
	z2 = b2 * x - a2 * y;
	return y;
}

SpeechDetector::Biquad SpeechDetector::make_filter(double rate, double freq, double q, bool highpass)
{
	const double w = 2 * kPi * freq / rate, c = std::cos(w), alpha = std::sin(w) / (2 * q), a0 = 1 + alpha;
	const double side = highpass ? (1 + c) / 2 : (1 - c) / 2;
	Biquad f;
	f.b0 = f.b2 = (float)(side / a0);
	f.b1 = (float)((highpass ? -2 : 2) * side / a0);
	f.a1 = (float)(-2 * c / a0);
	f.a2 = (float)((1 - alpha) / a0);
	return f;
}

void SpeechDetector::reset(uint32_t sample_rate)
{
	if (sample_rate != rate_) {
		rate_ = sample_rate;
		decimation_ = std::max(1u, rate_ / 8000);
		const double rate = (double)rate_ / decimation_;
		hop_ = (size_t)(rate * 0.020);
		hop_ms_ = (float)(1000.0 * hop_ / rate);
		window_.assign(hop_ * 2, 0.0f);
		lag_min_ = (size_t)(rate / 400);
		lag_max_ = (size_t)(rate / 75);
	}
	highpass_ = make_filter(rate_, 90, 0.707, true);
	lowpass1_ = make_filter(rate_, 1200, 0.541, false);
	lowpass2_ = make_filter(rate_, 1200, 1.307, false);
	decimation_pos_ = 0;
	window_fill_ = 0;
	history_pos_ = history_len_ = 0;
	level_db_ = -120.0f;
	streak_ = 0;
	end_run();
}

void SpeechDetector::end_run()
{
	in_run_ = talking_ = false;
	run_ms_ = last_voice_ms_ = voice_ms_ = 0;
	level_sum_ = level_sq_ = 0;
	level_n_ = 0;
}

void SpeechDetector::process(const float *mono, size_t count)
{
	if (!rate_)
		return;
	for (size_t i = 0; i < count; i++) {
		const float x = std::isfinite(mono[i]) ? std::clamp(mono[i], -8.0f, 8.0f) : 0.0f;
		// The tiny offset keeps the filters out of slow denormal numbers during silence.
		const float y = lowpass2_.run(lowpass1_.run(highpass_.run(x + 1e-12f)));
		if (++decimation_pos_ < decimation_)
			continue;
		decimation_pos_ = 0;
		window_[window_fill_++] = y;
		if (window_fill_ == window_.size()) {
			analyse_window();
			std::copy(window_.begin() + hop_, window_.end(), window_.begin());
			window_fill_ -= hop_;
		}
	}
}

bool SpeechDetector::has_pitch(float &energy_db) const
{
	const size_t n = window_.size();
	double energy = 0;
	for (float v : window_)
		energy += (double)v * v;
	energy_db = (float)std::max(-120.0, 10 * std::log10(energy / n + 1e-12));

	float floor_db = energy_db;
	for (size_t i = 0; i < history_len_; i++)
		floor_db = std::min(floor_db, history_[i]);
	if (energy_db < std::max(config_.min_level_db, floor_db + kAboveBackgroundDb))
		return false;

	for (size_t lag = lag_min_; lag <= lag_max_; lag++) {
		float ab = 0, aa = 1e-12f, bb = 1e-12f;
		for (size_t i = 0; i + lag < n; i++) {
			ab += window_[i] * window_[i + lag];
			aa += window_[i] * window_[i];
			bb += window_[i + lag] * window_[i + lag];
		}
		if (ab > 0 && ab * ab > kPitchStrength * kPitchStrength * aa * bb)
			return true;
	}
	return false;
}

void SpeechDetector::analyse_window()
{
	streak_ = has_pitch(level_db_) ? streak_ + 1 : 0;
	const bool voice = streak_ >= kMinStreak;
	history_[history_pos_] = level_db_;
	history_pos_ = (history_pos_ + 1) % history_.size();
	history_len_ = std::min(history_len_ + 1, history_.size());

	if (in_run_)
		run_ms_ += hop_ms_;
	else if (voice)
		in_run_ = true;
	if (!in_run_)
		return;
	if (voice) {
		last_voice_ms_ = run_ms_;
		voice_ms_ += streak_ == kMinStreak ? hop_ms_ * kMinStreak : hop_ms_;
		level_sum_ += level_db_;
		level_sq_ += (double)level_db_ * level_db_;
		level_n_++;
	} else if (run_ms_ - last_voice_ms_ > kMaxGapMs) {
		end_run();
		return;
	}
	const double mean = level_sum_ / level_n_;
	const double spread = std::sqrt(std::max(0.0, level_sq_ / level_n_ - mean * mean));
	talking_ = last_voice_ms_ >= config_.hold_ms && run_ms_ - last_voice_ms_ <= kRecentMs && voice_ms_ >= kMinVoiceShare * run_ms_ &&
		   spread >= kMinLevelSpreadDb;
}

void SilenceDetector::reset(uint32_t sample_rate)
{
	rate_ = sample_rate;
	quiet_samples_ = 0;
}

void SilenceDetector::process(const float *mono, size_t count)
{
	for (size_t i = 0; i < count; i++)
		quiet_samples_ = mono[i] != 0.0f ? 0 : quiet_samples_ + 1;
}

MuteDecision decide_mute(const MuteInputs &in)
{
	const Feed backup = in.has_backup ? Feed::Backup : Feed::None;
	if (in.windows_muted)
		return {MuteReason::Windows, backup};
	if (in.button_silent)
		return {MuteReason::Button, backup};
	if (in.obs_muted)
		return {MuteReason::Obs, Feed::Primary};
	return {};
}

bool AlarmGate::update(uint64_t now_ms, bool muted, bool talking)
{
	if (!muted || !talking || (fired_ && now_ms - last_ms_ < cooldown_ms_))
		return false;
	fired_ = true;
	last_ms_ = now_ms;
	return true;
}

bool SampleRing::push_mix(const float *const *planes, size_t channels, size_t frames)
{
	if (!channels || frames > space())
		return false;
	const size_t start = write_.load(std::memory_order_relaxed), size = data_.size();
	const float scale = 1.0f / (float)channels;
	for (size_t i = 0; i < frames; i++) {
		float sum = 0;
		for (size_t c = 0; c < channels; c++)
			sum += planes[c][i];
		data_[(start + i) % size] = sum * scale;
	}
	write_.store(start + frames, std::memory_order_release);
	return true;
}

size_t SampleRing::pop(float *out, size_t max)
{
	const size_t start = read_.load(std::memory_order_relaxed);
	const size_t count = std::min(max, write_.load(std::memory_order_acquire) - start);
	for (size_t i = 0; i < count; i++)
		out[i] = data_[(start + i) % data_.size()];
	read_.store(start + count, std::memory_order_release);
	return count;
}

void SampleRing::discard()
{
	read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
}

} // namespace mutealarm
