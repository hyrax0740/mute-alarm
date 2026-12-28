// SPDX-License-Identifier: GPL-2.0-or-later
// The OBS side: settings window, the audio tap on the mic source, and one worker thread that does everything else.
#include "audio_win.hpp"
#include "detector.hpp"
#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.hpp>
#include <util/platform.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("mute-alarm", "en-US")
MODULE_EXPORT const char *obs_module_name() { return "Mute Alarm"; }
MODULE_EXPORT const char *obs_module_description() { return obs_module_text("Description"); }

#define LOG(level, format, ...) blog(level, "[mute-alarm] " format, ##__VA_ARGS__)

using namespace mutealarm;

namespace {

constexpr const char *kSettingsSource = "mute_alarm_settings";
constexpr const char *kWasapiInput = "wasapi_input_capture";

struct Settings {
	bool enabled = true, only_live = false, protect_stream = true, watch_button = false;
	std::string mic, output, output_name, file, backup, backup_name;
	float volume = 0.6f;
	SpeechDetector::Config main, second;
	uint64_t cooldown_ms = 10000;
};

struct Strings {
	char *value;
	explicit Strings(char *v) : value(v) {}
	~Strings() { bfree(value); }
	std::string str() const { return value ? value : ""; }
};

bool same_id(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

class MuteAlarm {
public:
	void start();
	void stop();
	void open_settings()
	{
		if (settings_source_)
			obs_frontend_open_source_properties(settings_source_);
	}
	void apply(obs_data_t *data);
	void test()
	{
		test_requested_ = true;
		SetEvent(wake_);
	}
	void pause(bool paused);
	std::string status()
	{
		std::lock_guard lock(status_mutex_);
		return status_;
	}
	std::string watched_device()
	{
		std::lock_guard lock(status_mutex_);
		return watched_device_;
	}

private:
	struct Mic {
		std::string name, device;
		bool found = false, active = false, muted = false;
	};
	static void on_audio(void *param, obs_source_t *, const audio_data *data, bool muted);
	void run();
	void step(uint64_t now);
	Mic look_at_mic(uint64_t now);
	std::string choose_mic();
	void attach(const std::string &name);
	void detach();
	bool device_muted(const Mic &mic, uint64_t now);
	void listen(MicCapture &capture, bool wanted, const std::string &id, const std::string &name, uint64_t now,
		    uint64_t &retry);
	void sound_alarm(bool is_test);
	bool would_go_live(const std::string &output);
	void set_status(const Mic &mic, const MuteDecision &decision);
	void save(const Settings &s);

	obs_source_t *settings_source_ = nullptr;
	std::thread thread_;
	HANDLE wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	std::atomic<bool> stop_{false}, test_requested_{false};

	std::mutex settings_mutex_;
	Settings pending_;
	bool changed_ = false;

	std::mutex status_mutex_;
	std::string status_, watched_device_;

	// Shared with OBS's audio thread: atomics and the ring only.
	SampleRing ring_{48000};
	std::atomic<bool> tap_muted_{false}, tap_listen_{false};
	std::atomic<uint64_t> tap_time_{0};

	// Guards the link to the mic source, so a scene collection change can cut it at once.
	std::mutex source_mutex_;
	bool paused_ = false;
	obs_weak_source_t *source_ = nullptr;
	std::string source_name_;
	uint64_t next_choice_ = 0;

	// Worker thread only.
	Settings s_;
	std::string loaded_file_, problem_;
	std::unique_ptr<Devices> devices_;
	ComPtr<IAudioEndpointVolume> endpoint_;
	std::string endpoint_id_, main_device_; // as set in OBS, and the real device behind it
	uint64_t endpoint_time_ = 0, mute_time_ = 0, retry_main_ = 0, retry_backup_ = 0, save_time_ = 0;
	bool endpoint_muted_ = false;
	MicCapture main_capture_, backup_capture_;
	SilenceDetector silence_;
	SpeechDetector detector_;
	MuteDecision decision_;
	AlarmGate gate_;
	Player player_;
	std::vector<float> block_;
	bool busy_ = false, file_ok_ = true, same_mic_ = false;
};

std::unique_ptr<MuteAlarm> plugin;

// OBS's audio thread. Must stay quick: no locks, no memory allocation, no Windows calls beyond the tick count.
void MuteAlarm::on_audio(void *param, obs_source_t *, const audio_data *data, bool muted)
{
	auto *self = static_cast<MuteAlarm *>(param);
	self->tap_muted_.store(muted, std::memory_order_relaxed);
	self->tap_time_.store(GetTickCount64(), std::memory_order_relaxed);
	if (!muted || !self->tap_listen_.load(std::memory_order_relaxed))
		return;
	size_t channels = 0;
	while (channels < MAX_AV_PLANES && data->data[channels])
		channels++;
	self->ring_.push_mix(reinterpret_cast<const float *const *>(data->data), channels, data->frames);
}

void MuteAlarm::apply(obs_data_t *data)
{
	Settings s;
	s.enabled = obs_data_get_bool(data, "enabled");
	s.only_live = obs_data_get_bool(data, "only_live");
	s.protect_stream = obs_data_get_bool(data, "protect_stream");
	s.watch_button = obs_data_get_bool(data, "watch_button");
	s.mic = obs_data_get_string(data, "mic");
	s.output = obs_data_get_string(data, "output");
	s.output_name = obs_data_get_string(data, "output_name");
	s.file = obs_data_get_string(data, "file");
	s.backup = obs_data_get_string(data, "backup");
	s.backup_name = obs_data_get_string(data, "backup_name");
	s.volume = std::clamp((float)obs_data_get_int(data, "volume") / 100.0f, 0.0f, 1.0f);
	s.main.min_level_db = (float)obs_data_get_double(data, "sensitivity");
	s.second.min_level_db = (float)obs_data_get_double(data, "backup_sensitivity");
	s.main.hold_ms = s.second.hold_ms = (float)std::max(100ll, obs_data_get_int(data, "hold_ms"));
	s.cooldown_ms = (uint64_t)std::max(1ll, obs_data_get_int(data, "cooldown")) * 1000;
	std::lock_guard lock(settings_mutex_);
	pending_ = std::move(s);
	changed_ = true;
	SetEvent(wake_);
}

void MuteAlarm::save(const Settings &s)
{
	OBSDataAutoRelease data = obs_data_create();
	obs_data_set_bool(data, "enabled", s.enabled);
	obs_data_set_bool(data, "only_live", s.only_live);
	obs_data_set_bool(data, "protect_stream", s.protect_stream);
	obs_data_set_bool(data, "watch_button", s.watch_button);
	obs_data_set_string(data, "mic", s.mic.c_str());
	obs_data_set_string(data, "output", s.output.c_str());
	obs_data_set_string(data, "output_name", s.output_name.c_str());
	if (s.file != Strings(obs_module_file("alarm.mp3")).str())
		obs_data_set_string(data, "file", s.file.c_str());
	obs_data_set_string(data, "backup", s.backup.c_str());
	obs_data_set_string(data, "backup_name", s.backup_name.c_str());
	obs_data_set_int(data, "volume", (long long)(s.volume * 100 + 0.5f));
	obs_data_set_double(data, "sensitivity", s.main.min_level_db);
	obs_data_set_double(data, "backup_sensitivity", s.second.min_level_db);
	obs_data_set_int(data, "hold_ms", (long long)s.main.hold_ms);
	obs_data_set_int(data, "cooldown", (long long)(s.cooldown_ms / 1000));
	const Strings folder(obs_module_config_path("")), path(obs_module_config_path("settings.json"));
	os_mkdirs(folder.str().c_str());
	if (!obs_data_save_json_safe(data, path.str().c_str(), "tmp", "bak"))
		LOG(LOG_WARNING, "Could not save the settings");
}

void MuteAlarm::start()
{
	const Strings path(obs_module_config_path("settings.json"));
	OBSDataAutoRelease data = path.value ? obs_data_create_from_json_file_safe(path.value, "bak") : nullptr;
	settings_source_ = obs_source_create_private(kSettingsSource, "Mute Alarm", data);
	if (!settings_source_) {
		LOG(LOG_ERROR, "Could not create the settings");
		return;
	}
	OBSDataAutoRelease settings = obs_source_get_settings(settings_source_);
	apply(settings);
	thread_ = std::thread([this] { run(); });
}

void MuteAlarm::stop()
{
	if (thread_.joinable()) {
		stop_ = true;
		SetEvent(wake_);
		thread_.join();
	}
	obs_source_release(settings_source_);
	settings_source_ = nullptr;
}

void MuteAlarm::pause(bool paused)
{
	std::lock_guard lock(source_mutex_);
	paused_ = paused;
	next_choice_ = 0;
	if (paused)
		detach();
}

void MuteAlarm::detach()
{
	if (OBSSourceAutoRelease source = obs_weak_source_get_source(source_))
		obs_source_remove_audio_capture_callback(source, on_audio, this);
	obs_weak_source_release(source_);
	source_ = nullptr;
	source_name_.clear();
	tap_time_ = 0;
	tap_muted_ = false;
}

void MuteAlarm::attach(const std::string &name)
{
	detach();
	OBSSourceAutoRelease source = obs_get_source_by_name(name.c_str());
	if (!source)
		return;
	source_ = obs_source_get_weak_source(source);
	source_name_ = name;
	obs_source_add_audio_capture_callback(source, on_audio, this);
	LOG(LOG_INFO, "Watching '%s'", name.c_str());
}

// "Automatic" takes the mic source that is in use and whose device is plugged in.
std::string MuteAlarm::choose_mic()
{
	if (!s_.mic.empty())
		return s_.mic;
	struct Candidate {
		std::string name, device;
		bool active;
	};
	std::vector<Candidate> list;
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			if (same_id(obs_source_get_unversioned_id(source), kWasapiInput)) {
				OBSDataAutoRelease data = obs_source_get_settings(source);
				static_cast<std::vector<Candidate> *>(param)->push_back(
					{obs_source_get_name(source), obs_data_get_string(data, "device_id"),
					 obs_source_active(source)});
			}
			return true;
		},
		&list);
	std::string best;
	int best_score = -1;
	for (const Candidate &c : list) {
		const bool present =
			devices_->find(true, c.device == "default" ? kCommunicationsDevice : c.device) != nullptr;
		const int score = 4 * present + 2 * c.active + (c.name == source_name_);
		if (score > best_score) {
			best_score = score;
			best = c.name;
		}
	}
	return best;
}

MuteAlarm::Mic MuteAlarm::look_at_mic(uint64_t now)
{
	Mic mic;
	std::lock_guard lock(source_mutex_);
	if (paused_)
		return mic;
	OBSSourceAutoRelease source = obs_weak_source_get_source(source_);
	if (now >= next_choice_ || !source || obs_source_removed(source)) {
		if (now < next_choice_)
			return mic; // look again in a second
		next_choice_ = now + 1000;
		const std::string wanted = choose_mic();
		if (!source || obs_source_removed(source) || wanted != obs_source_get_name(source)) {
			source = nullptr;
			attach(wanted);
			source = obs_weak_source_get_source(source_);
		}
	}
	if (!source)
		return mic;
	mic.found = true;
	mic.name = obs_source_get_name(source);
	mic.active = obs_source_active(source);
	// The tap also knows about push-to-talk. Its time can be slightly later than `now`, so compare without wrapping.
	mic.muted = tap_time_ + 500 > now ? tap_muted_.load() : obs_source_muted(source);
	if (same_id(obs_source_get_unversioned_id(source), kWasapiInput)) {
		OBSDataAutoRelease data = obs_source_get_settings(source);
		mic.device = obs_data_get_string(data, "device_id");
		if (mic.device == "default") // OBS uses the communications mic for "Default"
			mic.device = kCommunicationsDevice;
	}
	return mic;
}

bool MuteAlarm::device_muted(const Mic &mic, uint64_t now)
{
	if (mic.device != endpoint_id_ || now >= endpoint_time_) {
		endpoint_id_ = mic.device;
		endpoint_time_ = now + 3000; // notices replugging and a new default device
		mute_time_ = 0;
		endpoint_.Reset();
		main_device_.clear();
		if (auto device = devices_->find(true, mic.device)) {
			device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
					 (void **)endpoint_.GetAddressOf());
			main_device_ = Devices::info(device.Get()).id;
		}
	}
	if (now >= mute_time_) {
		mute_time_ = now + 200;
		BOOL muted = FALSE;
		endpoint_muted_ = endpoint_ && SUCCEEDED(endpoint_->GetMute(&muted)) && muted;
	}
	return endpoint_muted_;
}

void MuteAlarm::listen(MicCapture &capture, bool wanted, const std::string &id, const std::string &name, uint64_t now,
		       uint64_t &retry)
{
	if (!wanted) {
		capture.close();
		retry = 0;
	} else if (!capture.is_open() && now >= retry) {
		retry = now + 2000;
		if (auto device = devices_->find(true, id, name))
			capture.open(device.Get());
	}
}

bool any_output_active()
{
	bool active = false;
	obs_enum_outputs(
		[](void *param, obs_output_t *output) {
			*static_cast<bool *>(param) |= obs_output_active(output);
			return !*static_cast<bool *>(param);
		},
		&active);
	return active;
}

// True when an OBS source would pick the alarm up while a stream, recording or virtual camera is running.
bool MuteAlarm::would_go_live(const std::string &output)
{
	if (!any_output_active())
		return false;
	struct Found {
		std::vector<std::string> devices;
		bool captures_obs = false;
	} found;
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			auto *f = static_cast<Found *>(param);
			if (obs_source_muted(source) || !obs_source_active(source) || !obs_source_get_audio_mixers(source))
				return true;
			const char *id = obs_source_get_unversioned_id(source);
			OBSDataAutoRelease data = obs_source_get_settings(source);
			if (same_id(id, "wasapi_output_capture"))
				f->devices.push_back(obs_data_get_string(data, "device_id"));
			else if (same_id(id, "wasapi_process_output_capture"))
				f->captures_obs |= strstr(obs_data_get_string(data, "window"), "obs64.exe") != nullptr;
			return true;
		},
		&found);
	for (const std::string &id : found.devices)
		if (auto device = devices_->find(false, id))
			if (Devices::info(device.Get()).id == output)
				return true;
	return found.captures_obs;
}

void MuteAlarm::sound_alarm(bool is_test)
{
	const char *what = is_test ? "Test" : "Talking while muted";
	problem_.clear();
	auto device = devices_->find(false, s_.output, s_.output_name);
	if (!device) {
		problem_ = obs_module_text("Problem.NoOutput");
		LOG(LOG_WARNING, "%s: the chosen output device is not connected, no sound played", what);
		return;
	}
	const DeviceInfo info = Devices::info(device.Get());
	if (s_.protect_stream && would_go_live(info.id)) {
		problem_ = obs_module_text("Problem.WouldGoLive");
		LOG(LOG_WARNING, "%s: OBS is capturing '%s', so the sound was held back to keep it off the stream", what,
		    info.name.c_str());
		return;
	}
	std::string error;
	if (loaded_file_ != s_.file) {
		loaded_file_ = s_.file;
		file_ok_ = player_.load(s_.file, error);
		if (!file_ok_)
			LOG(LOG_WARNING, "%s. Using the built-in beep", error.c_str());
	}
	if (!file_ok_)
		problem_ = obs_module_text("Problem.BadFile");
	if (player_.start(device.Get(), s_.volume, error)) {
		LOG(LOG_INFO, "%s: alarm played on '%s'", what, info.name.c_str());
	} else {
		problem_ = obs_module_text("Problem.PlayFailed");
		LOG(LOG_WARNING, "%s: %s", what, error.c_str());
	}
}

void MuteAlarm::set_status(const Mic &mic, const MuteDecision &d)
{
	std::string text;
	if (!s_.enabled)
		text = obs_module_text("Status.Off");
	else if (!mic.found)
		text = obs_module_text("Status.NoMic");
	else {
		text = std::string(obs_module_text("Status.Watching")) + " " + mic.name + ". ";
		if (!mic.active)
			text += obs_module_text("Status.NotInScene");
		else if (d.reason == MuteReason::None)
			text += obs_module_text("Status.NotMuted");
		else {
			text += obs_module_text(d.reason == MuteReason::Obs       ? "Status.MutedObs"
						: d.reason == MuteReason::Windows ? "Status.MutedWindows"
										  : "Status.MutedButton");
			if (d.feed == Feed::None && !same_mic_)
				text += std::string(" ") + obs_module_text("Status.NeedsBackup");
			else if (d.feed == Feed::Backup && !backup_capture_.is_open())
				text += std::string(" ") + obs_module_text("Status.BackupMissing");
		}
	}
	if (same_mic_)
		text += std::string(" ") + obs_module_text("Status.SameMic");
	if (!problem_.empty())
		text += " " + problem_;
	std::lock_guard lock(status_mutex_);
	watched_device_ = main_device_;
	status_ = std::move(text);
}

void MuteAlarm::step(uint64_t now)
{
	player_.pump();
	if (player_.playing())
		gate_.still_playing(now);
	{
		std::lock_guard lock(settings_mutex_);
		if (changed_) {
			changed_ = false;
			s_ = pending_;
			gate_.set_cooldown_ms(s_.cooldown_ms);
			decision_ = {}; // start listening afresh
			next_choice_ = 0;
			retry_main_ = retry_backup_ = 0;
			main_capture_.close();
			backup_capture_.close();
			problem_.clear();
			save_time_ = now + 1000;
		}
	}
	if (save_time_ && now >= save_time_) {
		save_time_ = 0;
		save(s_);
	}
	if (test_requested_.exchange(false))
		sound_alarm(true);

	const bool on = s_.enabled && (!s_.only_live || any_output_active());
	const Mic mic = s_.enabled ? look_at_mic(now) : Mic{};
	const bool watch = on && mic.found && mic.active;

	MuteInputs in;
	if (watch) {
		in.obs_muted = mic.muted;
		in.windows_muted = !mic.device.empty() && device_muted(mic, now);
	}
	// The main mic can't stand in for itself: when it is muted, both would be silent.
	const bool same_mic = watch && !mic.device.empty() && !s_.backup.empty() && s_.backup == main_device_;
	if (same_mic && !same_mic_)
		LOG(LOG_WARNING, "The second mic is the same device as the mic being watched, so it is not used");
	same_mic_ = same_mic;
	in.has_backup = !s_.backup.empty() && !same_mic;
	const bool check_button = watch && s_.watch_button && in.has_backup && !mic.device.empty() && !in.windows_muted;
	const bool was_open = main_capture_.is_open();
	listen(main_capture_, check_button, mic.device, {}, now, retry_main_);
	if (main_capture_.is_open() != was_open)
		silence_.reset(main_capture_.is_open() ? MicCapture::kSampleRate : 0);
	if (main_capture_.is_open()) {
		if (main_capture_.read(block_))
			silence_.process(block_.data(), block_.size());
		else
			silence_.reset(0);
		in.button_silent = silence_.silent();
	}

	const MuteDecision d = decide_mute(in);
	listen(backup_capture_, d.feed == Feed::Backup, s_.backup, s_.backup_name, now, retry_backup_);
	if (d.feed != decision_.feed || d.reason != decision_.reason) {
		decision_ = d;
		ring_.discard();
		detector_.configure(d.feed == Feed::Backup ? s_.second : s_.main);
		detector_.reset(d.feed == Feed::Backup ? MicCapture::kSampleRate
						       : audio_output_get_sample_rate(obs_get_audio()));
	}
	tap_listen_ = d.feed == Feed::Primary;

	if (d.feed == Feed::Primary) {
		block_.resize(4800);
		while (const size_t n = ring_.pop(block_.data(), block_.size()))
			if (!player_.playing()) // the alarm must not set itself off
				detector_.process(block_.data(), n);
	} else if (d.feed == Feed::Backup && backup_capture_.is_open()) {
		if (backup_capture_.read(block_) && !player_.playing())
			detector_.process(block_.data(), block_.size());
	}
	if (player_.playing())
		detector_.reset(d.feed == Feed::Backup ? MicCapture::kSampleRate
						       : audio_output_get_sample_rate(obs_get_audio()));
	else if (gate_.update(now, d.feed != Feed::None, detector_.talking()))
		sound_alarm(false);

	set_status(mic, d);
	busy_ = d.feed != Feed::None || main_capture_.is_open() || player_.playing();
}

void MuteAlarm::run()
{
	SetThreadDescription(GetCurrentThread(), L"mute-alarm");
	const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	devices_ = std::make_unique<Devices>();
	while (!stop_) {
		step(GetTickCount64());
		WaitForSingleObject(wake_, busy_ ? 50 : 200);
	}
	if (save_time_ || changed_)
		save(changed_ ? pending_ : s_);
	{
		std::lock_guard lock(source_mutex_);
		detach();
	}
	player_.stop();
	main_capture_.close();
	backup_capture_.close();
	endpoint_.Reset();
	devices_.reset();
	if (SUCCEEDED(com))
		CoUninitialize();
}

// ---- settings window: a hidden source type, so OBS draws the window and no UI toolkit is needed ----

void add_devices(obs_property_t *list, bool capture, const std::string &id, const std::string &name,
		 const std::string &watched = {})
{
	bool listed = id.empty() || id == kDefaultDevice || id == kCommunicationsDevice;
	for (const DeviceInfo &d : Devices().list(capture)) {
		listed |= d.id == id;
		if (d.id != watched)
			obs_property_list_add_string(list, d.name.c_str(), d.id.c_str());
		else if (d.id == id) // chosen earlier: show what is wrong with it
			obs_property_list_add_string(list, (d.name + " " + obs_module_text("SameMic")).c_str(), d.id.c_str());
	}
	if (!listed) // keep the choice visible while the device is unplugged
		obs_property_list_add_string(list, ((name.empty() ? id : name) + " " + obs_module_text("NotConnected")).c_str(),
					     id.c_str());
}

obs_properties_t *get_properties(void *context)
{
	OBSDataAutoRelease data = obs_source_get_settings(static_cast<obs_source_t *>(context));
	obs_properties_t *props = obs_properties_create();
	if (plugin)
		obs_properties_add_text(props, "status", plugin->status().c_str(), OBS_TEXT_INFO);
	obs_properties_add_button2(
		props, "refresh", obs_module_text("Refresh"),
		[](obs_properties_t *, obs_property_t *, void *source) {
			obs_source_update_properties(static_cast<obs_source_t *>(source));
			return false;
		},
		context);
	obs_properties_add_bool(props, "enabled", obs_module_text("Enabled"));

	obs_property_t *mic = obs_properties_add_list(props, "mic", obs_module_text("Mic"), OBS_COMBO_TYPE_LIST,
						      OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(mic, obs_module_text("Mic.Auto"), "");
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			const char *id = obs_source_get_unversioned_id(source);
			if (same_id(id, kWasapiInput) || same_id(id, "dshow_input") || same_id(id, "asio_input_capture"))
				obs_property_list_add_string(static_cast<obs_property_t *>(param),
							     obs_source_get_name(source), obs_source_get_name(source));
			return true;
		},
		mic);

	obs_property_t *output = obs_properties_add_list(props, "output", obs_module_text("Output"), OBS_COMBO_TYPE_LIST,
							 OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(output, obs_module_text("Output.Communications"), kCommunicationsDevice);
	obs_property_list_add_string(output, obs_module_text("Output.Default"), kDefaultDevice);
	add_devices(output, false, obs_data_get_string(data, "output"), obs_data_get_string(data, "output_name"));

	obs_properties_add_path(props, "file", obs_module_text("File"), OBS_PATH_FILE, "Sound (*.mp3 *.wav)", nullptr);
	obs_property_t *p = obs_properties_add_int_slider(props, "volume", obs_module_text("Volume"), 0, 100, 1);
	obs_property_int_set_suffix(p, " %");
	obs_properties_add_button2(
		props, "test", obs_module_text("Test"),
		[](obs_properties_t *, obs_property_t *, void *) {
			if (plugin)
				plugin->test();
			return false;
		},
		nullptr);

	p = obs_properties_add_float_slider(props, "sensitivity", obs_module_text("Sensitivity"), -70, -20, 1);
	obs_property_float_set_suffix(p, " dB");
	obs_property_set_long_description(p, obs_module_text("Sensitivity.Help"));
	p = obs_properties_add_int_slider(props, "hold_ms", obs_module_text("Hold"), 300, 5000, 100);
	obs_property_int_set_suffix(p, " ms");
	p = obs_properties_add_int_slider(props, "cooldown", obs_module_text("Cooldown"), 1, 300, 1);
	obs_property_int_set_suffix(p, " s");
	obs_properties_add_bool(props, "only_live", obs_module_text("OnlyLive"));
	p = obs_properties_add_bool(props, "protect_stream", obs_module_text("ProtectStream"));
	obs_property_set_long_description(p, obs_module_text("ProtectStream.Help"));

	obs_properties_t *group = obs_properties_create();
	obs_properties_add_text(group, "backup_help", obs_module_text("Backup.Help"), OBS_TEXT_INFO);
	obs_property_t *backup = obs_properties_add_list(group, "backup", obs_module_text("Backup"), OBS_COMBO_TYPE_LIST,
							 OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(backup, obs_module_text("Backup.None"), "");
	add_devices(backup, true, obs_data_get_string(data, "backup"), obs_data_get_string(data, "backup_name"),
		    plugin ? plugin->watched_device() : "");
	p = obs_properties_add_float_slider(group, "backup_sensitivity", obs_module_text("Sensitivity"), -70, -20, 1);
	obs_property_float_set_suffix(p, " dB");
	p = obs_properties_add_bool(group, "watch_button", obs_module_text("WatchButton"));
	obs_property_set_long_description(p, obs_module_text("WatchButton.Help"));
	obs_properties_add_group(props, "backup_group", obs_module_text("Backup.Group"), OBS_GROUP_NORMAL, group);
	return props;
}

void get_defaults(obs_data_t *data)
{
	obs_data_set_default_bool(data, "enabled", true);
	obs_data_set_default_bool(data, "protect_stream", true);
	obs_data_set_default_string(data, "output", kCommunicationsDevice);
	obs_data_set_default_string(data, "file", Strings(obs_module_file("alarm.mp3")).str().c_str());
	obs_data_set_default_int(data, "volume", 60);
	obs_data_set_default_double(data, "sensitivity", -50);
	obs_data_set_default_double(data, "backup_sensitivity", -50);
	obs_data_set_default_int(data, "hold_ms", 800);
	obs_data_set_default_int(data, "cooldown", 10);
}

// Remembers the device name next to its id, for when Windows changes the id. Runs on the UI thread.
void remember_name(obs_data_t *data, const char *key, const char *name_key, bool capture)
{
	const std::string id = obs_data_get_string(data, key);
	if (id.empty() || id == kDefaultDevice || id == kCommunicationsDevice)
		return obs_data_set_string(data, name_key, "");
	Devices devices;
	if (auto device = devices.find(capture, id))
		obs_data_set_string(data, name_key, Devices::info(device.Get()).name.c_str());
}

void on_settings_changed(void *, obs_data_t *data)
{
	remember_name(data, "output", "output_name", false);
	remember_name(data, "backup", "backup_name", true);
	if (plugin)
		plugin->apply(data);
}

void on_event(obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		if (plugin)
			plugin->start();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		if (plugin)
			plugin->pause(true);
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		if (plugin)
			plugin->pause(false);
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		if (plugin)
			plugin->stop();
		break;
	default:
		break;
	}
}

} // namespace

bool obs_module_load()
{
	obs_source_info info = {};
	info.id = kSettingsSource;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_CAP_DISABLED; // never offered in the "add source" menu
	info.get_name = [](void *) { return obs_module_text("Name"); };
	info.create = [](obs_data_t *, obs_source_t *source) -> void * { return source; };
	info.destroy = [](void *) {};
	info.update = on_settings_changed;
	info.get_defaults = get_defaults;
	info.get_properties = get_properties;
	obs_register_source(&info);

	plugin = std::make_unique<MuteAlarm>();
	obs_frontend_add_event_callback(on_event, nullptr);
	obs_frontend_add_tools_menu_item(
		obs_module_text("Name"),
		[](void *) {
			if (plugin)
				plugin->open_settings();
		},
		nullptr);
	LOG(LOG_INFO, "Version %s loaded", MUTE_ALARM_VERSION);
	return true;
}

void obs_module_unload()
{
	if (plugin)
		plugin->stop();
	plugin.reset();
}
