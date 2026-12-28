// SPDX-License-Identifier: GPL-2.0-or-later
// Detection logic. No Windows or OBS code in here, so it can be tested on its own.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mutealarm {

// Decides whether someone is talking, from mono samples. Time is counted in samples, never read from a clock.
//
// A frame counts as voice when it is loud enough (absolute level and distance from the background) and has a pitch in
// the range of a human voice. Clicks, breathing and most coughs have no lasting pitch. Talking means voice frames kept
// coming for the whole hold time, with the level moving the way speech does.
class SpeechDetector {
public:
	struct Config {
		float min_level_db = -50.0f; // quieter than this is never talking
		float hold_ms = 800.0f;      // how long someone must talk before it counts
	};

	void configure(const Config &config) { config_ = config; }
	void reset(uint32_t sample_rate);
	void process(const float *mono, size_t count);
	bool talking() const { return talking_; }
	float level_db() const { return level_db_; }

private:
	struct Biquad {
		float b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
		float run(float x);
	};
	static Biquad make_filter(double rate, double freq, double q, bool highpass);
	void analyse_window();
	bool has_pitch(float &energy_db) const;
	void end_run();

	Config config_;
	uint32_t rate_ = 0;
	Biquad highpass_, lowpass1_, lowpass2_;
	uint32_t decimation_ = 1, decimation_pos_ = 0;
	std::vector<float> window_;
	size_t window_fill_ = 0, hop_ = 0;
	float hop_ms_ = 20.0f;
	size_t lag_min_ = 0, lag_max_ = 0;

	std::array<float, 150> history_{}; // about 3 s of levels, for the background estimate
	size_t history_pos_ = 0, history_len_ = 0;

	bool in_run_ = false, talking_ = false;
	float run_ms_ = 0, last_voice_ms_ = 0, voice_ms_ = 0;
	double level_sum_ = 0, level_sq_ = 0;
	uint32_t level_n_ = 0, streak_ = 0;
	float level_db_ = -120.0f;
};

// Reports a mic that has sent nothing but zeros for a while, which is what its mute button looks like. A mic that is
// on never does that: even in a quiet room there is a trace of noise, although it can be fainter than -150 dB.
class SilenceDetector {
public:
	void reset(uint32_t sample_rate);
	void process(const float *mono, size_t count);
	bool silent() const { return rate_ && quiet_samples_ >= rate_ * 3ull / 2; }

private:
	uint32_t rate_ = 0;
	uint64_t quiet_samples_ = 0;
};

enum class MuteReason { None, Obs, Windows, Button };
enum class Feed { None, Primary, Backup };

struct MuteInputs {
	bool obs_muted = false;     // muted in the OBS mixer, or by push-to-talk / push-to-mute
	bool windows_muted = false; // the device is muted in Windows
	bool button_silent = false; // the device sends digital silence although Windows says it is on
	bool has_backup = false;    // a second mic is set up for listening
};
struct MuteDecision {
	MuteReason reason = MuteReason::None;
	Feed feed = Feed::None; // where speech can still be heard
};
MuteDecision decide_mute(const MuteInputs &in);

// Turns "muted" and "talking" into single alarms with a cooldown.
class AlarmGate {
public:
	void set_cooldown_ms(uint64_t ms) { cooldown_ms_ = ms; }
	bool update(uint64_t now_ms, bool muted, bool talking);
	// Call while the alarm is sounding, so the cooldown starts when it ends.
	void still_playing(uint64_t now_ms) { last_ms_ = now_ms; }

private:
	uint64_t cooldown_ms_ = 10000, last_ms_ = 0;
	bool fired_ = false;
};

// One writer, one reader, no locks, no allocation after construction. A full ring drops new samples.
class SampleRing {
public:
	explicit SampleRing(size_t capacity) : data_(capacity) {}
	size_t space() const { return data_.size() - (write_.load(std::memory_order_relaxed) - read_.load(std::memory_order_acquire)); }
	// Writer: the mean of the given planes, or false if it does not fit.
	bool push_mix(const float *const *planes, size_t channels, size_t frames);
	size_t pop(float *out, size_t max);
	void discard();

private:
	std::vector<float> data_;
	std::atomic<size_t> write_{0}, read_{0};
};

} // namespace mutealarm
