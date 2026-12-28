// SPDX-License-Identifier: GPL-2.0-or-later
// Helper for testing in a real OBS. Devices are named by a part of their name. Nothing is recorded to disk.
//   audiotool list                          active devices, their ids and mute state
//   audiotool idle <render|capture> <dev>   exit code 0 when no program is using the device
//   audiotool mute <dev> <0|1>              mute or unmute a mic in Windows, prints the old state
//   audiotool play <dev> <16-bit wav>       play a file
//   audiotool heard <dev> <seconds> <db>    prints every stretch of sound louder than <db> on an output, with clock times
//   audiotool listen <dev> <seconds> <db>   shows the level and whether the detector calls it talking
//   audiotool cpu <pid> <seconds>           CPU use of the plugin's thread and memory of the process
#include "../src/audio_win.hpp"
#include "../src/detector.hpp"
#include <audiopolicy.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace mutealarm;

static ComPtr<IMMDevice> pick(bool capture, const char *part)
{
	Devices devices;
	for (const DeviceInfo &d : devices.list(capture))
		if (d.name.find(part) != std::string::npos)
			return devices.find(capture, d.id);
	fprintf(stderr, "no device matches %s\n", part);
	exit(3);
}
static double clock_now()
{
	FILETIME t;
	GetSystemTimePreciseAsFileTime(&t);
	return (((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime) - 116444736000000000ull) / 1e7;
}
static int active_sessions(IMMDevice *device)
{
	ComPtr<IAudioSessionManager2> manager;
	ComPtr<IAudioSessionEnumerator> list;
	int count = 0, active = 0;
	device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void **)manager.GetAddressOf());
	manager->GetSessionEnumerator(&list);
	list->GetCount(&count);
	for (int i = 0; i < count; i++) {
		ComPtr<IAudioSessionControl> c;
		AudioSessionState s = AudioSessionStateInactive;
		if (SUCCEEDED(list->GetSession(i, &c)))
			c->GetState(&s);
		active += s == AudioSessionStateActive;
	}
	return active;
}
static int cpu(DWORD pid, double seconds)
{
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0), found = nullptr;
	THREADENTRY32 e{sizeof(e)};
	for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
		HANDLE t = e.th32OwnerProcessID == pid ? OpenThread(THREAD_QUERY_INFORMATION, FALSE, e.th32ThreadID) : nullptr;
		PWSTR name = nullptr;
		if (t && SUCCEEDED(GetThreadDescription(t, &name)) && !wcscmp(name, L"mute-alarm"))
			found = t;
	}
	HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
	PROCESS_MEMORY_COUNTERS_EX m{};
	GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS *)&m, sizeof(m));
	auto busy = [&](bool thread) {
		FILETIME a, b, k, u;
		thread ? GetThreadTimes(found, &a, &b, &k, &u) : GetProcessTimes(process, &a, &b, &k, &u);
		return (((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime)) / 1e7;
	};
	const double t0 = found ? busy(true) : 0, p0 = busy(false), c0 = clock_now();
	Sleep((DWORD)(seconds * 1000));
	const double dt = clock_now() - c0;
	printf("plugin thread %s, %.3f%% of one core; whole OBS %.1f%% of one core; private memory %.1f MB\n",
	       found ? "found" : "not found", found ? 100 * (busy(true) - t0) / dt : 0, 100 * (busy(false) - p0) / dt,
	       m.PrivateUsage / 1048576.0);
	return 0;
}
static int heard(IMMDevice *device, double seconds, double db)
{
	ComPtr<IAudioClient> client;
	ComPtr<IAudioCaptureClient> capture;
	WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 1, 48000, 192000, 4, 32, 0};
	device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)client.GetAddressOf());
	if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
				      AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
					      AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
				      10000000, 0, &f, nullptr)))
		return puts("could not listen"), 1;
	client->GetService(IID_PPV_ARGS(&capture));
	client->Start();
	const float limit = (float)pow(10, db / 20);
	double start = 0, last = 0;
	float peak = 0;
	const double end = clock_now() + seconds;
	while (clock_now() < end) {
		Sleep(10);
		BYTE *p;
		UINT32 n;
		DWORD flags;
		while (capture->GetBuffer(&p, &n, &flags, nullptr, nullptr) == S_OK) {
			for (UINT32 i = 0; i < n && !(flags & AUDCLNT_BUFFERFLAGS_SILENT); i++)
				if (fabsf(((float *)p)[i]) > limit) {
					last = clock_now();
					if (!start)
						start = last;
					peak = fmaxf(peak, fabsf(((float *)p)[i]));
				}
			capture->ReleaseBuffer(n);
		}
		if (start && clock_now() - last > 0.5) {
			printf("%.2f %.2f %.1f\n", start, last, 20 * log10(peak));
			fflush(stdout);
			start = 0, peak = 0;
		}
	}
	if (start)
		printf("%.2f %.2f %.1f\n", start, last, 20 * log10(peak));
	return 0;
}

int main(int argc, char **argv)
{
	auto is = [&](const char *name, int args) { return argc == args + 2 && !strcmp(argv[1], name); };
	(void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if (is("list", 0)) {
		Devices devices;
		for (bool capture : {false, true})
			for (const DeviceInfo &d : devices.list(capture)) {
				ComPtr<IAudioEndpointVolume> v;
				BOOL muted = FALSE;
				auto device = devices.find(capture, d.id);
				device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)v.GetAddressOf());
				v->GetMute(&muted);
				printf("%s\t%s\t%d\t%d\t%s\n", capture ? "capture" : "render", d.id.c_str(), muted,
				       active_sessions(device.Get()), d.name.c_str());
			}
		return 0;
	}
	if (is("idle", 2))
		return active_sessions(pick(!strcmp(argv[2], "capture"), argv[3]).Get()) ? 1 : 0;
	if (is("mute", 2)) {
		ComPtr<IAudioEndpointVolume> v;
		BOOL old = FALSE;
		pick(true, argv[2])->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)v.GetAddressOf());
		v->GetMute(&old);
		printf("%d\n", old);
		return FAILED(v->SetMute(atoi(argv[3]), nullptr));
	}
	if (is("play", 2)) {
		Player player;
		std::string error;
		if (!player.load(argv[3], error) || !player.start(pick(false, argv[2]).Get(), 1.0f, error))
			return puts(error.c_str()), 1;
		while (player.playing()) {
			Sleep(50);
			player.pump();
		}
		return 0;
	}
	if (is("heard", 3))
		return heard(pick(false, argv[2]).Get(), atof(argv[3]), atof(argv[4]));
	if (is("listen", 3)) {
		MicCapture mic;
		SpeechDetector detector;
		std::vector<float> block;
		detector.configure({(float)atof(argv[4]), 800});
		detector.reset(MicCapture::kSampleRate);
		if (!mic.open(pick(true, argv[2]).Get()))
			return puts("could not listen"), 1;
		size_t total = 0;
		const double end = clock_now() + atof(argv[3]);
		while (clock_now() < end && mic.read(block)) {
			detector.process(block.data(), block.size());
			total += block.size();
			float peak = 0;
			for (float v : block)
				peak = fmaxf(peak, fabsf(v));
			printf("%.2f  %6.2f s of audio  %6.1f dB  raw peak %6.1f dB  %s\n", clock_now(),
			       total / (double)MicCapture::kSampleRate, detector.level_db(),
			       peak > 0 ? 20 * log10f(peak) : -999.0f, detector.talking() ? "TALKING" : "");
			Sleep(50);
		}
		return 0;
	}
	if (is("cpu", 2))
		return cpu((DWORD)atoi(argv[2]), atof(argv[3]));
	puts("see the comment at the top of tools/audiotool.cpp");
	return 2;
}
