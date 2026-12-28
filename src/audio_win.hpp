// SPDX-License-Identifier: GPL-2.0-or-later
// Windows audio: finding devices, reading their mute state, listening to a mic and playing the alarm.
// Every class here belongs to one thread. Nothing in here is used on OBS's audio thread.
#pragma once
#include <windows.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <cstdint>
#include <string>
#include <vector>

namespace mutealarm {

using Microsoft::WRL::ComPtr;

// Special ids next to real Windows device ids.
inline constexpr const char *kDefaultDevice = "default";
inline constexpr const char *kCommunicationsDevice = "communications";

struct DeviceInfo {
	std::string id, name;
};

std::string to_utf8(const wchar_t *text);
std::wstring to_wide(const std::string &text);

class Devices {
public:
	std::vector<DeviceInfo> list(bool capture);
	// Looks the device up by id, then by name, because Windows can hand out a new id after replugging.
	ComPtr<IMMDevice> find(bool capture, const std::string &id, const std::string &name = {});
	static DeviceInfo info(IMMDevice *device);

private:
	bool ready();
	ComPtr<IMMDeviceEnumerator> enumerator_;
};

// Listens to a mic without recording it: samples are read into memory, checked and overwritten.
class MicCapture {
public:
	static constexpr uint32_t kSampleRate = 16000;
	bool open(IMMDevice *device);
	void close();
	bool is_open() const { return client_ != nullptr; }
	// Fills `mono` with everything that arrived. Returns false (and closes) when the device went away.
	bool read(std::vector<float> &mono);
	~MicCapture() { close(); }

private:
	ComPtr<IAudioClient> client_;
	ComPtr<IAudioCaptureClient> capture_;
};

class Player {
public:
	// Decodes an MP3, WAV or other file Windows can read. On failure a built-in beep is used and false is returned.
	bool load(const std::string &path, std::string &error);
	bool start(IMMDevice *device, float volume, std::string &error);
	void pump(); // call every 100 ms or so while playing
	void stop();
	bool playing() const { return client_ != nullptr; }
	~Player() { stop(); }

private:
	void load_beep();
	bool decode(const std::wstring &path, std::string &error);

	WAVEFORMATEX format_{};
	std::vector<int16_t> samples_;
	size_t position_ = 0;
	float volume_ = 1.0f;
	uint32_t buffer_frames_ = 0;
	ComPtr<IAudioClient> client_;
	ComPtr<IAudioRenderClient> render_;
};

} // namespace mutealarm
