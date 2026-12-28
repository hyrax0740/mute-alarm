# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests the built plugin in a separate, portable OBS (.deps/obs-test), using virtual audio devices only.

The test copy runs as obs-test.exe on purpose: the Streamlabs plugin updater closes any new obs64.exe it sees and moves
its plugin there from the OBS you really use.

Needs VB-CABLE and one more unused output (default: the Oculus virtual device). Nothing is played on real speakers.
Usage: python tests/in_obs.py [scenario ...]      Results are printed; the OBS logs stay in build/in_obs.
"""
import json, os, re, shutil, struct, subprocess, sys, time, wave, random, math
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OBS = ROOT / ".deps/obs-test"
EXE = OBS / "bin/64bit/obs-test.exe"
WORK = ROOT / "build/in_obs"
TOOL = str(ROOT / "build/RelWithDebInfo/audiotool.exe")
OUT, SPEAK, HEAR = "Oculus Virtual", "CABLE Input", "CABLE Output"
CFG = OBS / "config/obs-studio"
PLUGIN_CFG = CFG / "plugin_config/mute-alarm/settings.json"
results = []


def tool(*args):
    return subprocess.run([TOOL, *map(str, args)], capture_output=True, text=True, encoding="utf8")


def devices():
    rows = [r.split("\t") for r in tool("list").stdout.splitlines()]
    return {(r[0], r[4]): r[1] for r in rows}


def device_id(kind, part):
    return next(i for (k, n), i in devices().items() if k == kind and part in n)


def check(name, ok, detail=""):
    results.append(ok)
    print(f"  {'ok    ' if ok else 'FAILED'} {name}  {detail}", flush=True)


def make_sounds():
    WORK.mkdir(parents=True, exist_ok=True)
    speech = WORK / "speech.wav"
    if not speech.exists():
        script = f"""Add-Type -AssemblyName System.Speech; $s = New-Object System.Speech.Synthesis.SpeechSynthesizer
$s.SetOutputToWaveFile('{speech}', (New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(48000,'Sixteen','Mono')))
$s.Speak('Can you all hear me now? I think I have been talking for quite a while here.'); $s.Dispose()"""
        subprocess.run(["powershell", "-NoProfile", "-Command", script], check=True)
    rng, data = random.Random(1), [0.0] * (48000 * 4)
    t = 0.1
    while t < 3.9:
        hz = rng.uniform(120, 260)
        for i in range(2400):
            x = i / 48000
            j = int(t * 48000) + i
            if j < len(data):
                data[j] += 0.25 * rng.gauss(0, 1) * math.exp(-x / 0.004) + 0.12 * math.sin(6.2832 * hz * x) * math.exp(-x / 0.012)
        t += rng.uniform(0.07, 0.16)
    with wave.open(str(WORK / "typing.wav"), "wb") as w:
        w.setparams((1, 2, 48000, 0, "NONE", ""))
        w.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, v)) * 32767)) for v in data))
    (WORK / "broken.mp3").write_bytes(bytes((i * 7919 >> 3) & 255 for i in range(20000)))


class Obs:
    """One run of the portable OBS."""

    def __init__(self, name, settings, plugin=True, visible=False):
        for kind, dev in (("render", OUT), ("render", SPEAK), ("capture", HEAR)):
            if tool("idle", kind, dev).returncode:
                sys.exit(f"{dev} is in use by another program, not testing")
        self.name = name
        shutil.rmtree(OBS / "config", ignore_errors=True)
        shutil.rmtree(OBS / "plugins/mute-alarm", ignore_errors=True)
        if plugin:
            shutil.copytree(ROOT / "dist/mute-alarm", OBS / "plugins/mute-alarm")
        for d in ("basic/profiles/Test", "basic/scenes", "plugin_config/mute-alarm", "plugin_config/obs-websocket"):
            (CFG / d).mkdir(parents=True)
        self.rec = WORK / f"{name}-recording"
        shutil.rmtree(self.rec, ignore_errors=True)
        self.rec.mkdir()
        ini = "[General]\nFirstRun=true\nEnableAutoUpdates=false\nLastVersion=553648129\n[Basic]\nProfile=Test\nProfileDir=Test\nSceneCollection=Test\nSceneCollectionFile=Test\nConfigOnNewProfile=false\n[BasicWindow]\nSysTrayEnabled=true\nSysTrayWhenStarted={}\n".format("false" if visible else "true")
        for f in ("global.ini", "user.ini"):
            (CFG / f).write_text(ini)
        rec = str(self.rec).replace("\\", "/")
        (CFG / "basic/profiles/Test/basic.ini").write_text(
            f"[General]\nName=Test\n[Output]\nMode=Simple\n[SimpleOutput]\nFilePath={rec}\nRecFormat2=mkv\nRecQuality=Small\nRecEncoder=x264\n"
            "[Video]\nBaseCX=640\nBaseCY=360\nOutputCX=640\nOutputCY=360\nFPSCommon=30\n[Audio]\nSampleRate=48000\nChannelSetup=Stereo\n")
        self.cmd = WORK / "cmd.txt"
        self.cmd.write_text("")
        shutil.copy(ROOT / "tests/in_obs.lua", WORK / "in_obs.lua")
        for c in ("Test", "Second"):
            (CFG / f"basic/scenes/{c}.json").write_text(json.dumps({
                "name": c, "current_scene": "Scene", "current_program_scene": "Scene", "scene_order": [{"name": "Scene"}],
                "sources": [{"id": "scene", "name": "Scene", "settings": {"items": [], "id_counter": 0}}],
                "modules": {"scripts-tool": [{"path": str(WORK / "in_obs.lua").replace("\\", "/"), "settings": {}}]}}))
        (CFG / "plugin_config/obs-websocket/config.json").write_text('{"server_enabled": false, "first_load": false}')
        if settings is not None:
            PLUGIN_CFG.write_text(json.dumps({"output": device_id("render", OUT), "cooldown": 2, **settings}))
        self.steps = 0
        # Marker files, so that even an OBS that restarts itself never touches the real settings or updates itself.
        for marker in ("portable_mode.txt", "disable_updater.txt", "disable_missing_files_check.txt"):
            (OBS / marker).touch()
        self.proc = subprocess.Popen([str(EXE), "--portable", "--multi"] +
                                     ([] if visible else ["--minimize-to-tray"]), cwd=OBS / "bin/64bit")
        if not self.wait_log(r"Loaded scenes:", 20) or self.proc.poll() is not None:
            (WORK / f"{name}.log").write_text(self.log(), encoding="utf8")
            self.abort(f"OBS did not start, exit code {self.proc.poll()}")
        time.sleep(1)

    def abort(self, why):
        """Ends every OBS that runs from the test folder (never another one) and stops the tests."""
        subprocess.run(["powershell", "-NoProfile", "-Command",
                        f"Get-Process {EXE.stem} -ErrorAction SilentlyContinue | Where-Object Path -like '{OBS}\\*' | Stop-Process -Force"])
        sys.exit(f"  STOPPED: {why}")

    def log(self):
        files = sorted((CFG / "logs").glob("*.txt")) if (CFG / "logs").exists() else []
        return files[-1].read_text(encoding="utf8", errors="replace") if files else ""

    def wait_log(self, pattern, secs, start=0):
        end = time.time() + secs
        while time.time() < end:
            m = re.search(pattern, self.log()[start:])
            if m:
                return m
            time.sleep(0.05)
        return None

    def do(self, lua):
        self.steps += 1
        with open(self.cmd, "a") as f:
            f.write(lua + "\n")
        m = self.wait_log(rf"step {self.steps} (ok|FAILED.*)", 5)
        if not m or m.group(1) != "ok":
            self.abort(f"test step failed: {lua} {m and m.group(1)}")

    def alarms(self, seconds, sound=None):
        """Plays a sound into the virtual mic; returns when real sound came out of the headset, in seconds after the start."""
        listener = subprocess.Popen([TOOL, "heard", OUT, str(seconds), "-50"], stdout=subprocess.PIPE, text=True)
        time.sleep(0.3)
        t0 = time.time()
        if sound:
            tool("play", SPEAK, WORK / sound)
        out, _ = listener.communicate()
        return [round(float(line.split()[0]) - t0, 2) for line in out.splitlines()]

    def recorded_level(self):
        """Loudest sound in the recording, in dB."""
        files = list(self.rec.glob("*"))
        if not files:
            self.abort("no recording was made")
        r = subprocess.run(["ffmpeg", "-hide_banner", "-i", str(files[0]), "-af", "volumedetect", "-f", "null", "-"],
                           capture_output=True, text=True)
        return float(re.search(r"max_volume: (-?[\d.]+)", r.stderr).group(1))

    def close(self):
        """Asks OBS to exit the normal way and checks that it did so cleanly."""
        subprocess.run(["taskkill", "/PID", str(self.proc.pid)], capture_output=True)
        try:
            code = self.proc.wait(20)
        except subprocess.TimeoutExpired:
            (WORK / f"{self.name}.log").write_text(self.log(), encoding="utf8")
            self.abort("OBS did not close")
        log = self.log()
        (WORK / f"{self.name}.log").write_text(log, encoding="utf8")
        leaks = re.search(r"Number of memory leaks: (\d+)", log)
        check(f"[{self.name}] OBS closed cleanly", code == 0 and bool(leaks), f"exit {code}, {leaks.group(0) if leaks else 'no leak line'}")
        return int(leaks.group(1)) if leaks else None


def mic(name=HEAR, source="Mic"):
    return f'add("wasapi_input_capture", "{source}", "device_id", "{device_id("capture", name)}")'


def scenario_obs_mute():
    print("Muted in OBS")
    o = Obs("obs_mute", {})
    o.do(mic())
    time.sleep(1.5)
    check("not muted, talking: silent", o.alarms(5, "speech.wav") == [])
    o.do('mute("Mic", true)')
    check("muted, nobody talking: silent", o.alarms(2) == [])
    check("muted, typing: silent", o.alarms(4.5, "typing.wav") == [])
    a = o.alarms(5, "speech.wav")
    check("muted, talking: alarm in the headset", len(a) >= 1 and a[0] < 2.5, f"after {a} s")
    o.do('show("Mic", false)')
    check("mic not in the scene: silent", o.alarms(5, "speech.wav") == [])
    o.do('show("Mic", true)')
    o.do('mute("Mic", false)')
    o.do('push_to_talk("Mic", true)')
    a = o.alarms(5, "speech.wav")
    check("push-to-talk key not pressed, talking: alarm", len(a) >= 1 and a[0] < 2.5, f"after {a} s")
    o.do('obs.obs_frontend_set_current_scene_collection("Second")')
    time.sleep(2)
    o.do(mic(source="Other mic"))
    o.do('mute("Other mic", true)')
    time.sleep(1.5)
    a = o.alarms(5, "speech.wav")
    check("other scene collection: alarm still works", len(a) >= 1, f"after {a} s")
    o.close()


def scenario_windows_mute():
    print("Muted in Windows")
    o = Obs("windows_mute_no_backup", {})
    o.do(mic())
    time.sleep(1.5)
    old = tool("mute", HEAR, 1).stdout.strip()
    try:
        check("no second mic: stays silent, as documented", o.alarms(5, "speech.wav") == [])
    finally:
        tool("mute", HEAR, old)
    o.close()
    if tool("idle", "capture", "EMEET").returncode:
        return print("  the webcam mic is in use, second-mic test skipped")
    o = Obs("windows_mute_backup", {"backup": device_id("capture", HEAR)})
    o.do(mic("EMEET"))
    time.sleep(1.5)
    check("not muted, second mic hears talking: silent", o.alarms(5, "speech.wav") == [])
    old = tool("mute", "EMEET", 1).stdout.strip()
    try:
        a = o.alarms(5, "speech.wav")
        check("webcam mic muted in Windows, second mic hears talking: alarm", len(a) >= 1 and a[0] < 2.8, f"after {a} s")
    finally:
        tool("mute", "EMEET", old)
    time.sleep(0.5)
    check("unmuted again: silent", o.alarms(5, "speech.wav") == [])
    o.close()


def scenario_button():
    print("Mute button on the mic (a virtual mic that sends pure silence stands in for it)")
    o = Obs("button", {"backup": device_id("capture", HEAR), "watch_button": True})
    o.do(mic("Oculus Virtual"))
    time.sleep(3)
    a = o.alarms(5, "speech.wav")
    check("silent mic, second mic hears talking: alarm", len(a) >= 1, f"after {a} s")
    o.close()


def scenario_same_mic():
    print("Second mic is the main mic")
    o = Obs("same_mic", {"backup": device_id("capture", HEAR), "watch_button": True})
    o.do(mic())
    time.sleep(1.5)
    check("the log says it is not used", "same device as the mic" in o.log())
    o.do('mute("Mic", true)')
    check("the OBS mute still works", len(o.alarms(5, "speech.wav")) >= 1)
    o.close()


def scenario_stream_guard():
    print("Keeping the alarm off the recording")
    o = Obs("stream_guard", {})
    o.do(mic())
    o.do(f'add("wasapi_output_capture", "Desktop", "device_id", "{device_id("render", OUT)}")')
    o.do('mute("Mic", true)')
    time.sleep(1.5)
    check("not live, desktop captured: alarm plays", len(o.alarms(5, "speech.wav")) >= 1)
    o.do("obs.obs_frontend_recording_start()")
    time.sleep(1.5)
    n = len(o.log())
    check("recording and desktop captured: held back", o.alarms(5, "speech.wav") == [])
    check("the log says why", "held back" in o.log()[n:])
    o.do('mute("Desktop", true)')
    a = o.alarms(5, "speech.wav")
    check("recording, desktop muted: alarm plays", len(a) >= 1, f"after {a} s")
    o.do("obs.obs_frontend_recording_stop()")
    time.sleep(2)
    o.close()
    level = o.recorded_level()
    check("no sound at all in the recording", level < -80, f"loudest {level} dB")
    o = Obs("stream_guard_off", {"protect_stream": False})
    o.do(mic())
    o.do(f'add("wasapi_output_capture", "Desktop", "device_id", "{device_id("render", OUT)}")')
    o.do('mute("Mic", true)')
    o.do("obs.obs_frontend_recording_start()")
    time.sleep(1.5)
    check("guard off: alarm plays", len(o.alarms(5, "speech.wav")) >= 1)
    o.do("obs.obs_frontend_recording_stop()")
    time.sleep(2)
    o.close()
    level = o.recorded_level()
    check("guard off: the alarm is in the recording, so the test above means something", level > -40, f"loudest {level} dB")


def scenario_problems():
    print("Things that go wrong")
    for name, settings, played, text in (
        ("missing_mp3", {"file": "C:/no/such.mp3"}, True, "built-in beep"),
        ("broken_mp3", {"file": str(WORK / "broken.mp3")}, True, "built-in beep"),
        ("missing_headset", {"output": "{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}"}, False, "not connected"),
    ):
        o = Obs(name, settings)
        o.do(mic())
        o.do('mute("Mic", true)')
        time.sleep(1.5)
        a = o.alarms(5, "speech.wav")
        check(name.replace("_", " "), (len(a) >= 1) == played and text in o.log(), f"alarm {a}, log says '{text}'")
        if name == "missing_headset":  # the mic's device disappears and comes back
            o.do('setting("Mic", "device_id", "{0.0.1.00000000}.{00000000-0000-0000-0000-000000000000}")')
            time.sleep(4)
            o.do(f'setting("Mic", "device_id", "{device_id("capture", HEAR)}")')
            time.sleep(1.5)
            n = len(o.log())
            o.alarms(5, "speech.wav")
            check("mic device lost and found again: still detects", "Talking while muted" in o.log()[n:])
        o.close()


def scenario_cost():
    print("CPU and memory")
    figures = {}
    for name, plugin in (("without", False), ("with", True)):
        o = Obs(f"cost_{name}", {} if plugin else None, plugin)
        o.do(mic())
        time.sleep(3)
        print("  ", name, "plugin, not muted: ", tool("cpu", o.proc.pid, 12).stdout.strip(), flush=True)
        if plugin:
            o.do('mute("Mic", true)')
            speaker = subprocess.Popen([TOOL, "play", SPEAK, str(WORK / "speech.wav")])
            time.sleep(6)
            speaker.wait()
            print("   with plugin, muted:     ", tool("cpu", o.proc.pid, 12).stdout.strip(), flush=True)
        o.do('obs.obs_frontend_set_current_scene_collection("Second")')
        time.sleep(1.5)
        o.do(mic(source="Other mic"))
        time.sleep(1)
        figures[name] = o.close()
    check("no memory leaks added", figures["with"] == figures["without"], str(figures))


if __name__ == "__main__":
    if not EXE.exists():
        sys.exit("The portable OBS is missing: run scripts/fetch-deps.ps1 without -ObsDir")
    make_sounds()
    wanted = sys.argv[1:] or ["obs_mute", "windows_mute", "button", "same_mic", "stream_guard", "problems", "cost"]
    for w in wanted:
        globals()[f"scenario_{w}"]()
    print(f"{sum(results)} of {len(results)} checks passed")
    sys.exit(0 if all(results) else 1)
