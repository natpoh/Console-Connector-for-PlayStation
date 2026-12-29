"""The finished bridge against the stand-in console, command by command.

    build.bat checks
    python tests/scenarios.py [part of a name] [--exe dist/<name>.exe] [--jobs 5] [--keep]

Every case has a stand-in of its own on an address of its own (127.0.0.x), so that
several run at once. Nothing leaves this PC: only `discover` ever asks a whole
network, and it is tried with build/bridge-here.exe, which cannot. Nothing
is heard, and no gamepad is read but where a case says so: the made-up ones of
made_up_pads.cpp, which only bridge-here.exe knows. All keys are made up.
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import traceback
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
TOOLS = HERE / "tools"
sys.path.insert(0, str(TOOLS))
import compare                                          # noqa: E402
import paths                                            # noqa: E402
from console_double import Media                        # noqa: E402

EXE = next((HERE / "dist").glob("*.exe"), None)
EXE_HERE = HERE / "build/bridge-here.exe"
CHECKS = HERE / "build/bridge-checks.exe"
ACCOUNT = "AQIDBAUGBwg="
PIN = "12345678"
ID = "a1b2c3d4e5f6"                                     # (the stand-in's own begins like the PIN)
SECRETS = (PIN, ACCOUNT, "3031323334353637", "01234567", "000102030405060708090a0b0c0d0e0f", "4711", "9375")
MEDIA = {}


class Bridge:
    """One run of the program: its lines as they come, and its stdin."""

    def __init__(self, *args, exe=None, **env):
        self.start = time.time()
        self.p = subprocess.Popen([str(exe or EXE), *map(str, args)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  env={**os.environ, **env})
        self.lines, self.log, self.at = [], b"", 0
        self.change = threading.Condition()
        self.readers = [threading.Thread(target=f, daemon=True) for f in (self.read, self.read_log)]
        for r in self.readers:
            r.start()

    def read(self):
        for raw in self.p.stdout:
            assert raw.startswith(b'{"event":"') and raw.endswith(b"}\n"), raw
            with self.change:
                self.lines.append((time.time() - self.start, json.loads(raw.decode("utf-8")), raw))
                self.change.notify_all()

    def read_log(self):
        self.log = self.p.stderr.read()

    def next(self, event, seconds=10, but=("stats", "gamepad", "audio")):
        """The next line; it has to be this one, the named ones aside."""
        end = time.time() + seconds
        with self.change:
            while True:
                while self.at < len(self.lines):
                    _, line, _ = self.lines[self.at]
                    self.at += 1
                    if line["event"] == event:
                        return line
                    assert line["event"] in but, f"{line} where {event} is due"
                assert time.time() < end and (self.p.poll() is None or self.readers[0].is_alive()), f"no {event}; {self.log[-300:]}"
                self.change.wait(0.1)

    def say(self, line):
        self.p.stdin.write(line.encode() + b"\n")
        self.p.stdin.flush()

    def end(self, code=0, seconds=5):
        """How long it took to be gone."""
        start = time.time()
        try:
            is_ = self.p.wait(seconds)
        finally:
            self.p.kill()
        for r in self.readers:
            r.join(2)
        said = b"".join(raw for _, _, raw in self.lines) + self.log
        for s in SECRETS:
            assert s.encode() not in said, f"the made-up secret {s} is in its output: {said[-600:]}"
        assert is_ == code, f"exit code {is_}, not {code}; {self.log[-300:]}"
        for line in self.log.decode().splitlines():
            assert re.match(r"[0-2]\d:[0-5]\d:[0-5]\d\.\d{3} \[bridge\] \S", line), line
        assert b"127.0.0." not in self.log, "an address in the log"
        return time.time() - start

    def names(self):
        return [line["event"] for _, line, _ in self.lines]


class Case:
    def __init__(self, number, name, folder):
        self.host = f"127.0.0.{number + 10}"
        self.name, self.folder = name, Path(folder)
        self.store = self.folder / "спарені.txt"
        self.console = None
        self.read_to = 0
        self.notes = []

    def stand_in(self, *options, host=None):
        self.console_log = self.folder / "console.log"
        self.console = subprocess.Popen(
            [sys.executable, "-u", str(TOOLS / "console_double.py"), "--host", host or self.host, "--minutes", "1.2", "--id", ID,
             "--sent", str(self.folder / "sent.txt"), *map(str, options)],
            stdout=self.console_log.open("wb"), stderr=subprocess.STDOUT)
        self.console_says(" at 127.")

    def console_says(self, text, seconds=10):
        end = time.time() + seconds
        while text not in self.console_text():
            assert time.time() < end, f"the console never said {text!r}: {self.console_text()[-400:]}"
            time.sleep(0.05)

    def console_next(self, *lines, seconds=3):
        """All of these lines come, in any order, and after those that were waited for before."""
        end, start = time.time() + seconds, self.read_to
        for line in lines:
            while (at := self.console_text().find(line + "\n", start)) < 0:
                assert time.time() < end, f"the console never heard {line!r}: {self.console_text()[start:][-700:]!r}"
                time.sleep(0.01)
            self.read_to = max(self.read_to, at + len(line))

    def console_text(self):
        return self.console_log.read_text("utf-8", "replace")

    def pair(self, type_="PS4", host=None):
        host = host or self.host
        b = Bridge("pair", "--store", self.store, "--host", host, "--pin", PIN, "--account", ACCOUNT)
        assert b.next("pairing") == {"event": "pairing", "host": host, "type": type_}
        assert b.next("paired") == {"event": "paired", "name": "DOUBLE", "id": ID, "host": host, "type": type_}
        b.end()

    def stream(self, *options, sound=False, pad=False, exe=None, **env):
        quiet = ([] if sound else ["--no-audio"]) + ([] if pad else ["--no-pad"])
        return Bridge("stream", "--store", self.store, *quiet, *options, exe=exe, **env)

    def dumped(self, path, least, whole=True, height=720):
        """The pictures it decoded are the console's, byte for byte, and just those that have to come:
        what the console lost beyond repair may be missing, up to the next key picture, and nothing else."""
        sets, pictures, _ = got = compare.read(path)
        media, sent = MEDIA[height], self.folder / "sent.txt"
        should = compare.should_come(sent, media)
        wrong = next((i for i, (p, at) in enumerate(zip(pictures, should)) if p != media.pictures[at]), None)
        assert wrong is None, f"picture {wrong} is not number {should[wrong]} of the film"
        # (the last ones were still on their way)
        assert least <= len(pictures) <= len(should) <= len(pictures) + 12, (len(pictures), len(should))
        said = compare.compare(*got, media)
        assert said[1].endswith("right") and (said[-1].endswith("content") or not whole), said
        beyond = [line for line in sent.read_text().splitlines() if line.endswith(" 1")]
        if beyond:
            self.notes.append(f"{len(beyond)} pictures were lost beyond repair")
        return len(pictures)

    def clean(self, wrong="'wrong': 'nothing'", moved=False):
        self.console_says("sums:")
        text = self.console_text()
        assert wrong in text and "cannot read" not in text and "request:" not in text and "LOST" not in text, text[-900:]
        assert moved or "motion" not in text, "it says that a pad moves where none does"

    def close(self):
        if self.console:
            self.console.kill()
            self.console.wait()


def plays(c, type_, *console, least=150):
    """Pair, list, stream, quit."""
    c.stand_in("--loss", 1, "--shuffle", *console)
    c.pair(type_)
    b = Bridge("list", "--store", c.store)
    assert b.next("paired")["name"] == "DOUBLE" and b.next("done")
    b.end()
    dump = c.folder / "out.h264"
    b = c.stream("--name", "DOUBLE", "--height", 720, "--fps", 60, "--dump", dump)
    line = b.next("connecting")
    c.notes.append(line["decoder"])
    assert line == {"event": "connecting", "name": "DOUBLE", "host": c.host, "width": 1280, "height": 720, "fps": 60, "decoder": line["decoder"]}
    b.next("connected")
    line = b.next("streaming")
    assert (line["width"], line["height"]) == (1280, 720)
    c.notes.append(f"first picture after {line['first_picture_s']} s")
    fps = [b.next("stats")["fps"] for _ in range(4)]
    assert all(50 < f < 70 for f in fps), fps
    asked = time.time()
    b.say("quit")
    ended = b.next("ended")
    assert (ended["reason"], ended["hint"]) == ("Stopped", "") and ended["pictures"] >= least, ended
    b.end()
    c.notes.append(f"gone {time.time() - asked:.2f} s after quit")
    n = c.dumped(dump, least)
    assert abs(n - ended["pictures"]) <= 1, (n, ended)
    c.notes.append(f"{n} pictures, all right")
    c.clean()
    assert "goodbye: Client Disconnecting" in c.console_text() and "control connection closed" in c.console_text()


def ps4_755(c): plays(c, "PS4", "--system", "07550001")
def ps4_960(c): plays(c, "PS4", "--system", "09600001")
def ps4_1405(c): plays(c, "PS4", "--system", "14050001")
def ps5(c): plays(c, "PS5", "--ps5", "--system", "10200000")


def positions_wrap(c):
    c.stand_in("--loss", 1, "--positions", 4294000000, "--numbers", 65400, "--early", "--mtu", 1300)
    c.pair()
    dump = c.folder / "out.h264"
    b = c.stream("--dump", dump, "--seconds", 4)
    b.next("ended", 15, ("connecting", "connected", "streaming", "stats"))
    b.end()
    c.notes.append(f"{c.dumped(dump, 200)} pictures")
    c.clean()
    assert "from them, 1" in c.console_text()


def heavy_loss(c):
    c.stand_in("--loss", 8, "--repair", 10)
    c.pair()
    dump = c.folder / "out.h264"
    b = c.stream("--dump", dump, "--seconds", 6)
    ended = b.next("ended", 25, ("connecting", "connected", "streaming", "stats"))
    b.end()
    c.notes.append(f"{ended['pictures']} pictures")
    c.dumped(dump, 30, False)


def shared_pictures(c):
    c.stand_in()
    c.pair()
    share, picture = f"psb-test-{c.host}", c.folder / "shared.bmp"
    watch = subprocess.Popen([str(CHECKS), "watch", share, str(picture)], stdout=subprocess.PIPE)
    b = c.stream("--share", share, "--seconds", 4)
    b.next("ended", 15, ("connecting", "connected", "streaming", "stats"))
    b.end()
    said = watch.communicate(timeout=5)[0].decode().splitlines()
    assert "generation 1: 1280x720, header 1280x720" in said, said
    c.notes.append(said[-1])
    adapter = next(l.split()[1] for l in said if l.startswith("adapter"))
    frame, right = like(picture)
    assert right > 0.9, right
    c.notes.append(f"it is the console's picture {frame}: {right:.1%} of its points within 4 of 255")
    b = c.stream("--share", share, "--adapter", adapter, "--seconds", 1)
    b.next("ended", 15, ("connecting", "connected", "streaming", "stats"))
    b.end()
    assert b"was not found" not in b.log
    b = c.stream("--share", share, "--adapter", "0x7fffffff00000001", "--seconds", 1)
    b.next("ended", 15, ("connecting", "connected", "streaming", "stats"))
    b.end()
    assert b"was not found" in b.log


def like(bmp, height=720):
    """Which of the console's pictures a shared one is, and how many of its points have the right colour.
    (At sharp edges they differ: a picture has half as many colours as points, and the card spreads
    them another way than ffmpeg.)"""
    import numpy as np
    shape = (height, height * 16 // 9, 3)
    b = np.frombuffer(bmp.read_bytes()[54:], np.uint8).reshape(*shape[:2], 4)[:, :, :3].astype(np.int16)
    p = subprocess.Popen(["ffmpeg", "-v", "error", "-colorspace", "bt709", "-color_range", "tv", "-i", str(MEDIA[height].path), "-frames:v", "260",
                          "-vf", "scale=in_color_matrix=bt709:in_range=tv:out_range=pc", "-pix_fmt", "bgr24", "-f", "rawvideo", "-"], stdout=subprocess.PIPE)
    best = (1e9, 0, None)
    size, number = height * height * 16 // 9 * 3, 0
    while len(raw := p.stdout.read(size)) == size:
        f = np.frombuffer(raw, np.uint8).reshape(shape)
        best = min(best, (float(np.mean((f[::4, ::4].astype(np.int16) - b[::4, ::4]).astype(np.float32) ** 2)), number, f), key=lambda x: x[0])
        number += 1
    p.wait()
    return best[1], float(np.mean(np.abs(best[2].astype(np.int16) - b).max(2) <= 4))


def pro_1080(c):
    """1080 lines from a PS4 Pro: the wish, the pictures, what is told of them."""
    c.stand_in("--pro", "--height", 1080)
    c.pair()
    share, picture, dump = f"psb-test-{c.host}", c.folder / "shared.bmp", c.folder / "out.h264"
    watch = subprocess.Popen([str(CHECKS), "watch", share, str(picture)], stdout=subprocess.PIPE)
    b = c.stream("--share", share, "--height", 1080, "--seconds", 4, "--dump", dump)
    assert b.next("connected", 10, ("connecting",)) == {"event": "connected", "model": "PS4 Pro", "max_height": 1080}
    line = b.next("streaming")
    assert (line["width"], line["height"]) == (1920, 1080), line
    stats = [b.next("stats") for _ in range(3)]
    b.next("ended", 15, ("stats",))
    b.end()
    assert "open: 1920x1080 at 60, {'bwKbpsSent': 15000," in c.console_text()
    n = c.dumped(dump, 200, height=1080)
    real = dump.stat().st_size * 8 / 1000 / (n / 60)
    c.notes.append(f"kbps told {[l['kbps'] for l in stats]}, by the pictures themselves {real:.0f}")
    assert all((l["width"], l["height"]) == (1920, 1080) and abs(l["kbps"] / real - 1) < 0.2 and l["fps"] > 50 for l in stats), stats
    said = watch.communicate(timeout=5)[0].decode().splitlines()
    assert "generation 1: 1920x1080, header 1920x1080" in said, said
    c.notes.append(said[-1])
    frame, right = like(picture, 1080)
    c.notes.append(f"it is the console's picture {frame}: {right:.1%} of its points within 4 of 255")
    assert right > 0.9, right
    c.clean()


def the_size_that_comes(c):
    """Not the one that was asked for: a Pro that sends 720 lines though it is asked for 1080."""
    c.stand_in("--pro")
    c.pair()
    b = c.stream("--height", 1080, "--seconds", 1.5)
    line = b.next("streaming", 10, ("connecting", "connected"))
    assert (line["width"], line["height"]) == (1280, 720), line
    line = b.next("stats")
    assert (line["width"], line["height"]) == (1280, 720), line
    b.next("ended", 5, ("stats",))
    b.end()
    assert "open: 1920x1080" in c.console_text()


def wishes(c):
    """What the console is asked for: sizes, bit rates, and what each console can."""
    c.stand_in()
    c.pair()
    for options, asked in (((), "1280x720 at 60, {'bwKbpsSent': 10000,"), (("--height", 1080), "1280x720 at 60, {'bwKbpsSent': 10000,"),
                           (("--height", 540), "960x540 at 60, {'bwKbpsSent': 6000,"), (("--height", 360, "--fps", 30), "640x360 at 30, {'bwKbpsSent': 2000,"),
                           (("--bitrate", 30000), "1280x720 at 60, {'bwKbpsSent': 30000,"), (("--bitrate", 1), "1280x720 at 60, {'bwKbpsSent': 500,"),
                           (("--bitrate", 99999), "1280x720 at 60, {'bwKbpsSent': 50000,"), (("--bitrate", 0), "1280x720 at 60, {'bwKbpsSent': 10000,")):
        at = len(c.console_text())
        b = c.stream(*options)
        assert b.next("connected", 10, ("connecting",)) == {"event": "connected", "model": "PS4", "max_height": 720}
        b.say("quit")
        b.next("ended", 5, ("streaming", "stats"))
        b.end()
        assert "open: " + asked in c.console_text()[at:], (options, c.console_text()[at:])


def sound(c):
    c.stand_in("--silence")
    c.pair()
    b = c.stream("--seconds", 3, sound=True)
    b.next("connected", 10, ("connecting",))
    line = b.next("audio", 5, ())
    c.notes.append(str(line))
    assert line["ok"] is True and (line["channels"], line["rate"]) == (2, 48000) or line["ok"] is False and line["message"], line
    b.next("ended", 15, ("streaming", "stats"))
    b.end()


def gamepad(c):
    """The PC's own pad, where there is one, is read; nothing has to be pressed."""
    c.stand_in()
    c.pair()
    b = c.stream("--seconds", 3, pad=True)
    b.next("ended", 15, ("connecting", "connected", "streaming", "stats", "gamepad"))
    b.end()
    c.notes.append("a pad is there" if "gamepad" in b.names() else "no pad on this PC")
    c.clean()
    assert "sticks" in c.console_text()


class MadeUpPad:
    """A pad of Sony's as made_up_pads.cpp shows it to the bridge, and its report by where things stand in it."""
    # name, product, link, console, head, length, sticks, buttons, L2, turning, acceleration, touches
    KINDS = {
        "ds4_usb": ("DualShock 4", "09CC", "usb", "PS4", "01", 64, 1, 5, 8, 13, 19, 35),
        "ds4_first_usb": ("DualShock 4", "05C4", "usb", "PS4", "01", 64, 1, 5, 8, 13, 19, 35),
        "ds4_bluetooth": ("DualShock 4", "09cc", "bluetooth", "PS4", "11c000", 547, 3, 7, 10, 15, 21, 37),
        "ds4_short": ("DualShock 4", "09cc", "bluetooth", "PS4", "01", 547, 1, 5, 8, 0, 0, 0),
        "dualsense_usb": ("DualSense", "0CE6", "usb", "PS5", "01", 64, 1, 8, 5, 16, 22, 33),
        "dualsense_bluetooth": ("DualSense", "0ce6", "bluetooth", "PS5", "3100", 78, 2, 9, 6, 17, 23, 34),
        "edge_usb": ("DualSense", "0DF2", "usb", "PS5", "01", 64, 1, 8, 5, 16, 22, 33),
    }

    def __init__(self, c, kind):
        (self.name, self.product, self.link, self.type, head, self.size, self.sticks, self.buttons, self.l2,
         self.turning, self.pull, self.touches) = self.KINDS[kind]
        self.head = bytes.fromhex(head)
        self.file = c.folder / "pads.txt"
        self.file.write_bytes(b"")

    def say(self, line):
        with self.file.open("ab") as f:
            f.write(line.encode() + b"\n")

    def plug(self):
        self.say(f"plug pad {self.link} {self.product}")

    def send(self, sticks=(128,) * 4, hat=8, bits=0, l2=0, r2=0, finger=None, turning=(0, 0, 0), pull=(0, 8192, 0)):
        """bits: of the three bytes of buttons, the hat's four among them left alone."""
        b = bytearray(self.size)
        b[:len(self.head)] = self.head
        b[self.sticks:self.sticks + 4] = bytes(sticks)
        b[self.buttons:self.buttons + 3] = (bits | hat).to_bytes(3, "little")
        b[self.l2:self.l2 + 2] = bytes((l2, r2))
        if self.touches:
            struct.pack_into("<3h", b, self.turning, *turning)
            struct.pack_into("<3h", b, self.pull, *pull)
            b[self.touches] = b[self.touches + 4] = 0x80
            if finger:
                number, x, y = finger
                b[self.touches:self.touches + 4] = bytes((number, x & 255, x >> 8 | (y & 15) << 4, y >> 4))
        self.say(f"pad {b.hex()}")

    def shaken(self):
        """Left and right of the last report it was sent, which has to be right in the rest."""
        lines = Path(f"{self.file}.out").read_text().splitlines()
        if not lines:
            return None
        b = bytes.fromhex(lines[-1].split()[1])
        if self.name == "DualShock 4" and self.link == "usb":
            assert len(b) == 32 and b[:4] == bytes((5, 1, 0, 0)) and not any(b[6:]), b.hex()
            return b[5], b[4]
        if self.name == "DualSense" and self.link == "usb":
            assert len(b) == 48 and b[:3] == bytes((2, 3, 0)) and not any(b[5:]), b.hex()
            return b[4] * 2, b[3] * 2
        assert len(b) == 78 and zlib.crc32(b"\xa2" + b[:74]) == struct.unpack("<I", b[74:])[0], b.hex()
        if self.name == "DualShock 4":
            assert b[:6] == bytes((0x11, 0xc4, 0, 1, 0, 0)) and not any(b[8:74]), b.hex()
            return b[7], b[6]
        assert b[:5] == bytes((0x31, 0, 0x10, 3, 0)) and not any(b[7:74]), b.hex()
        return b[6] * 2, b[5] * 2


def sony_pad(c, kind):
    """There from the start: every control reaches the console and is let go; pulled out with all held; plugged in again."""
    pad = MadeUpPad(c, kind)
    c.stand_in("--loss", 2, *(["--ps5", "--system", "10200000"] if pad.type == "PS5" else []))
    c.pair(pad.type)
    pad.plug()
    pad.send()
    b = c.stream(pad=True, exe=EXE_HERE, BRIDGE_PADS=str(pad.file))
    b.next("streaming", 15, ("connecting", "connected", "stats", "gamepad"))
    assert [l for _, l, _ in b.lines if l["event"] == "gamepad"] == [{"event": "gamepad", "connected": True, "name": pad.name}], b.lines

    names = {4: "square", 5: "cross", 6: "circle", 7: "triangle", 8: "L1", 9: "R1", 12: "share", 13: "options", 14: "L3", 15: "R3",
             16: "PS", 17: "touchpad"}
    for bit, name in names.items():
        pad.send(bits=1 << bit)
        c.console_next(f"pad: {name} 255")
        if name == "cross":                             # (then the stand-in shakes the pad)
            end = time.time() + 3
            while pad.shaken() != (200, 90):
                assert time.time() < end, pad.shaken()
                time.sleep(0.02)
        pad.send()
        c.console_next(f"pad: {name} 0")
    way = ("up", "right", "down", "left")
    for hat in range(8):
        pressed = {way[hat // 2], way[(hat + 1) // 2 % 4]}
        pad.send(hat=hat)
        c.console_next(*[f"pad: {n} 255" for n in pressed])
        pad.send()
        c.console_next(*[f"pad: {n} 0" for n in pressed])
    for i in range(4):
        for raw, should in ((0, -32768), (255, 32767)):
            pad.send(sticks=[raw if n == i else 128 for n in range(4)])
            c.console_next("sticks " + str(tuple(should if n == i else 0 for n in range(4))))
    pad.send()
    c.console_next("sticks (0, 0, 0, 0)")
    pad.send(l2=77, r2=255)
    c.console_next("pad: L2 77", "pad: R2 255")
    pad.send()
    c.console_next("pad: L2 0", "pad: R2 0")
    if pad.touches:
        pad.send(finger=(9, 960, 471 if pad.name == "DualShock 4" else 540))
        c.console_next("pad: finger 0 at 960 471")
        pad.send(finger=(9, 100, 0))
        c.console_next("pad: finger 0 at 100 0")
        pad.send()
        c.console_next("pad: finger 0 lifted")
        pad.send(turning=(0, 1440, 0))                  # 90 degrees a second: no measures here, so as pads are made
        c.console_next("motion turning [0, 90, 0] pull [0.0, 1.0, 0.0] held [0.0, 0.0, 0.0, 1.0]")
        pad.send(pull=(0, 0, 8192))
        end = time.time() + 3
        while "pull [0.0, 0.0, 1.0]" not in c.console_text():
            assert time.time() < end, "it never said that it stands on its edge"
            time.sleep(0.01)

    everything = dict(sticks=(255, 0, 255, 0), hat=1, bits=0x03f3f0, l2=200, r2=100, **({"finger": (11, 5, 6)} if pad.touches else {}))
    held = [*names.values(), "up", "right"]
    pad.send(**everything)
    c.console_next(*[f"pad: {n} 255" for n in held], "pad: L2 200", "pad: R2 100", "sticks (32767, -32768, 32767, -32768)")
    pad.say("unplug pad")
    c.console_next(*[f"pad: {n} 0" for n in [*held, "L2", "R2"]], "sticks (0, 0, 0, 0)", *(["pad: finger 1 lifted"] if pad.touches else []))
    assert b.next("gamepad", 3) == {"event": "gamepad", "connected": False}
    pad.plug()
    pad.send(bits=1 << 6)
    assert b.next("gamepad", 3) == {"event": "gamepad", "connected": True, "name": pad.name}
    c.console_next("pad: circle 255")
    b.say("quit")
    b.next("ended")
    b.end()
    c.clean(moved=bool(pad.touches))


def pad_ds4_usb(c): sony_pad(c, "ds4_usb")
def pad_ds4_first_usb(c): sony_pad(c, "ds4_first_usb")
def pad_ds4_bluetooth(c): sony_pad(c, "ds4_bluetooth")
def pad_ds4_short(c): sony_pad(c, "ds4_short")
def pad_dualsense_usb(c): sony_pad(c, "dualsense_usb")
def pad_dualsense_bluetooth(c): sony_pad(c, "dualsense_bluetooth")
def pad_edge_usb(c): sony_pad(c, "edge_usb")


def rest(c):
    c.stand_in()
    c.pair()
    b = c.stream()
    b.next("streaming", 10, ("connecting", "connected"))
    b.say("rest")
    b.next("resting")
    assert b.next("ended")["hint"] == ""
    b.end()
    c.console_says("to rest")


def passcode(c):
    c.stand_in("--passcode", 4711)
    c.pair()
    b = c.stream()
    b.next("connecting")
    assert b.next("login_pin_request")["incorrect"] is False
    b.say("pin 9375")
    assert b.next("login_pin_request")["incorrect"] is True
    b.say("pin 4711")
    b.next("connected")
    b.next("streaming")
    b.p.stdin.close()                                   # FlatVR is gone: the game ends too
    assert b.next("ended")["hint"] == ""
    b.end()
    assert "goodbye" in c.console_text()


def quit_at_the_passcode(c):
    c.stand_in("--passcode", 4711)
    c.pair()
    b = c.stream()
    b.next("login_pin_request", 10, ("connecting",))
    b.say("quit")
    assert b.next("ended")["hint"] == ""
    took = b.end()
    assert took < 1, took
    b = c.stream()                                      # and the console is free again
    b.next("login_pin_request", 10, ("connecting",))
    b.say("quit")
    b.next("ended")
    b.end()


def quit_at_any_moment(c):
    """While it looks for the console, connects, tests the link, plays: always at once, never a word too many."""
    c.stand_in()
    c.pair()
    worst, seen = 0, set()
    for i in range(24):
        b = c.stream()
        time.sleep(i * 0.012)
        asked = time.time()
        b.say("quit")
        assert b.next("ended", 10, ("connecting", "connected", "streaming", "stats"))["hint"] == ""
        b.end()
        worst = max(worst, time.time() - asked)
        assert b.names()[-1] == "ended", b.names()
        seen.add(b.names()[-2] if len(b.names()) > 1 else "nothing")
    assert worst < 1.5, worst
    c.notes.append(f"24 times, after {', '.join(sorted(seen))}; the longest took {worst:.2f} s")


def wakes(c):
    c.stand_in()
    c.pair()
    c.close()
    c.console.wait()
    c.stand_in("--rest", "--slow", 3)
    b = c.stream()
    assert "rest mode" in b.next("ended")["hint"]
    b.end(1)
    b = c.stream("--wake", "--seconds", 1)
    assert b.next("waking") == {"event": "waking", "host": c.host}
    b.next("connecting", 15)
    b.next("connected", 15)
    b.next("streaming")
    b.next("ended")
    b.end()


def wake(c):
    c.stand_in()
    c.pair()
    c.close()
    c.console.wait()
    c.stand_in("--rest")
    b = Bridge("wake", "--store", c.store, "--name", "DOUBLE")
    assert b.next("waking")["host"] == c.host
    b.end()
    c.console_says("woken")
    c.console_says(" on\n")


def wakes_as_flatvr_does(c):
    """`wake`, then `discover --seconds 1.5 --host` again and again until the console says it is on;
    then the game, though the console takes a while yet to answer."""
    c.stand_in()
    c.pair()
    c.close()
    c.stand_in("--rest", "--slow", 2)
    seen = []

    def look():
        b = Bridge("discover", "--seconds", "1.5", "--host", c.host, exe=EXE_HERE)
        assert b.next("done", 5, ("console",))
        b.end()
        ready = [line["ready"] for _, line, _ in b.lines if line["event"] == "console" and line["host"] == c.host]
        assert len(ready) == 1, b.lines
        seen.append(ready[0])
        return ready[0]

    assert not look()
    b = Bridge("wake", "--store", c.store, "--name", "DOUBLE")
    b.next("waking")
    b.end()
    end = time.time() + 20
    while not look():
        assert time.time() < end, "it never woke"
    c.notes.append(f"on at the {len(seen) - 1}. look after waking")
    b = c.stream("--name", "DOUBLE", "--host", c.host, "--seconds", "0.5")
    assert b.next("ended", 20, ("connecting", "connected", "streaming", "stats"))["hint"] == ""
    b.end()


def never_ready(c):
    """It says that it is on, and takes no connection: patience has an end, and `quit` none to wait for."""
    c.stand_in()
    c.pair()
    c.close()
    c.stand_in("--rest", "--slow", 100)
    b = Bridge("wake", "--store", c.store, "--name", "DOUBLE")
    b.next("waking")
    b.end()
    c.console_says(" on\n")
    b = c.stream()
    b.next("connecting")
    time.sleep(1)
    asked = time.time()
    b.say("quit")
    assert b.next("ended")["hint"] == ""
    b.end()
    assert time.time() - asked < 1, "quit had to wait"
    b = c.stream()
    line = b.next("ended", 25, ("connecting",))
    assert 14 < time.time() - b.start < 20 and line["hint"], line
    c.notes.append(line["hint"])
    b.end(1)


def seconds(c):
    """Whole or with a dot, of `discover` and of `stream`; and what FlatVR may leave empty."""
    c.stand_in()
    c.pair()
    for given, least, most in (("0.5", 0.5, 1.1), ("1.5", 1.5, 2.1), ("2", 2, 2.6), (None, 2, 2.6)):
        b = Bridge("discover", "--host", c.host, *(["--seconds", given] if given else []), exe=EXE_HERE)
        assert b.next("done", 5, ("console",))
        took = time.time() - b.start
        b.end()
        assert least <= took <= most and "console" in b.names(), (given, took)
    for wrong in ("1,5", "", "0", "-1", "nan", "inf", "1e1", "1.5s", " 1", "61", "0x2"):
        b = Bridge("discover", "--host", c.host, "--seconds", wrong, exe=EXE_HERE)
        assert "--seconds takes seconds" in b.next("error", but=())["message"], wrong
        b.end(1)
    for given, bitrate in (("1.5", "0"), ("1", "90000")):
        b = c.stream("--seconds", given, "--bitrate", bitrate, "--host", "", "--dump", "", "--share", "", "--adapter", "", "--name", "")
        ended = b.next("ended", 15, ("connecting", "connected", "streaming", "stats"))
        b.end()
        n = float(given) * 60
        assert n - 8 <= ended["pictures"] <= n + 25, (given, ended)


def quit_while_waking(c):
    c.stand_in()
    c.pair()
    c.close()
    c.console.wait()
    c.store.write_text(c.store.read_text("utf-8").replace("regist_key=30", "regist_key=39"), "utf-8")   # (it will not wake to this)
    c.stand_in("--rest")
    b = c.stream("--wake")
    b.next("waking")
    time.sleep(1.5)
    b.say("quit")
    assert b.next("ended") == {"event": "ended", "reason": "Stopped", "detail": "", "hint": "", "pictures": 0}
    took = b.end()
    assert took < 1, took


def console_gone(c):
    c.stand_in()
    c.pair()
    b = c.stream()
    b.next("streaming", 10, ("connecting", "connected"))
    c.close()
    line = b.next("ended", 12)
    c.notes.append(line["hint"])
    assert line["hint"] and line["pictures"] > 0
    b.end(1)
    b = c.stream()
    line = b.next("ended", 12)
    assert line["hint"] == "The console did not answer. Is it on, and on the same network?", line
    b.end(1)


def log_of(b, *parts):
    """The log has these, in this order."""
    text, at = b.log.decode(), 0
    for part in parts:
        found = re.compile(part).search(text, at)
        assert found, f"no {part!r} after {at} in {text}"
        at = found.end()
    return text


def stopping(c):
    """Both sides of the console are told at once, and the log says how it went."""
    c.stand_in()
    c.pair()
    for i in range(3):
        b = c.stream()
        b.next("streaming", 10, ("connecting", "connected"))
        time.sleep(0.5)
        start = time.time()
        b.say("quit")
        b.next("ended")
        b.end()
        took = time.time() - start
        text = log_of(b, "begun: 720p at 60", "connected: PS4\n", "the first picture is shown", "we were told to quit",
                      r"over: we were told to quit; the session lasted \d", r"last from the console: picture 0\.0 s ago, sound 0\.0 s ago",
                      r"left in \d+ ms: our goodbye was confirmed after \d+ ms, its own .*; the control connection was closed by both after \d+ ms",
                      r"ended: Stopped; \d+ pictures shown")
        c.notes.append(f"gone after {took:.2f} s; " + re.search(r"left in .*", text)[0])
        assert took < 1, took
    c.console_says("control connection closed")
    c.clean()


def stopping_a_silent_console(c):
    c.stand_in("--fault", "silence", "--fault-at", 0.5)
    c.pair()
    b = c.stream()
    b.next("streaming", 10, ("connecting", "connected"))
    time.sleep(1.5)
    start = time.time()
    b.say("quit")
    b.next("ended")
    b.end()
    c.notes.append(f"gone after {time.time() - start:.2f} s")
    assert time.time() - start < 1.8
    log_of(b, "no picture comes", "left in", "our goodbye was not confirmed")


def stopping_with_loss(c):
    c.stand_in("--loss", 10)
    c.pair()
    slowest = 0
    for i in range(4):
        b = c.stream()
        b.next("streaming", 20, ("connecting", "connected"))
        time.sleep(0.3)
        start = time.time()
        b.say("quit")
        b.next("ended")
        b.end()
        slowest = max(slowest, time.time() - start)
        log_of(b, "left in .*; the control connection was closed by both")
    c.notes.append(f"at 10 % loss gone after {slowest:.2f} s at most")
    assert slowest < 1.8


def busy_late(c):
    c.stand_in("--busy-now", 5, "--busy-late")
    c.pair()
    b = c.stream()
    b.next("connecting")
    b.next("console_busy")
    b.next("streaming", 12, ("connected",))
    b.say("quit")
    assert b.next("ended")["hint"] == ""
    b.end()
    c.clean()


def busy_after_a_stop(c):
    """As a PS4 did: stopped, and started again while the console still says that it is in use."""
    c.stand_in("--busy", 6)
    c.pair()
    b = c.stream()
    b.next("streaming", 10, ("connecting", "connected"))
    b.say("quit")
    b.next("ended")
    b.end()
    start = time.time()
    b = c.stream()
    b.next("connecting")
    assert b.next("console_busy") == {"event": "console_busy", "seconds": 20}
    b.next("connected", 12)
    took = time.time() - start
    c.notes.append(f"let in after {took:.1f} s")
    assert 5 < took < 9, took
    b.next("streaming")
    b.say("quit")
    assert b.next("ended")["hint"] == ""
    b.end()
    log_of(b, "the console says that it is in use", "the console let us in after [567]", "connected")
    c.clean()


def busy_with_another(c):
    c.stand_in("--busy-now", 60)
    c.pair()
    b = c.stream()
    b.next("connecting")
    start = time.time()
    b.next("console_busy")
    line = b.next("ended", 25)
    took = time.time() - start
    assert 19 < took < 23, took
    assert line["hint"] == "Another device is using Remote Play on the console. Close it there first.", line
    b.end(1)
    b = c.stream()
    b.next("console_busy", 5, ("connecting",))
    time.sleep(0.4)
    start = time.time()
    b.say("quit")
    assert b.next("ended")["reason"] == "Stopped"
    b.end()
    assert time.time() - start < 1


def goes_wrong(c, fault, reason, detail, seconds, *log):
    """What the person is told, what the log says of it, and that the next game is as good as ever."""
    c.stand_in("--fault", fault)
    c.pair()
    b = c.stream()
    b.next("streaming", 10, ("connecting", "connected"))
    start = time.time()
    line = b.next("ended", 15)
    took = time.time() - start
    assert line["reason"] == reason and line["detail"] == detail and line["hint"], line
    assert seconds[0] <= took <= seconds[1], took
    b.end(1)
    text = log_of(b, "the first picture is shown", *log, "over: " + re.escape(detail), "last from the console:", "left in", "ended: " + reason)
    c.notes.append(re.search(r"last from the console: .*\n(?!.*last from)", text, re.S)[0].splitlines()[0])
    b = c.stream()
    b.next("streaming", 10, ("connecting", "connected"))
    b.say("quit")
    b.next("ended")
    b.end()


BROKE = "The connection to the console broke off"
def wrong_goodbye(c): goes_wrong(c, "goodbye", "The console ended the session", "the console said goodbye: a reason of its own", (1, 4))
def wrong_control(c): goes_wrong(c, "control", "The console ended the session", "control connection: closed by the console", (1, 4))
def wrong_reset(c): goes_wrong(c, "reset", "The console ended the session", "control connection: the connection broke, error 10054", (1, 4))
def wrong_silence(c): goes_wrong(c, "silence", BROKE, "stream: the console confirms nothing", (6, 9), "no picture comes; last from the console: picture 1", )
def wrong_check(c): goes_wrong(c, "check", BROKE, "stream: the console confirms nothing", (6, 9), "[1-9]\\d+ datagrams with a wrong check value")


def goes_on(c, fault, seconds, *log):
    """What must not end a game."""
    c.stand_in("--fault", fault)
    c.pair()
    b = c.stream("--seconds", seconds)
    b.next("ended", seconds + 8, ("connecting", "connected", "streaming", "stats"))
    b.end()
    text = log_of(b, "the first picture is shown", *log, "over: the time given with --seconds is over", "last from the console: picture 0", "left in .* confirmed after")
    c.notes.append(re.search(r"last from the console: (?!.*last from).*", text, re.S)[0].splitlines()[0])


def goes_on_unconfirmed(c): goes_on(c, "deaf", 13, "a message is not confirmed; last from the console: picture 0", "all messages are confirmed again")
def goes_on_refused(c): goes_on(c, "port", 5)


def pictures_stall(c):
    c.stand_in("--fault", "pictures")
    c.pair()
    b = c.stream("--seconds", 7)
    b.next("ended", 20, ("connecting", "connected", "streaming", "stats"))
    b.end()
    text = log_of(b, r"no picture comes; last from the console: picture 1\.\d s ago, sound 0\.0 s ago", r"pictures come again, after 3\.\d s",
                  "over: the time given with --seconds is over")
    c.clean()


def crash_in_the_log(c):
    for words, said in ((["crash"], r"CRASHED: exception 0xc0000005 at \w+\.\w+\+0x[0-9a-f]+"), (["crash", "x"], "CRASHED: nobody caught: as asked")):
        p = subprocess.run([str(CHECKS), *words], stderr=subprocess.PIPE, timeout=10)
        assert p.returncode != 0 and re.search(said, p.stderr.decode()), p
        c.notes.append(p.stderr.decode().strip())


def no_picture(c):
    c.stand_in("--no-pictures")
    c.pair()
    b = c.stream()
    b.next("connected", 10, ("connecting",))
    start = time.time()
    line = b.next("error", 40)
    c.notes.append(f"after {time.time() - start:.0f} s: {line['message']}")
    assert b.next("ended")["hint"] == line["message"]
    b.end(1)


def refusals(c):
    c.stand_in("--account", "ff" * 8)
    b = Bridge("pair", "--store", c.store, "--host", c.host, "--pin", PIN, "--account", ACCOUNT)
    b.next("pairing")
    assert "another PSN account" in b.next("error")["message"]
    b.end(1)
    b = Bridge("pair", "--store", c.store, "--host", c.host, "--pin", "87654321", "--account", ACCOUNT)
    b.next("pairing")
    assert "did not take the number" in b.next("error")["message"]
    b.end(1)
    assert not c.store.exists()
    assert c.console_text().count("POST ") == 2         # it asks once, and never again by itself
    c.close()
    c.console.wait()
    for options, words in ((("--system", "05050001"), "too old"), (("--rest",), "rest mode")):
        c.stand_in(*options)
        b = Bridge("pair", "--store", c.store, "--host", c.host, "--pin", PIN, "--account", ACCOUNT)
        assert words in b.next("error", but=("pairing",))["message"]
        b.end(1)
        c.close()
        c.console.wait()
    b = Bridge("pair", "--store", c.store, "--host", c.host, "--pin", PIN, "--account", ACCOUNT)
    line = b.next("error")
    assert "does not answer" in line["message"] and b.end(1) < 1


def other_version(c):
    """The search says 14.05 and the console wants the old way: it names it, and gets it."""
    c.stand_in("--system", "07510001")
    c.pair()
    c.close()
    c.console.wait()
    c.stand_in("--system", "07510001", "--claims", "14050001")
    b = c.stream("--seconds", 1)
    b.next("ended", 15, ("connecting", "connected", "streaming", "stats"))
    b.end()
    assert "refused, 80108b11" in c.console_text()


def finding(c):
    """The whole network, which is this PC here, and one address."""
    c.stand_in("--id", "aabbccddeeff", host="127.0.0.1")
    first = c.console
    try:
        c.stand_in("--ps5", "--rest", "--system", "10200000")
        b = Bridge("discover", "--host", c.host, "--seconds", 1, exe=EXE_HERE)
        found = {}
        for _ in range(2):
            line = b.next("console")
            found[line["type"]] = line
        b.next("done", but=())
        b.end()
    finally:
        first.kill()
    assert found["PS4"] == {"event": "console", "name": "DOUBLE", "type": "PS4", "host": "127.0.0.1", "id": "aabbccddeeff",
                            "system_version": "14050001", "ready": True, "app": "Test Picture"}, found
    assert found["PS5"]["ready"] is False and found["PS5"]["host"] == c.host, found


def version(c):
    """One line, without a console or a network, and the same as the build file has."""
    b = Bridge("version")
    line = b.next("version", but=())
    b.end()
    text = (HERE / "CMakeLists.txt").read_text("utf-8")
    assert line == {"event": "version", "name": re.search(r'BRIDGE_NAME "(.+?)"', text)[1], "version": re.search(r"VERSION (\d\S+) LANG", text)[1]}, line
    assert EXE.stem == line["name"]
    c.notes.append(json.dumps(line))


def no_folder_names(c):
    """Nothing in the exe tells where it, or a library in it, was built."""
    found = paths.paths(EXE)
    assert not found, found[:5]


def wrong_words(c):
    c.store.write_text("[console]\nname=X\nid=1\nhost=127.0.0.250\ntype=PS4\nregist_key=30\nrp_key=" + "0" * 32 + "\n", "utf-8")
    for args in ([], ["nothing"], ["stream", "--store", c.store, "--height", 700], ["stream", "--store", c.store, "--odd"],
                 ["stream", "--store", c.folder / "none.txt"], ["pair", "--store", c.store, "--host", "127.0.0.250", "--pin", "123", "--account", ACCOUNT],
                 ["wake", "--store", c.store, "--name", "Y"], ["list"], ["list", "--store"], ["forget", "--store", c.store, "--name", "Y"]):
        b = Bridge(*args)
        assert b.next("error", but=())["message"], args
        b.end(1)
    b = Bridge("forget", "--store", c.store, "--name", "X")
    assert b.next("forgot", but=())["name"] == "X"
    b.end()
    b = Bridge("list", "--store", c.store)
    b.next("done", but=())
    b.end()


CASES = [no_picture, ps4_1405, ps5, ps4_755, ps4_960, shared_pictures, pro_1080, the_size_that_comes, wishes, wakes, heavy_loss, positions_wrap, console_gone, passcode,
         wakes_as_flatvr_does, never_ready, seconds, quit_at_any_moment, quit_at_the_passcode, quit_while_waking, wake, rest, refusals, sound, gamepad, stopping, stopping_a_silent_console, stopping_with_loss, busy_after_a_stop, busy_late, busy_with_another,
         wrong_goodbye, wrong_control, wrong_reset, wrong_silence, wrong_check, goes_on_unconfirmed, goes_on_refused, pictures_stall, crash_in_the_log, pad_ds4_usb, pad_ds4_first_usb, pad_ds4_bluetooth, pad_ds4_short,
         pad_dualsense_usb, pad_dualsense_bluetooth, pad_edge_usb, other_version, finding, wrong_words, version, no_folder_names]


def run(number, f, keep):
    start = time.time()
    folder = tempfile.mkdtemp(prefix=f"psb_{f.__name__}_")
    c = Case(number, f.__name__, folder)
    try:
        f(c)
        why = None
    except Exception as e:                              # (whatever it is, the other cases go on)
        why = f"{type(e).__name__}: {e}\n{traceback.format_exc(limit=-3)}"
    finally:
        c.close()
    print(f"{'ok   ' if why is None else 'FAIL '} {f.__name__}, {time.time() - start:.0f} s" + "".join(f"\n        {n}" for n in c.notes), flush=True)
    if why:
        print(why, "in", folder, flush=True)
    elif not keep:
        shutil.rmtree(folder, ignore_errors=True)
    return why is None


def main():
    p = argparse.ArgumentParser()
    p.add_argument("part", nargs="?", default="")
    p.add_argument("--jobs", type=int, default=5)
    p.add_argument("--keep", action="store_true")
    p.add_argument("--exe", type=Path, help="another one, out of an archive")
    a = p.parse_args()
    global EXE
    EXE = (a.exe or EXE).resolve()
    print(EXE)
    MEDIA[720], MEDIA[1080] = Media(1280, 720, 60), Media(1920, 1080, 60)
    Media(1280, 720, 60, True)
    start = time.time()
    with ThreadPoolExecutor(a.jobs) as pool:
        good = list(pool.map(lambda x: run(x[0], x[1], a.keep), [(i, f) for i, f in enumerate(CASES) if a.part in f.__name__]))
    print(f"{sum(good)} of {len(good)} in {time.time() - start:.0f} s")
    sys.exit(0 if all(good) else 1)


if __name__ == "__main__":
    main()
