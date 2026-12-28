// SPDX-License-Identifier: GPL-2.0-or-later
// Checks that sound files are decoded, and that missing or broken ones fall back to the beep. Plays nothing.
#include "../src/audio_win.hpp"
#include <cstdio>
#include <filesystem>
#include <fstream>
using namespace mutealarm;

int main(int argc, char **argv)
{
	if (argc < 2)
		return 2;
	int failures = 0;
	auto check = [&](const char *name, bool ok, const std::string &detail = {}) {
		printf("%s: %s %s\n", ok ? "ok" : "FAILED", name, detail.c_str());
		failures += !ok;
	};
	(void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	{
		Player player;
		std::string error;
		check("bundled MP3 decodes", player.load(argv[1], error), error);
		error.clear();
		check("missing file is reported", !player.load("C:\\no\\such\\file.mp3", error) && !error.empty(), error);
		error.clear();
		check("empty path is reported", !player.load("", error) && !error.empty(), error);
		const auto dir = std::filesystem::temp_directory_path();
		const auto broken = dir / "mute-alarm-broken.mp3", unicode = dir / L"mute-alarm-\u00e9\u65e5.mp3";
		{
			std::ofstream f(broken, std::ios::binary);
			for (int i = 0; i < 20000; i++)
				f.put((char)(i * 7919 >> 3));
		}
		error.clear();
		check("broken MP3 is reported", !player.load(broken.string(), error) && !error.empty(), error);
		std::filesystem::copy_file(argv[1], unicode, std::filesystem::copy_options::overwrite_existing);
		error.clear();
		check("non-English file name works", player.load(to_utf8(unicode.c_str()), error), error);
		std::filesystem::remove(broken);
		std::filesystem::remove(unicode);
		Devices devices;
		check("unknown device is not found", !devices.find(false, "no-such-device", "no such name"));
	}
	CoUninitialize();
	return failures ? 1 : 0;
}
