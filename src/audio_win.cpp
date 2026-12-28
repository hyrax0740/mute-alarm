// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_win.hpp"
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mutealarm {

static constexpr DWORD kConvert = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
static constexpr size_t kMaxAlarmSeconds = 15;

std::string to_utf8(const wchar_t *text)
{
	const int n = text ? WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr) : 0;
	if (n <= 1)
		return {};
	std::string out((size_t)n - 1, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
	return out;
}

std::wstring to_wide(const std::string &text)
{
	const int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
	if (n <= 1)
		return {};
	std::wstring out((size_t)n - 1, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), n);
	return out;
}

static std::string hr_text(const char *what, HRESULT hr)
{
	char buffer[96];
	snprintf(buffer, sizeof(buffer), "%s (error 0x%08lX)", what, (unsigned long)hr);
	return buffer;
}

static WAVEFORMATEX make_format(WORD tag, WORD channels, DWORD rate, WORD bits)
{
	const WORD block = (WORD)(channels * bits / 8);
	return {tag, channels, rate, rate * block, block, bits, 0};
}

bool Devices::ready()
{
	return enumerator_ || SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
							 IID_PPV_ARGS(&enumerator_)));
}

DeviceInfo Devices::info(IMMDevice *device)
{
	DeviceInfo out;
	LPWSTR id = nullptr;
	if (SUCCEEDED(device->GetId(&id))) {
		out.id = to_utf8(id);
		CoTaskMemFree(id);
	}
	ComPtr<IPropertyStore> store;
	PROPVARIANT value;
	PropVariantInit(&value);
	if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) &&
	    SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR)
		out.name = to_utf8(value.pwszVal);
	PropVariantClear(&value);
	return out;
}

std::vector<DeviceInfo> Devices::list(bool capture)
{
	std::vector<DeviceInfo> out;
	ComPtr<IMMDeviceCollection> collection;
	UINT count = 0;
	if (!ready() || FAILED(enumerator_->EnumAudioEndpoints(capture ? eCapture : eRender, DEVICE_STATE_ACTIVE, &collection)) ||
	    FAILED(collection->GetCount(&count)))
		return out;
	for (UINT i = 0; i < count; i++) {
		ComPtr<IMMDevice> device;
		if (SUCCEEDED(collection->Item(i, &device)))
			out.push_back(info(device.Get()));
	}
	return out;
}

ComPtr<IMMDevice> Devices::find(bool capture, const std::string &id, const std::string &name)
{
	ComPtr<IMMDevice> device;
	if (!ready() || id.empty())
		return nullptr;
	if (id == kDefaultDevice || id == kCommunicationsDevice) {
		enumerator_->GetDefaultAudioEndpoint(capture ? eCapture : eRender,
						     id == kDefaultDevice ? eConsole : eCommunications, &device);
		return device;
	}
	DWORD state = 0;
	if (SUCCEEDED(enumerator_->GetDevice(to_wide(id).c_str(), &device)) && SUCCEEDED(device->GetState(&state)) &&
	    state == DEVICE_STATE_ACTIVE)
		return device;
	device.Reset();
	if (!name.empty())
		for (const DeviceInfo &d : list(capture))
			if (d.name == name && SUCCEEDED(enumerator_->GetDevice(to_wide(d.id).c_str(), &device)))
				return device;
	return nullptr;
}

bool MicCapture::open(IMMDevice *device)
{
	close();
	const WAVEFORMATEX format = make_format(WAVE_FORMAT_IEEE_FLOAT, 1, kSampleRate, 32);
	if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)client_.GetAddressOf())) ||
	    FAILED(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, kConvert, 5000000 /* 0.5 s */, 0, &format, nullptr)) ||
	    FAILED(client_->GetService(IID_PPV_ARGS(&capture_))) || FAILED(client_->Start())) {
		close();
		return false;
	}
	return true;
}

void MicCapture::close()
{
	if (client_)
		client_->Stop();
	capture_.Reset();
	client_.Reset();
}

bool MicCapture::read(std::vector<float> &mono)
{
	mono.clear();
	while (capture_) {
		BYTE *data;
		UINT32 frames;
		DWORD flags;
		const HRESULT hr = capture_->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
		if (hr == AUDCLNT_S_BUFFER_EMPTY)
			return true;
		if (FAILED(hr))
			break;
		if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
			mono.insert(mono.end(), frames, 0.0f);
		else
			mono.insert(mono.end(), (const float *)data, (const float *)data + frames);
		if (FAILED(capture_->ReleaseBuffer(frames)))
			break;
	}
	close();
	return false;
}

void Player::load_beep()
{
	format_ = make_format(WAVE_FORMAT_PCM, 1, 48000, 16);
	samples_.assign(48000 * 6 / 10, 0);
	for (size_t i = 0; i < samples_.size(); i++) {
		const double t = i / 48000.0, note = fmod(t, 0.2), hz = t < 0.2 ? 660 : t < 0.4 ? 880 : 660;
		if (note < 0.15)
			samples_[i] = (int16_t)(16000 * sin(3.14159265 * note / 0.15) * sin(2 * 3.14159265 * hz * t));
	}
}

bool Player::load(const std::string &path, std::string &error)
{
	stop();
	samples_.clear();
	// Media Foundation is loaded on demand, because some Windows editions do not have it.
	bool ok = false;
	HMODULE platform = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	HMODULE reader = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!platform || !reader) {
		error = "Windows media features are not installed";
	} else {
		const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
		if (SUCCEEDED(hr)) {
			ok = decode(to_wide(path), error);
			MFShutdown();
		} else {
			error = hr_text("Windows media could not start", hr);
		}
	}
	if (!ok)
		load_beep();
	samples_.shrink_to_fit();
	if (reader)
		FreeLibrary(reader);
	if (platform)
		FreeLibrary(platform);
	return ok;
}

bool Player::decode(const std::wstring &path, std::string &error)
{
	ComPtr<IMFSourceReader> reader;
	ComPtr<IMFMediaType> type, actual;
	const DWORD stream = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
	HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader);
	if (FAILED(hr)) {
		error = hr_text("The sound file could not be opened", hr);
		return false;
	}
	reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
	reader->SetStreamSelection(stream, TRUE);
	if (FAILED(hr = MFCreateMediaType(&type)) || FAILED(hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
	    FAILED(hr = type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM)) ||
	    FAILED(hr = type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) ||
	    FAILED(hr = reader->SetCurrentMediaType(stream, nullptr, type.Get())) ||
	    FAILED(hr = reader->GetCurrentMediaType(stream, &actual))) {
		error = hr_text("The sound file has no audio Windows can play", hr);
		return false;
	}
	const UINT32 channels = MFGetAttributeUINT32(actual.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
	const UINT32 rate = MFGetAttributeUINT32(actual.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
	if (MFGetAttributeUINT32(actual.Get(), MF_MT_AUDIO_BITS_PER_SAMPLE, 0) != 16 || channels < 1 || channels > 2 ||
	    rate < 8000 || rate > 192000) {
		error = "The sound file must be mono or stereo";
		return false;
	}
	format_ = make_format(WAVE_FORMAT_PCM, (WORD)channels, rate, 16);
	const size_t limit = kMaxAlarmSeconds * rate * channels;
	while (samples_.size() < limit) {
		DWORD flags = 0;
		ComPtr<IMFSample> sample;
		ComPtr<IMFMediaBuffer> buffer;
		if (FAILED(hr = reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &sample)) ||
		    (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)))
			break;
		BYTE *data;
		DWORD bytes;
		if (!sample || FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&data, nullptr, &bytes)))
			continue;
		samples_.insert(samples_.end(), (const int16_t *)data, (const int16_t *)data + bytes / 2);
		buffer->Unlock();
	}
	if (samples_.size() > limit)
		samples_.resize(limit);
	if (samples_.size() < channels) {
		error = "The sound file is empty or damaged";
		return false;
	}
	return true;
}

bool Player::start(IMMDevice *device, float volume, std::string &error)
{
	stop();
	if (samples_.empty())
		load_beep();
	position_ = 0;
	volume_ = std::clamp(volume, 0.0f, 1.0f);
	HRESULT hr;
	if (FAILED(hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)client_.GetAddressOf())) ||
	    FAILED(hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, kConvert, 4000000 /* 0.4 s */, 0, &format_, nullptr)) ||
	    FAILED(hr = client_->GetBufferSize(&buffer_frames_)) || FAILED(hr = client_->GetService(IID_PPV_ARGS(&render_)))) {
		error = hr_text("The output device could not be opened", hr);
		stop();
		return false;
	}
	pump();
	if (client_ && FAILED(hr = client_->Start())) {
		error = hr_text("The output device could not start", hr);
		stop();
	}
	return client_ != nullptr;
}

void Player::pump()
{
	if (!client_)
		return;
	UINT32 queued = 0;
	if (FAILED(client_->GetCurrentPadding(&queued)))
		return stop(); // unplugged
	const size_t left = samples_.size() - position_;
	if (!left) {
		if (!queued)
			stop();
		return;
	}
	const UINT32 frames = (UINT32)std::min<size_t>(buffer_frames_ - queued, left / format_.nChannels);
	BYTE *data;
	if (!frames) {
		if (left < format_.nChannels)
			position_ = samples_.size();
		return;
	}
	if (FAILED(render_->GetBuffer(frames, &data)))
		return stop();
	for (size_t i = 0; i < (size_t)frames * format_.nChannels; i++)
		((int16_t *)data)[i] = (int16_t)(samples_[position_++] * volume_);
	if (FAILED(render_->ReleaseBuffer(frames, 0)))
		stop();
}

void Player::stop()
{
	if (client_)
		client_->Stop();
	render_.Reset();
	client_.Reset();
}

} // namespace mutealarm
