// SPDX-License-Identifier: GPL-2.0-or-later
// Tests for the detection logic, using made-up sounds only. Run with a WAV file (16-bit) to analyse a recording:
//   test_detector file.wav [min_level_db] [hold_ms]
#include "../src/detector.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <string>
#include <thread>
using namespace mutealarm;

static int failures = 0;
#define CHECK(cond)                                                        \
	do {                                                               \
		if (!(cond)) {                                             \
			printf("  FAILED line %d: %s\n", __LINE__, #cond); \
			failures++;                                        \
		}                                                          \
	} while (0)

static constexpr double PI = 3.14159265358979;
using Sound = std::vector<float>;

static void add(Sound &to, const Sound &s, size_t at)
{
	for (size_t i = 0; i < s.size() && at + i < to.size(); i++)
		to[at + i] += s[i];
}
static Sound noise(int rate, double secs, double rms, unsigned seed = 1)
{
	std::mt19937 g(seed);
	std::normal_distribution<float> n(0, (float)rms);
	Sound s((size_t)(rate * secs));
	for (auto &v : s)
		v = n(g);
	return s;
}
static Sound tone(int rate, double secs, double hz, double amp)
{
	Sound s((size_t)(rate * secs));
	for (size_t i = 0; i < s.size(); i++)
		s[i] = (float)(amp * sin(2 * PI * hz * i / rate));
	return s;
}
// Buzzing pitch with harmonics in syllables of about 4 per second, with unvoiced gaps: close enough to speech.
static Sound speech(int rate, double secs, double pitch, double amp)
{
	Sound s((size_t)(rate * secs));
	std::mt19937 g(7);
	std::normal_distribution<float> n(0, 0.05f);
	double ph = 0;
	for (size_t i = 0; i < s.size(); i++) {
		const double t = (double)i / rate, syl = fmod(t, 0.25) / 0.25;
		ph += 2 * PI * pitch * (1 + 0.12 * sin(2 * PI * 0.7 * t)) / rate;
		double v = 0;
		for (int h = 1; h <= 12; h++)
			v += sin(h * ph) / h;
		const double env = syl < 0.65 ? sin(PI * syl / 0.65) : 0;
		s[i] = (float)(amp * (env * v * 0.5 + (syl >= 0.65 ? n(g) : 0)));
	}
	return s;
}
static Sound typing(int rate, double secs)
{
	Sound s((size_t)(rate * secs));
	std::mt19937 g(3);
	std::normal_distribution<float> n(0, 1);
	std::uniform_real_distribution<double> gap(0.07, 0.16), hz(120, 260);
	for (double t = 0.1; t < secs; t += gap(g)) {
		const double f = hz(g);
		Sound k((size_t)(rate * 0.05));
		for (size_t i = 0; i < k.size(); i++) {
			const double x = (double)i / rate;
			k[i] = (float)(0.25 * n(g) * exp(-x / 0.004) + 0.12 * sin(2 * PI * f * x) * exp(-x / 0.012));
		}
		add(s, k, (size_t)(t * rate));
	}
	return s;
}
// Seconds until talking is first reported, or -1.
static double run(SpeechDetector &d, int rate, const Sound &s, size_t block = 480)
{
	double first = -1;
	for (size_t i = 0; i < s.size(); i += block) {
		d.process(&s[i], std::min(block, s.size() - i));
		if (first < 0 && d.talking())
			first = (double)(i + block) / rate;
	}
	return first;
}
static double detect(int rate, const Sound &s, float hold = 800, float min_db = -45, size_t block = 480)
{
	SpeechDetector d;
	d.configure({min_db, hold});
	d.reset(rate);
	return run(d, rate, s, block);
}

static void speech_is_found()
{
	for (int rate : {16000, 44100, 48000, 96000})
		for (double pitch : {95.0, 140.0, 220.0, 300.0}) {
			const double t = detect(rate, speech(rate, 4, pitch, 0.2));
			printf("  %d Hz, pitch %.0f: %.2f s\n", rate, pitch, t);
			CHECK(t > 0.75 && t < 1.6);
		}
	Sound s = speech(48000, 4, 120, 0.1);
	add(s, noise(48000, 4, 0.01), 0);
	CHECK(detect(48000, s) > 0);
	CHECK(detect(48000, s, 800, -45, 37) > 0); // odd block sizes
}
static void other_sounds_are_ignored()
{
	CHECK(detect(48000, Sound(48000 * 5)) < 0);
	CHECK(detect(48000, noise(48000, 10, 0.1)) < 0);
	CHECK(detect(48000, typing(48000, 20)) < 0);
	CHECK(detect(48000, speech(48000, 6, 120, 0.003)) < 0); // far too quiet
	Sound hum(48000 * 8);                                     // fan or beep that starts after quiet
	add(hum, tone(48000, 6, 150, 0.2), 48000 * 2);
	CHECK(detect(48000, hum) < 0);
	Sound breath = noise(48000, 8, 0.05); // slow noise swells
	for (size_t i = 0; i < breath.size(); i++)
		breath[i] *= (float)pow(sin(PI * i / 48000.0 / 2), 2);
	CHECK(detect(48000, breath) < 0);
	Sound cough(48000 * 6); // two short bursts, partly pitched
	for (double at : {1.0, 1.5}) {
		add(cough, noise(48000, 0.2, 0.2), (size_t)(48000 * at));
		add(cough, speech(48000, 0.15, 180, 0.4), (size_t)(48000 * (at + 0.1)));
	}
	CHECK(detect(48000, cough) < 0);
	CHECK(detect(48000, speech(48000, 0.5, 120, 0.3)) < 0); // one short word
}
static void hold_time_works()
{
	const Sound s = speech(48000, 6, 130, 0.2);
	const double a = detect(48000, s, 300), b = detect(48000, s, 1500), c = detect(48000, s, 3000);
	printf("  hold 0.3/1.5/3.0 s gave %.2f/%.2f/%.2f s\n", a, b, c);
	CHECK(a >= 0.3 && a < 1.0);
	CHECK(b >= 1.5 && b < 2.2);
	CHECK(c >= 3.0 && c < 3.7);
	Sound pause = speech(48000, 0.7, 130, 0.2); // short bits with long pauses never add up
	Sound all(48000 * 8);
	for (int i = 0; i < 5; i++)
		add(all, pause, 48000 * 3 / 2 * i);
	CHECK(detect(48000, all, 1500) < 0);
}
static void talking_ends_and_reset_clears()
{
	SpeechDetector d;
	d.configure({});
	d.reset(48000);
	run(d, 48000, speech(48000, 3, 130, 0.2));
	CHECK(d.talking());
	run(d, 48000, Sound(48000 * 4 / 10)); // a pause is not talking, but the sentence can go on after it
	CHECK(!d.talking());
	CHECK(run(d, 48000, speech(48000, 1, 130, 0.2)) < 0.5 && d.talking());
	run(d, 48000, Sound(48000));
	CHECK(!d.talking());
	run(d, 48000, speech(48000, 3, 130, 0.2));
	CHECK(d.talking());
	d.reset(44100);
	CHECK(!d.talking());
	Sound bad(4800, NAN); // broken samples must not poison the filters
	bad[5] = INFINITY;
	d.process(bad.data(), bad.size());
	CHECK(run(d, 44100, speech(44100, 3, 130, 0.2)) > 0);
}
static void mute_decisions()
{
	auto is = [](MuteInputs in, MuteReason r, Feed f) {
		const MuteDecision d = decide_mute(in);
		return d.reason == r && d.feed == f;
	};
	CHECK(is({}, MuteReason::None, Feed::None));
	CHECK(is({false, false, false, true}, MuteReason::None, Feed::None));
	CHECK(is({true, false, false, false}, MuteReason::Obs, Feed::Primary));
	CHECK(is({true, false, false, true}, MuteReason::Obs, Feed::Primary));
	CHECK(is({false, true, false, false}, MuteReason::Windows, Feed::None));
	CHECK(is({false, true, false, true}, MuteReason::Windows, Feed::Backup));
	CHECK(is({true, true, false, true}, MuteReason::Windows, Feed::Backup)); // both: the main mic is silent
	CHECK(is({false, false, true, true}, MuteReason::Button, Feed::Backup));
	CHECK(is({true, false, true, true}, MuteReason::Button, Feed::Backup));
}
static void cooldown_works()
{
	AlarmGate g;
	g.set_cooldown_ms(10000);
	CHECK(!g.update(0, false, true));
	CHECK(!g.update(0, true, false));
	CHECK(g.update(0, true, true)); // also right after the PC started
	CHECK(!g.update(50, true, true));
	CHECK(!g.update(9999, true, true));
	CHECK(!g.update(9999, false, true)); // unmuting does not restart it
	CHECK(g.update(10000, true, true));
	g.still_playing(12000); // counted from the end of the sound
	CHECK(!g.update(21999, true, true));
	CHECK(g.update(22000, true, true));
}
static void button_silence()
{
	SilenceDetector d;
	CHECK(!d.silent());
	d.reset(48000);
	Sound zero(48000), quiet = noise(48000, 1, 1e-8); // a quiet room through a mixer that turns noise down
	d.process(zero.data(), zero.size());
	CHECK(!d.silent());
	d.process(zero.data(), zero.size());
	CHECK(d.silent());
	d.process(quiet.data(), quiet.size());
	CHECK(!d.silent());
}
static void ring_buffer()
{
	SampleRing r(1000);
	float a[600], b[600], out[1000];
	for (int i = 0; i < 600; i++)
		a[i] = 1, b[i] = 3;
	const float *planes[] = {a, b};
	CHECK(r.push_mix(planes, 2, 600));
	CHECK(!r.push_mix(planes, 2, 600)); // full: dropped, not overwritten
	CHECK(r.pop(out, 1000) == 600 && out[0] == 2 && out[599] == 2);
	CHECK(r.push_mix(planes, 1, 600));
	r.discard();
	CHECK(r.pop(out, 1000) == 0);
	// One thread writes, one reads: nothing lost or reordered.
	SampleRing q(4096);
	constexpr int total = 480000;
	std::thread w([&] {
		float buf[480];
		const float *p = buf;
		for (int n = 0; n < total; n += 480) {
			for (int i = 0; i < 480; i++)
				buf[i] = (float)(n + i);
			while (!q.push_mix(&p, 1, 480))
				std::this_thread::yield();
		}
	});
	int next = 0;
	bool ok = true;
	while (next < total) {
		const size_t n = q.pop(out, 1000);
		for (size_t i = 0; i < n; i++)
			ok &= out[i] == (float)next++;
	}
	w.join();
	CHECK(ok);
}

static int analyse_wav(int argc, char **argv)
{
	std::ifstream f(argv[1], std::ios::binary);
	std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
	if (b.size() < 44 || memcmp(&b[0], "RIFF", 4))
		return puts("not a WAV file"), 2;
	uint16_t ch = 0, bits = 0;
	uint32_t rate = 0;
	Sound s;
	for (size_t p = 12; p + 8 <= b.size();) {
		uint32_t len;
		memcpy(&len, &b[p + 4], 4);
		if (!memcmp(&b[p], "fmt ", 4)) {
			memcpy(&ch, &b[p + 10], 2);
			memcpy(&rate, &b[p + 12], 4);
			memcpy(&bits, &b[p + 22], 2);
		} else if (!memcmp(&b[p], "data", 4) && bits == 16 && ch) {
			for (size_t i = p + 8; i + 2 * ch <= b.size() && i < p + 8 + len; i += 2 * ch) {
				int16_t v;
				memcpy(&v, &b[i], 2);
				s.push_back(v / 32768.0f);
			}
		}
		p += 8 + (size_t)len + (len & 1);
	}
	if (s.empty())
		return puts("no 16-bit audio found"), 2;
	const double t = detect((int)rate, s, argc > 3 ? (float)atof(argv[3]) : 800, argc > 2 ? (float)atof(argv[2]) : -45);
	printf("%s: %.1f s of audio, %s", argv[1], (double)s.size() / rate, t < 0 ? "no talking\n" : "talking after ");
	if (t >= 0)
		printf("%.2f s\n", t);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc > 1)
		return analyse_wav(argc, argv);
	const struct {
		const char *name;
		void (*fn)();
	} tests[] = {{"speech is found", speech_is_found},
		     {"other sounds are ignored", other_sounds_are_ignored},
		     {"hold time works", hold_time_works},
		     {"talking ends and reset clears", talking_ends_and_reset_clears},
		     {"mute decisions", mute_decisions},
		     {"cooldown works", cooldown_works},
		     {"button silence", button_silence},
		     {"ring buffer", ring_buffer}};
	for (auto &t : tests) {
		const int before = failures;
		t.fn();
		printf("%s: %s\n", failures == before ? "ok" : "FAILED", t.name);
	}
	return failures ? 1 : 0;
}
