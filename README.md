# Mute Alarm

Talking while your mic is muted? Mute Alarm plays a sound in your headset, like the warnings in Teams and Discord.

It is one small plugin for OBS Studio. It is not part of OBS Studio and not affiliated with the OBS Project. There is no extra program to run and no account, and it doesn't use the internet. It never saves or sends anything you say.

**You need:** Windows and OBS Studio 33.0 or newer (64-bit).

## Install

1. Close OBS.
2. Download `mute-alarm-0.1.1-windows-x64.zip` from the [latest release](https://github.com/hyrax0740/mute-alarm/releases/latest), right-click it and choose **Extract All**. Inside the new folder is one called `mute-alarm`.
3. Press **Windows key + R**, paste `C:\ProgramData\obs-studio` and press Enter.
4. Open the `plugins` folder there. If there isn't one, create it.
5. Copy that `mute-alarm` folder into `plugins`.
6. Start OBS. You now have **Tools > Mute Alarm**.

If it isn't in the menu, check that this file exists: `C:\ProgramData\obs-studio\plugins\mute-alarm\mute-alarm.dll`

Using a portable OBS? Use the `plugins` folder next to its `bin` folder instead.

## Set it up

Open **Tools > Mute Alarm**.

1. **Mic to watch:** pick your mic, or leave it on Automatic if you only have one.
2. **Play the warning on:** pick your headset.
3. Click **Play the warning now**. If you can't hear it, pick another output or turn up the volume.
4. Click **OK**.

**Try it:** mute your mic in OBS and talk for a few seconds. The warning plays about a second after you start talking. The first one can take a second or two longer if your headset was asleep.

![The Mute Alarm settings window](docs/settings.png)

## Do you mute in Windows, or with a button on your mic or mixer?

Then your mic sends only silence, and nothing can hear you through it. Mute Alarm needs a second mic to listen with, such as the one in your webcam.

1. Open **Tools > Mute Alarm** and go to the bottom part of the window.
2. **Second mic:** pick a mic that still hears you when the main one is muted.
3. If you use a button, tick **Also watch for the mic's own mute button**.
4. Click **OK**, mute the way you normally do, and talk.

The second mic only listens while your main mic is muted. Windows shows its "microphone in use" icon during that time.

**Is your mic connected twice, by USB and through a mixer?** Pick the connection that OBS doesn't use as the second mic. Then test your buttons: a button may mute only one of the two. If it mutes the one OBS doesn't use, your viewers still hear you, and there is no warning because you aren't muted.

## Something not right?

The top of the settings window shows which mic is being watched and whether it is muted. Click **Refresh status** to update it.

| Problem | What to do |
|---|---|
| It goes off when I'm not talking | Move **Quietest speech to react to** to the right, or raise **Talk for this long first**. If it only happens with the second mic, use the slider in the bottom part. |
| It doesn't notice me | Move **Quietest speech to react to** to the left. Whispering is never noticed. |
| It works for the OBS mute, but not for my button or the Windows mute | Pick a **Second mic**, and make sure it isn't the mic you're muting. For a button, also tick the button option. Some buttons don't send complete silence, and those can't be noticed. |
| No sound while I'm live or recording | OBS is probably capturing the output you picked, so the warning is held back. See the next part. |
| No warning at all | Check that the mic is in the scene you're using, and that your headset is connected. |
| It warns me too often | Raise **Wait this long before warning again**. |

## Will my viewers hear it?

Not through OBS, as long as **Stay silent if the warning would be heard on stream** is ticked, which it is from the start. If you're live or recording and OBS is capturing the output you picked, the plugin stays silent.

To get the warning while you're live, do one of these:

- Play it on an output that OBS doesn't capture.
- Capture your programs one by one with **Application Audio Capture**, instead of all desktop audio.

It can't check anything outside OBS, such as a virtual mixer that sends your headset sound to the stream, or another recording program. Your mic can also pick the warning up if you play it on speakers.

## All settings

| Setting | What it does | At first |
|---|---|---|
| Warn me when I talk while muted | Turns the warning on or off | On |
| Mic to watch | The mic to check. Automatic takes the mic in the current scene | Automatic |
| Play the warning on | Where you hear it. If that output is unplugged, it plays nowhere else | Windows' communications device |
| Sound file | Your own MP3 or WAV. Only the first 15 seconds are played | The included sound |
| Volume | How loud the warning is | 60 % |
| Quietest speech to react to | Left reacts to quieter speech, right ignores more | -50 dB |
| Talk for this long first | Keeps coughs and single words from setting it off | 800 ms |
| Wait this long before warning again | The pause after a warning | 10 s |
| Only while streaming, recording or using the virtual camera | No warnings the rest of the time | Off |
| Stay silent if the warning would be heard on stream | See above | On |
| Second mic | Listens when the main mic is muted in Windows or by a button | None |
| Also watch for the mic's own mute button | Treats complete silence from the main mic as muted | Off |

## Good to know

- It listens for a human voice. Other people talking, or music and games that your mic picks up, can set it off too.
- For a camera's mic (Video Capture Device) or an ASIO source, only the OBS mute is noticed.
- It is light: about 0.1 to 0.3 % of one CPU core and 2 to 4 MB of memory, measured in OBS 33.0.1 on a Ryzen 9 7950X.

## Remove it

Close OBS and delete the folder `C:\ProgramData\obs-studio\plugins\mute-alarm`.

## Made with AI

The code, tests, documentation and warning sound were made with Claude, an AI coding tool by Anthropic. The project's owner decided what the plugin should do and tried it in their own OBS setup. Found a problem? Please [open an issue](https://github.com/hyrax0740/mute-alarm/issues).

## Licence

Free and open source under GPL-2.0-or-later, like OBS Studio. See [LICENSE](LICENSE). The included `alarm.mp3` was made for this project and has the same licence.

Want to build it yourself or see how it works? Read [BUILDING.md](BUILDING.md).

[Muted Notification](https://github.com/univrsal/muted-notification) is an older plugin that warns about the OBS mute, and it also runs on Linux and macOS. No code was taken from it.
