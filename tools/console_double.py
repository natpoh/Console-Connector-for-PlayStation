"""A stand-in for a PlayStation 4 or 5, as far as PROTOCOL.md goes: it is found,
woken and paired with, and plays a test picture and a tone. It checks all it is
told and prints it in words.

    python tools/console_double.py [--system 14050001 | --ps5] [--rest] [--pin 12345678]
        [--passcode 1234] [--loss 2] [--repair 20] [--mtu 1454] [--minutes 3]

Needs ffmpeg, pycryptodomex, cryptography and numpy. Its own keys are made up; the fixed
ones are in keys/. What it does for the older PS4 systems is after ps4-remote-play, Copyright
(c) 2018 Pierre Bourdon, Apache License 2.0; rewritten and changed. licenses/THIRD-PARTY.txt.
"""
import argparse
import base64
import hashlib
import hmac
import os
import random
import socket
import struct
import subprocess
import tempfile
import threading
import time
from pathlib import Path

from Cryptodome.Cipher import AES

import double_stream

KEYS = Path(__file__).parent.parent / "keys/fixed_keys.txt"
REGIST_ID = b"01234567"
RP_KEY = bytes(range(16))


def fixed_keys():
    out = {}
    for line in KEYS.read_text("ascii").splitlines():
        if line and line[0] != "#":
            name, value = line.split()
            out.setdefault(name, []).append(bytes.fromhex(value))
    return out


FIXED = fixed_keys()
CLIENT = b"".join(FIXED["client.name"]).hex()


def mix(f):
    return bytes(f(i) & 0xff for i in range(16))


class PortCipher:
    def __init__(self, kind, key, salt):
        self.kind, self.key, self.salt = kind, key, salt

    def start(self, n):
        return hmac.new(FIXED[f"{self.kind}.start"][0], self.salt + struct.pack(">Q", n), hashlib.sha256).digest()[:16]

    def aes(self, n):
        return AES.new(self.key, AES.MODE_CFB, self.start(n), segment_size=128)

    def encrypt(self, n, m):
        return self.aes(n).encrypt(m)

    def decrypt(self, n, m):
        return self.aes(n).decrypt(m)

    def show_launch(self, m):
        return AES.new(self.key, AES.MODE_OFB, self.start(0)).decrypt(m)

    @staticmethod
    def session(kind, N, R):
        if kind == "ps4_old":
            a, b = FIXED["ps4_old.mask_a"][0], FIXED["ps4_old.mask_b"][0]
            return PortCipher(kind, mix(lambda i: (R[i] - i + 0x34 & 0xff) ^ b[i] ^ N[i]),
                              mix(lambda i: (N[i] - i - 0x27 & 0xff) ^ a[i]))
        a, b = FIXED[f"{kind}.session_salt"][N[0] >> 3], FIXED[f"{kind}.session_key"][N[7] >> 3]
        if kind == "ps5":
            return PortCipher(kind, mix(lambda i: (R[i] + 0x18 + i & 0xff) ^ N[i] ^ b[i]),
                              mix(lambda i: (N[i] - 0x2d - i & 0xff) ^ a[i]))
        return PortCipher(kind, mix(lambda i: ((R[i] ^ b[i]) + 0x21 + i & 0xff) ^ N[i]),
                          mix(lambda i: (N[i] + 0x36 + i & 0xff) ^ a[i]))


class Media:
    """Ten seconds of a moving test picture and of a 440 Hz tone, made by ffmpeg once."""

    def __init__(self, width, height, fps, silence=False):
        self.width, self.height, self.fps = width, height, fps
        base = Path(tempfile.gettempdir()) / f"remoteplay_double_{height}p{fps}"
        video, sound = base.with_suffix(".h264"), base.with_suffix(".silence.ogg" if silence else ".ogg")
        run = ["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-t", "10", "-i"]
        if not video.exists():
            subprocess.run(run + [f"testsrc2=size={width}x{height}:rate={fps}", "-c:v", "libx264", "-preset", "veryfast",
                                  "-pix_fmt", "yuv420p", "-b:v", "10M", "-maxrate", "10M", "-bufsize", "1M", "-x264-params",
                                  "aud=1:slices=1:sliced-threads=0:bframes=0:keyint=30:scenecut=0", str(video)], check=True)
        if not sound.exists():
            subprocess.run(run + ["anullsrc=sample_rate=48000" if silence else "sine=frequency=440:sample_rate=48000", "-ac", "2", "-c:a", "libopus", "-b:a", "128k",
                                  "-vbr", "off", "-frame_duration", "10", str(sound)], check=True)
        self.path = video
        # A picture begins with the delimiter (type 9); the parameter sets go apart.
        self.pictures, sets = [], b""
        for p in video.read_bytes().split(b"\0\0\0\1\x09")[1:]:
            units = [u for u in (b"\0\0\0\1\x09" + p).replace(b"\0\0\0\1", b"\0\0\1").split(b"\0\0\1") if u]
            if not sets:
                sets = b"".join(b"\0\0\0\1" + u for u in units if u[0] & 31 in (7, 8))
            self.pictures.append(b"".join(b"\0\0\0\1" + u for u in units if u[0] & 31 in (1, 5)))
        self.sets = sets
        self.keys = [i for i, p in enumerate(self.pictures) if p[4] & 31 == 5]
        packets = self.ogg(sound.read_bytes())[2:]
        size = max(set(map(len, packets)), key=[len(p) for p in packets].count)
        self.sounds = [p for p in packets if len(p) == size]

    def next_key(self, at):
        return next((k for k in self.keys if k >= at), 0)

    @staticmethod
    def ogg(b):
        """The packets of an Ogg file (RFC 3533)."""
        out, at, part = [], 0, b""
        while at < len(b):
            assert b[at:at + 4] == b"OggS"
            n = b[at + 26]
            sizes, at = b[at + 27:at + 27 + n], at + 27 + n
            for s in sizes:
                part += b[at:at + s]
                at += s
                if s < 255:
                    out.append(part)
                    part = b""
        return out


class Console:
    def __init__(self, a):
        self.a = a
        self.rest = a.rest
        n = int(a.system)
        self.kind = "ps5" if a.ps5 else "ps4" if n >= 8000000 else "ps4_old"
        self.version = "1.0" if a.ps5 else "10.0" if n >= 8000000 else "9.0" if n >= 7000000 else "8.0"
        self.name = "PS5" if a.ps5 else "PS4"
        self.lock = threading.Lock()
        self.session_id = None
        self.cipher = None
        self.nonce = None
        self.media = Media(a.height * 16 // 9, a.height, a.fps, a.silence)
        self.ready_at = 0
        self.busy_until = time.time() + a.busy_now
        self.line = None                                # the control connection of the game that is on
        self.recorded = []

    def say(self, *a):
        with self.lock:
            print(f"{time.time() % 1000:8.3f}", *a, flush=True)

    def record(self, *a):
        """What it was told, in the clear, each thing once: what two clients say can be compared so."""
        line = " ".join(map(str, a))
        with self.lock:
            if self.a.record and line not in self.recorded:
                self.recorded.append(line)
                Path(self.a.record).write_text("\n".join(self.recorded) + "\n", "utf-8")

    # ── finding and waking ───────────────────────────────────────────────────

    def search(self):
        version = b"00030010" if self.a.ps5 else b"00020020"
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind((self.a.host, 9302 if self.a.ps5 else 987))
        while True:
            try:
                m, who = s.recvfrom(4096)
            except ConnectionResetError:    # (Windows: the last one asked has gone)
                continue
            self.record("987/9302:", m if b"credential" not in m else m.split(b"user-credential")[0])
            if not m.endswith(b"device-discovery-protocol-version:" + version + b"\n\0"):
                self.say("a question of another form:", m if b"credential" not in m else m[:18])
                if version not in m:
                    continue
            if m.startswith(b"SRCH * HTTP/1.1\n"):
                state = "620 Server Standby" if self.rest else "200 Ok"
                s.sendto((f"HTTP/1.1 {state}\nhost-id:{self.a.id.upper()}\nhost-type:{self.name}\nhost-name:{self.a.nickname}\n"
                          f"host-request-port:997\nrunning-app-name:Test Picture\nsystem-version:{self.a.claims or self.a.system}\n"
                          f"device-discovery-protocol-version:{version.decode()}\n").encode(), who)
            elif m.startswith(b"WAKEUP * HTTP/1.1\n"):
                right = b"\nuser-credential:%d\n" % int(REGIST_ID, 16) in m
                self.say("woken" if right else "wake with a wrong credential")
                if right and self.rest:
                    threading.Timer(3, self.up).start()

    def up(self):
        self.rest = False
        self.ready_at = time.time() + self.a.slow
        self.say("on")

    def pairing_search(self):
        mark = b"3" if self.a.ps5 else b"2"
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind((self.a.host, 9295))
        while True:
            try:
                m, who = s.recvfrom(4096)
            except ConnectionResetError:
                continue
            self.say("asked for on 9295:", m)
            self.record("9295:", m)
            if m == b"SRC" + mark + b"\0":
                s.sendto(b"RES" + mark, who)

    # ── port 9295 ────────────────────────────────────────────────────────────

    def serve(self):
        s = socket.create_server((self.a.host, 9295))
        self.say(f"a {self.name} of system {self.a.system}, version {self.version}, at {self.a.host},",
                 "at rest" if self.rest else "on")
        while True:
            c, _ = s.accept()
            threading.Thread(target=self.client, args=(c,), daemon=True).start()

    def client(self, c):
        try:
            c.settimeout(10)
            c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.request(c)
        except (OSError, ValueError, AssertionError, KeyError) as e:
            self.say("request:", repr(e))
        finally:
            c.close()

    def answer(self, c, status, *fields, body=b""):
        head = f"HTTP/1.1 {status}\r\n" + "".join(f"{k}: {v}\r\n" for k, v in fields) + "\r\n"
        c.sendall(head.encode() + body)

    def refuse(self, c, reason, *more):
        self.say(f"refused, {reason}")
        self.answer(c, "403 Forbidden", ("RP-Application-Reason", reason), *more, ("Content-Length", 0))

    def request(self, c):
        f = c.makefile("rb")
        lines = []
        while (l := f.readline().rstrip(b"\r\n")):
            lines.append(l.decode())
        if self.rest or time.time() < self.ready_at:
            return
        path = lines[0].split(" ")[1]
        h = {k.lower(): v.strip() for k, v in (l.split(":", 1) for l in lines[1:] if ":" in l)}
        self.say(lines[0], "| names:", ", ".join(h))
        random_ones = ("rp-auth", "rp-did", "rp-ostype", "rp-startbitrate", "rp-streamingtype", "content-length", "host")
        self.record(lines[0], [l for l in lines[1:] if l.split(":")[0].lower() not in random_ones], "names:", list(h))
        assert h["user-agent"] == "remoteplay Windows", "user agent"
        new = f"/sie/{self.kind}/rp/sess/"
        old = self.kind == "ps4_old"
        if path == ("/sce/rp/regist" if old else new + "rgst"):
            assert lines[1] == " HTTP/1.1", "the second line"
            self.pair(c, h, f.read(int(h["content-length"])))
        elif path in ("/sce/rp/session", "/sie/ps4/rp/sess/init", "/sie/ps5/rp/sess/init"):
            if h["rp-version"] != self.version or self.a.other_version:
                self.a.other_version, version = None, self.a.other_version or self.version
                self.refuse(c, "80108b11", ("RP-Version", version))
            elif h["rp-registkey"] != REGIST_ID.hex():
                self.refuse(c, "80108bff")
            elif self.line or time.time() < self.busy_until and not self.a.busy_late:
                self.refuse(c, "80108b10")
            else:
                self.nonce = random.randbytes(16)
                self.cipher = PortCipher.session(self.kind, self.nonce, RP_KEY)
                self.answer(c, "200 OK", ("RP-Nonce", base64.b64encode(self.nonce).decode()), ("Content-Length", 0))
        elif path == ("/sce/rp/session/ctrl" if old else new + "ctrl"):
            if time.time() < self.busy_until:
                return self.refuse(c, "80108b10")
            self.line = c
            try:
                self.control(c, f, h)
            finally:
                self.line, self.busy_until = None, time.time() + self.a.busy
        else:
            self.say("not a path of ours")
            self.answer(c, "404 Not Found", ("Content-Length", 0))

    def pair(self, c, h, body):
        assert h["rp-version"] == self.version, "version"
        pin = struct.pack(">I", self.a.pin)
        if self.kind == "ps4_old":
            key = bytes(a ^ b for a, b in zip(FIXED["ps4_old.pairing_key"][0], pin + bytes(12)))
            mask, m = FIXED["ps4_old.mask_b"][0], body[0x11c:0x12c]
            salt = mix(lambda i: (m[i] ^ mask[i]) + i + 0x29)
        else:
            key = bytes(a ^ b for a, b in zip(FIXED[f"{self.kind}.pairing_key"][body[0x18d] & 31], bytes(12) + pin))
            mask, m = FIXED[f"{self.kind}.pairing_mask"][body[0] >> 3], body[0x191:0x199] + body[0xc7:0xcf]
            salt = mix(lambda i: (m[i] - i - (0xd3 if self.a.ps5 else 0x29)) ^ mask[i])
        cipher = PortCipher(self.kind, key, salt)
        text = cipher.decrypt(0, body[480:])
        if not text.startswith(b"Client-Type: "):
            return self.refuse(c, "80108b09")
        said = dict(l.split(": ", 1) for l in text.decode().split("\r\n") if l)
        assert text.endswith(b"\r\n") and said["Client-Type"] == ("Windows" if self.kind == "ps4_old" else CLIENT), "client"
        account = base64.b64decode(said["Np-AccountId"])
        assert len(account) == 8, "account"
        if self.a.account and account.hex() != self.a.account:
            return self.refuse(c, "80108b02")
        self.say("the number is right; paired")
        self.record("pairing:", len(body), text)
        out = (f"AP-Ssid: x\r\nPS{self.name[2]}-RegistKey: {REGIST_ID.ljust(16, bytes(1)).hex()}\r\nRP-KeyType: 2\r\n"
               f"RP-Key: {RP_KEY.hex()}\r\nPS{self.name[2]}-Mac: {self.a.id}\r\nPS{self.name[2]}-Nickname: {self.a.nickname}\r\n").encode()
        out = cipher.encrypt(0, out)
        self.answer(c, "200 OK", ("Connection", "close"), ("Content-Length", len(out)), body=out)

    # ── the control connection ───────────────────────────────────────────────

    def control(self, c, f, h):
        cipher, ps5, old = self.cipher, self.a.ps5, self.kind == "ps4_old"
        theirs = ours = 0

        def shown(name):
            nonlocal theirs
            theirs += 1
            plain = cipher.decrypt(theirs - 1, base64.b64decode(h[name]))
            self.record(name, len(plain), "(its own)" if name == "rp-did" else plain.hex())
            return plain
        assert shown("rp-auth") == REGIST_ID.ljust(16, b"\0"), "RP-Auth"
        did = shown("rp-did")
        assert len(did) == 32 and did[:10] == bytes.fromhex("00180000000700400080") and did[26:] == bytes(6), "RP-Did"
        assert shown("rp-ostype") == b"Win10.0.0\0", "RP-OSType"
        if not old:
            assert shown("rp-startbitrate") == bytes(4), "RP-StartBitrate"
        if ps5:
            assert shown("rp-streamingtype") == bytes([1, 0, 0, 0]) and h["rp-padprocno"] == "3", "PS5's own"
        assert (h["rp-version"], h["rp-controllertype"], h["rp-clienttype"], h["rp-conpath"], h["connection"]) == \
            (self.version, "3", "11", "1", "keep-alive"), "plain fields"

        def send(kind, body=b""):
            nonlocal ours
            if body:
                body = cipher.encrypt(ours, body)
                ours += 1
            c.sendall(struct.pack(">IHH", len(body), kind, 0) + body)

        server = base64.b64encode(cipher.encrypt(0, bytes([2 if ps5 else int(self.a.pro)]) + bytes(15))).decode()
        ours = 1
        self.answer(c, "200 OK", ("RP-Server-Type", server), ("RP-Prohibit", 0))
        self.say("control connection open")
        self.session_id = "".join(random.choices("abcdefXYZ0123456789", k=40))
        accepted = lambda: send(0x33, b"\x4a" + self.session_id.encode())
        send(0x99, b"of a kind nobody knows")
        send(0x04) if self.a.passcode else accepted()
        c.settimeout(1)
        asked, answered, told = time.time(), time.time(), []
        buffer = b""
        while True:
            if time.time() - asked > 5:
                send(0xfe)
                asked = time.time()
            if time.time() - answered > 30:
                return self.say("no word that they are alive: the session is over")
            if self.a.block and time.time() - answered > 2:
                self.a.block = False
                send(0x01, b"\1"), send(0x16, b"\0\0\0\0")
            try:
                more = c.recv(4096)
            except socket.timeout:
                continue
            if not more:
                return self.say("control connection closed; they said", [hex(k) for k in told])
            buffer += more
            while len(buffer) >= 8 and len(buffer) >= 8 + struct.unpack(">I", buffer[:4])[0]:
                n, kind, zero = struct.unpack(">IHH", buffer[:8])
                body, buffer = buffer[8:8 + n], buffer[8 + n:]
                assert zero == 0, "message"
                if n:
                    body = cipher.decrypt(theirs, body)
                    theirs += 1
                if kind == 0x1fe:
                    answered = time.time()
                    continue
                told.append(kind)
                self.record("control:", hex(kind), len(body) if kind == 0x8004 else body.hex())
                if kind == 0x8004:
                    right = body == self.a.passcode.encode()
                    self.say("a passcode,", "right" if right else "wrong")
                    send(0x05, b"\0" if right else b"\1")
                    if right:
                        accepted()
                elif kind == 0x50:
                    self.say("to rest")
                    self.rest = True
                elif kind == 0x36:
                    assert body == bytes([0, 1, 1, 0x59]), "microphone"
                elif kind == 0x910:
                    assert body == bytes(4), "0x910"
                else:
                    raise ValueError(f"message {kind:#x}")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--id", default="1234567890ab")
    p.add_argument("--nickname", default="DOUBLE")
    p.add_argument("--system", default="14050001")
    p.add_argument("--claims", help="the system it tells the search, where that is another")
    p.add_argument("--ps5", action="store_true")
    p.add_argument("--pro", action="store_true", help="a PS4 Pro")
    p.add_argument("--height", type=int, default=720, help="of the pictures it sends, whatever it is asked for")
    p.add_argument("--rest", action="store_true")
    p.add_argument("--pin", type=int, default=12345678)
    p.add_argument("--account", help="the only one it takes, hex of the 8 bytes")
    p.add_argument("--passcode")
    p.add_argument("--fps", type=int, default=60)
    p.add_argument("--loss", type=float, default=0, help="per cent of the datagrams, each way")
    p.add_argument("--repair", type=int, default=20, help="per cent of repair units")
    p.add_argument("--shuffle", action="store_true", help="some datagrams change places")
    p.add_argument("--mtu", type=int, default=1454, help="the largest IP packet that passes the link test")
    p.add_argument("--early", action="store_true", help="the description before the open answer")
    p.add_argument("--positions", type=int, default=0, help="where our key stream starts, to be near a wrap")
    p.add_argument("--numbers", type=int, default=1, help="the first frame and packet number, the same")
    p.add_argument("--other-version", help="refuse the first session, naming this version")
    p.add_argument("--block", action="store_true", help="say that the picture may not be shown")
    p.add_argument("--silence", action="store_true", help="no tone: nothing is heard where it is played")
    p.add_argument("--slow", type=float, default=0, help="seconds after waking before it takes a connection")
    p.add_argument("--no-pictures", action="store_true")
    p.add_argument("--busy", type=float, default=0, help="seconds after a game in which it says that it is still in use")
    p.add_argument("--busy-now", type=float, default=0, help="the same from the start")
    p.add_argument("--busy-late", action="store_true", help="it says so only when the control connection is asked for")
    p.add_argument("--fault", choices=("goodbye", "control", "reset", "silence", "pictures", "check", "deaf", "port"),
                   help="how the first game goes wrong: it says goodbye; closes or breaks the control connection; "
                        "sends nothing more; sends no pictures for 3 s; signs everything wrongly; confirms nothing for 8 s; "
                        "closes its port for a moment")
    p.add_argument("--fault-at", type=float, default=2, help="seconds into the game")
    p.add_argument("--record", help="a file for all that it was told, in the clear, each thing once")
    p.add_argument("--sent", help="a file for the pictures of the last game: number in the film, and 1 where it was lost beyond repair")
    p.add_argument("--minutes", type=float, default=0, help="end by itself after so long")
    a = p.parse_args()
    console = Console(a)
    if a.minutes:
        threading.Timer(a.minutes * 60, lambda: os._exit(0)).start()
    for f in (console.search, console.pairing_search, double_stream.LinkTest(console).run, double_stream.Stream(console).run):
        threading.Thread(target=f, daemon=True).start()
    console.serve()


if __name__ == "__main__":
    main()
