# Console Connector for PlayStation

Shows and plays a PlayStation 4 or 5 on a Windows PC over the home network, for another program:
it has no window of its own. [FlatVR](https://flat-vr.com) starts it, reads the console's picture from
shared textures and shows it on a big screen in a VR headset. Sound goes to the PC's default output,
and the PC's gamepad to the console.

It is written by natpoh, who also makes FlatVR. **It is not a program of Sony's.** Sony neither made it nor
endorses it and has nothing to do with it. "PlayStation", "PS4", "PS5", "DualShock" and "DualSense"
are trademarks of Sony Interactive Entertainment, used here only to say what the program works with.

## What was tried

| | |
|---|---|
| PS4, system 14.05 | an earlier build paired with it and played 1280x720 at 60 for minutes (29 December 2026) |
| PS5; 1080 lines from a PS4 Pro | never on a real one |
| PS4 on 7.x to 13.x | never on a real one |
| PS4 below 7.0 | cannot be paired |

Everything is tried against a stand-in console (`tools/console_double.py`), written from the same
knowledge as the program: it shows that the two agree, not what a real console does.

Not in it: H.265 and HDR, the microphone, the headset jack and the triggers' resistance of a
DualSense, playing over the Internet, signing in at Sony.

## Using it

Windows 10 or 11, 64 bits. Nothing has to be installed; a Windows N edition needs Microsoft's Media
Feature Pack. Remote Play has to be switched on in the console's settings, and to wake it from rest
mode, also in its power settings.

    console-connector.exe version
    console-connector.exe discover [--host ADDRESS] [--seconds 2]
    console-connector.exe pair --store FILE --host ADDRESS --pin 12345678 --account ACCOUNT
    console-connector.exe list --store FILE
    console-connector.exe forget --store FILE --name CONSOLE
    console-connector.exe wake --store FILE --name CONSOLE [--host ADDRESS]
    console-connector.exe stream --store FILE [--name CONSOLE] [--host ADDRESS] [--wake]
        [--height 360|540|720|1080] [--fps 30|60] [--bitrate KBPS] [--no-audio] [--no-pad]
        [--share NAME] [--adapter LUID] [--dump FILE.h264] [--seconds N] [--verbose]

- `--pin` is the number of eight digits that the console shows under "Link Device" or "Add Device" in its
  Remote Play settings.
- `--account` is the number of the PSN account that is signed in on the console: its 8 bytes, the
  lowest first, in base64. The program does not find it out and never asks for a password; FlatVR gets
  it in another way.
- `--store` is the file with the paired consoles. **It holds the keys that open them, as plain text:
  give it to nobody.**
- `--bitrate` takes 500 to 50000 kbit/s. Without it, or with 0, it is 2000, 6000, 10000 or 15000 for 360,
  540, 720 or 1080 lines. It is a wish; how far a console follows it is for the console.

`discover` asks every home network the PC is on. Apart from that, the program talks to the console and to
nobody else: nothing goes to the Internet.

### What it answers

One JSON object a line on stdout, UTF-8. `version` needs neither a console nor a network:

    {"event":"version","name":"console-connector","version":"0.9.0"}

| Command | Its lines |
|---|---|
| `discover` | `console` for each one: `name`, `type`, `host`, `id`, `system_version`, `ready` (false: rest mode), `app`; then `done` |
| `pair` | `pairing`, `paired`: `name`, `id`, `host`, `type` |
| `list` | `paired` for each one, then `done` |
| `forget`, `wake` | `forgot`: `name`; `waking`: `host` |
| `stream` | see below |

What went wrong is an `error` with a `message` for the person, and the exit code is not 0.

`stream` says, in this order:

- `waking`, with `--wake`, where the console was at rest; it is waited for 45 s at most.
- `connecting`: `name`, `host`, the size and rate asked for, `decoder` ("card" or "processor").
- `console_busy`: `seconds`, where the console is in use, or still thinks so after an earlier game. It is asked
  again every second for so long.
- `login_pin_request`: `incorrect`, where the console's user has a passcode.
- `connected`: `model` ("PS4", "PS4 Pro", "PS5") and `max_height`, both only where the console said so.
- `audio`: `ok`, and `channels` and `rate`, or `message`.
- `streaming`: `width`, `height`, `first_picture_s`, at the first picture shown.
- `stats` every second: `fps`, `kbps`, `width`, `height`. `kbps` is the H.264 that came in whole pictures.
- `gamepad`: `connected`, `name`.
- `ended`: `reason`, `detail`, `hint` (for the person; empty where we stopped it), `pictures`.

It takes lines on stdin: `quit`, `rest` (puts the console to rest and ends), `pin 1234` (the passcode). It also
ends when stdin closes.

With `--share NAME` the decoded pictures are three shared Direct3D 11 textures. How to read them is in
`media/rpb_frame_share.h`; `tests/watch.cpp` is a small example.

stderr is the log, with the time of day on each line. It never holds a key, an account number, a
passcode or an address. Its last lines say who ended a game and how.

### The gamepad

A DualShock 4 or a DualSense over USB or Bluetooth, with its touchpad, motion and rumble; any other
through XInput, where Back and Start together are the PS button. The one last touched plays. Over
Bluetooth the program makes a PlayStation pad send its full reports, and it goes on so until it is linked
again: older games that read it through DirectInput may not see it till then.

## Building it

Visual Studio 2022 or newer with C++, CMake, Ninja and vcpkg, all in its own installer.

    build.bat                 dist\: the exe, this file and the licences
    build.bat checks          the checks too, and a copy that cannot leave this PC
    python tools\pack.py      release\: the archive, with its size and SHA-256

The first build makes OpenSSL and Opus from source.

## Testing it

Needs Python 3.10 or newer with `pycryptodomex`, `cryptography` and `numpy`, and `ffmpeg` in the PATH. No
console is needed, and nothing leaves the PC.

    build\bridge-checks.exe tests\check-values.json
    python tests\scenarios.py [part of a name] [--exe ANOTHER.exe]
    build\bridge-checks.exe pads          what this PC's own gamepads send

For tests of your own take `build\bridge-here.exe`: it finds no network but this PC and refuses every
address that does not begin with 127.

| Folder | What |
|---|---|
| `src/` | the protocol, and the program: `main.cpp` (commands), `stream_command.cpp` (a game), `pad_in.cpp`, `ps_pad.cpp`, `hid.cpp` (gamepads) |
| `media/` | Windows' H.264 decoder, the shared textures, sound, JSON lines |
| `keys/` | fixed values from Sony's program; not ours |
| `tests/`, `tools/` | the checks and scenarios; the stand-in console, the archive |

Where every fact about the protocol comes from: [PROTOCOL.md](PROTOCOL.md).

## Licence

Our code is under the [MIT License](LICENSE). Parts of it follow programs of others, and the exe contains
two libraries: [licenses/THIRD-PARTY.txt](licenses/THIRD-PARTY.txt).

**The values in `keys/fixed_keys.txt` come from Sony's Remote Play program. They are not ours, and the MIT
licence does not cover them.** Whoever holds rights in them can write on the
[Issues page](https://github.com/natpoh/Console-Connector-for-PlayStation/issues), and they will be taken down.
