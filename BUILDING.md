# Building Mute Alarm

You need Windows, Git, and Visual Studio 2022 with "Desktop development with C++" (this includes CMake). No other libraries are used.

Run these in a "Developer PowerShell for VS 2022", in the project folder:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\fetch-deps.ps1
```
```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```
```powershell
cmake --build build --config RelWithDebInfo
```
```powershell
ctest --test-dir build -C RelWithDebInfo --output-on-failure
```
```powershell
cmake --install build --config RelWithDebInfo --prefix dist
```

The finished plugin is in `dist\mute-alarm`. To make the zip for a release:

```powershell
Compress-Archive dist\mute-alarm dist\mute-alarm-0.1.1-windows-x64.zip
```

The first step gets the OBS headers and a portable OBS (224 MB) from the official OBS repository into `.deps` and checks them. If you have OBS 33.0.1 installed, add `-ObsDir "C:\Program Files\obs-studio"` to skip the big download. The OBS tests below need the portable one.

## Tests

- `ctest` runs the detection tests (speech, typing, breathing, coughs, hum, hold time, cooldown, mute decisions) and the sound file tests. They make no sound.
- `build\RelWithDebInfo\test_detector.exe recording.wav -50 800` says when a 16-bit WAV recording would count as talking.
- `python tests\in_obs.py` tests the plugin in the portable OBS in `.deps\obs-test`, never in your own. It needs Python, FFmpeg, [VB-CABLE](https://vb-audio.com/Cable/), one more virtual output, and the helper program:

```powershell
cmake --build build --config RelWithDebInfo --target audiotool
```

The portable OBS runs as `obs-test.exe` on purpose. The Streamlabs plugin updater closes any new `obs64.exe` it sees and moves its plugin there from the OBS you really use.

## How it works

| File | What it does |
|---|---|
| `src/detector.cpp` | The decisions: is this speech, is the mic muted, is it time for a warning |
| `src/audio_win.cpp` | Windows audio: finding devices, listening to a mic, playing the sound |
| `src/plugin.cpp` | Connects both to OBS, and holds the settings window |
| `tools/audiotool.cpp` | Helper for the OBS tests |

OBS keeps sending a mic's audio to plugins while the mic is muted in OBS, which is how the plugin can hear you then. OBS's audio thread only copies samples into a fixed buffer, and only while the mic is muted. One worker thread does everything else.

Windows has no documented way to hide one sound from programs that record an output. So while OBS is live or recording, the plugin checks whether an unmuted source in use captures the chosen output, or captures OBS itself, and then stays silent. It says so in its window and in the OBS log.

MP3 decoding is done by Windows.
