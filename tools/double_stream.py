"""The stand-in console's UDP side: the link test and the stream. PROTOCOL.md, 7 to 12.

Used by console_double.py. Written apart from the bridge, and with other libraries (pycryptodomex, cryptography, numpy), so that a mistake
of the one side is not hidden by the same mistake of the other.
"""
import hashlib
import hmac
import json
import math
import base64
import random
import socket
import struct
import threading
import time

import numpy as np
from Cryptodome.Cipher import AES
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec

U16, U32 = 0xffff, 0xffffffff


# ── messages ─────────────────────────────────────────────────────────────────

def varint(n):
    out = b""
    while n > 0x7f:
        out += bytes([n & 0x7f | 0x80])
        n >>= 7
    return out + bytes([n])


def field(n, v):
    if isinstance(v, float):
        return varint(n * 8 + 1) + struct.pack("<d", v)
    if isinstance(v, int):
        return varint(n * 8) + varint(v)
    if isinstance(v, str):
        v = v.encode()
    return varint(n * 8 + 2) + varint(len(v)) + v


def message(kind, n=None, *fields):
    return field(1, kind) + (field(n, b"".join(field(i, v) for i, v in fields)) if n else b"")


def fields(b):
    """{number: [values]}"""
    out, at = {}, 0

    def number():
        nonlocal at
        v = shift = 0
        while True:
            c = b[at]
            at += 1
            v |= (c & 0x7f) << shift
            shift += 7
            if not c & 0x80:
                return v
    while at < len(b):
        tag = number()
        if tag & 7 == 0:
            v = number()
        elif tag & 7 == 2:
            n = number()
            v = b[at:at + n]
            assert len(v) == n, "a message that breaks off"
            at += n
        else:
            raise ValueError(f"wire type {tag & 7}")
        out.setdefault(tag >> 3, []).append(v)
    return out


# ── keys ─────────────────────────────────────────────────────────────────────

def fold(b):
    h = hashlib.sha256(b).digest()
    return bytes(x ^ y for x, y in zip(h[:16], h[16:]))


class Way:
    """One direction: its key stream and its check values."""

    def __init__(self, shared, own, direction):
        k = hmac.new(shared, bytes([1, direction, 0]) + own + bytes([1, 0]), hashlib.sha256).digest()
        self.key, self.start = k[:16], int.from_bytes(k[16:], "little")
        self.first = fold(k)
        self.aes = AES.new(self.key, AES.MODE_ECB)

    def plus(self, n):
        return ((self.start + n) % (1 << 128)).to_bytes(16, "little")

    def turn(self, position, content):
        at = position + 16
        blocks = range(at // 16, (at + len(content) + 15) // 16)
        s = self.aes.encrypt(b"".join(self.plus(b) for b in blocks))[at % 16:][:len(content)]
        return (int.from_bytes(content, "big") ^ int.from_bytes(s, "big")).to_bytes(len(content), "big") if content else b""

    def check(self, position, datagram):
        n = max(position - 1, 0) // 45000
        key = self.first if n == 0 else fold(self.first + self.plus(n * 44910))
        g = AES.new(key, AES.MODE_GCM, nonce=self.plus(position // 16), mac_len=16)
        g.update(datagram)
        return g.digest()[:4]


# Where the check value and the position stand, by the first byte's kind.
PLACES = {0: (5, 9), 1: (8, 4), 2: (10, 14), 3: (10, 14), 5: (7, 11), 6: (8, 4)}


# ── loss repair ──────────────────────────────────────────────────────────────

def _field():
    exp, log, v = [0] * 510, [0] * 256, 1
    for i in range(255):
        exp[i] = exp[i + 255] = v
        log[v] = i
        v = (v << 1) ^ (0x11d if v & 0x80 else 0)
    product = np.zeros((256, 256), np.uint8)
    for a in range(1, 256):
        for b in range(1, 256):
            product[a, b] = exp[log[a] + log[b]]
    return product, [0] + [exp[255 - log[a]] for a in range(1, 256)]


PRODUCT, INVERSE = _field()


def repair_units(own, m):
    size = max(map(len, own))
    rows = [np.frombuffer(u.ljust(size, b"\0"), np.uint8) for u in own]
    out = []
    for i in range(m):
        s = np.zeros(size, np.uint8)
        for j, r in enumerate(rows):
            s ^= PRODUCT[INVERSE[i ^ (m + j)]][r]
        out.append(s.tobytes())
    return out


# ── the conversation ─────────────────────────────────────────────────────────

class Talk:
    """The console's end of one UDP port, one client at a time."""

    def __init__(self, port, console, name):
        self.console, self.name, self.port = console, name, port
        self.listen()
        self.lock = threading.RLock()
        self.reset(None)

    def listen(self):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
        self.s.bind((self.console.a.host, self.port))
        self.s.settimeout(0.02)

    def say(self, *a):
        self.console.say(f"[{self.name}]", *a)

    def reset(self, peer):
        self.peer = peer
        self.own = random.randrange(1, 1 << 32)
        self.other = 0
        self.number = self.own
        self.expected = None
        self.ahead = {}
        self.building = None
        self.into = self.out = None
        self.position = 0
        self.last = 0
        self.used = []
        self.waiting = {}
        self.cookie = random.randbytes(32)
        self.up = False
        self.mute = self.spoil = False
        self.deaf_until = self.away_until = 0
        self.bad = {"check": 0, "position used twice": 0, "connection": 0, "other": 0}
        self.seen = {}

    def lose(self):
        return random.random() * 100 < self.console.a.loss

    def put(self, m):
        """Whether it was sent, not lost."""
        if self.mute or self.lose():
            return False
        try:
            self.s.sendto(m, self.peer)
        except OSError:
            pass
        return True

    def seal(self, m, content_at=None):
        """Gives a datagram its position, hides its content and signs it."""
        m = bytearray(m)
        if self.out is None:
            return bytes(m)
        check, place = PLACES[m[0] & 15]
        p = self.position
        size = len(m) - content_at + 16 if content_at else len(m)
        self.position += (size + 15) // 16 * 16
        if content_at:
            m[content_at:] = self.out.turn(p, bytes(m[content_at:]))
            m[place:place + 4] = struct.pack(">I", p & U32)
        value = self.out.check(p, bytes(m))
        if self.spoil:
            value = bytes(b ^ 0x55 for b in value)
        m[place:place + 4] = struct.pack(">I", p & U32)
        m[check:check + 4] = value
        return bytes(m)

    def control(self, kind, flags, content):
        return struct.pack(">BIIIBBH", 0, self.other, 0, 0, kind, flags, len(content) + 4) + content

    def send(self, channel, content, kind=0, most=1400):
        with self.lock:
            first = True
            while first or content:
                n = most - 17 - (9 if first else 8)
                piece, content = content[:n], content[n:]
                m = self.control(0, 0 if content else 1, struct.pack(">IHH", self.number, channel, 0)
                                 + (bytes([kind]) if first else b"") + piece)
                m = self.seal(m)
                self.waiting[self.number] = [m, time.time(), time.time()]
                self.put(m)
                self.number = self.number + 1 & U32
                first = False

    def tick(self):
        with self.lock:
            now = time.time()
            for w in list(self.waiting.values()):
                if now - w[1] > 0.2:
                    w[1] = now
                    self.put(w[0])

    def run(self):
        while True:
            if self.away_until:
                self.s.close()
                time.sleep(max(self.away_until - time.time(), 0))
                self.listen()
                self.away_until = 0
            try:
                m, who = self.s.recvfrom(65536)
            except socket.timeout:
                self.tick()
                self.idle()
                continue
            except ConnectionResetError:
                continue
            self.tick()
            try:
                with self.lock:
                    self.take(m, who)
            except (ValueError, IndexError, AssertionError, struct.error, KeyError) as e:
                self.bad["other"] += 1
                self.say("cannot read:", repr(e), "kind", m[0] & 15 if m else None)

    def idle(self):
        pass

    def right(self, m, kind):
        """The position of a datagram whose check value is right, else None."""
        check, place = PLACES[kind]
        low = struct.unpack_from(">I", m, place)[0]
        p = self.last + ((low - self.last + (1 << 31)) % (1 << 32) - (1 << 31))
        z = bytearray(m)
        z[check:check + 4] = bytes(4)
        if kind in (0, 5):
            z[place:place + 4] = bytes(4)
        if self.into.check(p, bytes(z)) != m[check:check + 4]:
            return None
        size = len(m) if kind in (0, 5) else len(m) - 12 + 16
        if any(a < p + size and p < b for a, b in self.used[-200:]) and (p, p + size) not in self.used:
            self.bad["position used twice"] += 1
        self.used.append((p, p + size))
        self.last = max(self.last, p)
        return p

    def take(self, m, who):
        kind = m[0] & 15
        if kind == 0 and m[13] == 1 and self.lose():
            return
        if kind == 0 and m[13] == 1:                        # start
            if who != self.peer or self.up:
                self.reset(who)
            other, window, a, b, first = struct.unpack(">IIHHI", m[17:33])
            assert len(m) == 33 and m[1:13] == bytes(12) and first == other and a == b == 100 and window == 0x19000, "start"
            self.other, self.expected = other, first
            self.put(self.control(2, 0, struct.pack(">IIHHI", self.own, 0x19000, 100, 100, self.own) + self.cookie))
            return
        if who != self.peer:
            return
        if self.into is None and self.lose():
            return
        if kind != 0:
            p = 0
            if self.into is not None:
                p = self.right(m, kind)
                if p is None:
                    self.bad["check"] += 1
                    return
            if self.console.a.loss and self.lose():
                return
            self.seen[kind] = self.seen.get(kind, 0) + 1
            self.datagram(kind, m, p)
            return
        if struct.unpack_from(">I", m, 1)[0] != self.own or struct.unpack_from(">H", m, 15)[0] != len(m) - 13:
            self.bad["connection"] += 1
            return
        if self.into is not None and any(m[5:13]):
            if self.right(m, 0) is None:
                self.bad["check"] += 1
                return
        if self.into is not None and self.lose():
            return
        content = m[17:]
        if m[13] == 10:
            assert content == self.cookie, "cookie"
            self.up = True
            self.put(self.control(11, 0, b""))
        elif m[13] == 3:
            assert len(content) == 12 and content[4:] == struct.pack(">II", 0x19000, 0), "data received"
            upto = struct.unpack(">I", content[:4])[0]
            for n in list(self.waiting):
                if (upto - n) & U32 < 1 << 31:
                    del self.waiting[n]
        elif m[13] == 0:
            n, channel, zero = struct.unpack(">IHH", content[:8])
            assert zero == 0, "data"
            if (n - self.expected) & U32 < 1000:
                self.ahead[n] = (m[14], channel, content[8:])
            done = []
            while self.expected in self.ahead:
                flags, channel, piece = self.ahead.pop(self.expected)
                self.expected = self.expected + 1 & U32
                self.building = piece if self.building is None else self.building + piece
                if flags & 1:
                    done.append((channel, self.building))
                    self.building = None
            if time.time() > self.deaf_until:
                self.put(self.seal(self.control(3, 0, struct.pack(">III", self.expected - 1 & U32, 0x19000, 0))))
            for channel, b in done:
                assert b[0] == 0, "content kind"
                f = fields(b[1:])
                self.message(channel, f[1][0], f)
        else:
            raise ValueError(f"chunk {m[13]}")


class LinkTest(Talk):
    """UDP 9297. Lets through what is no larger than --mtu (a whole IP packet)."""

    def __init__(self, console):
        super().__init__(9297, console, "link test")
        self.on = False

    def message(self, channel, kind, f):
        if kind != 12:
            self.console.record("link test, message", kind, "on", channel, f)
        if kind == 31:
            assert channel == 1 and fields(f[31][0])[1] == [9], "versions"
            self.send(1, message(32, 32, (1, 9)))
        elif kind == 0:
            o = fields(f[2][0])
            assert channel == 1 and o == {1: [9], 2: [b""], 3: [b""], 4: [b""]}, "open"
            self.send(1, message(1, 3, (1, 9), (2, 0), (3, 1), (4, 1), (5, "")))
        elif kind == 12:
            assert channel == 8, "channel"
            t = fields(f[14][0])
            command = t[1][0]
            inner = [fields(v[0]) for k, v in t.items() if k != 1]
            self.console.record("link test", command, list(t), [{k: v for k, v in i.items() if k != 1 or command == 0} for i in inner])
            if command == 0:
                self.on = bool(fields(t[2][0])[1][0])
            elif command == 1:
                q = fields(t[3][0])
                size, number = q[2][0], q[1][0]
                if size <= self.console.a.mtu:
                    head = struct.pack(">BHHIB", 2, 0, number & U16, 0, 0)
                    self.put(head.ljust(size - 28, b"\0"))
            elif command == 4:
                q = fields(t[5][0])
                self.on = bool(q[3][0])
                self.send(8, message(12, 14, (1, 4), (5, b"".join(field(i, q[i][0]) for i in (1, 2, 3, 4)))))
                if not self.on:
                    self.say("their sizes:", q[2][0], "from them,", q[4][0], "to them")
            else:
                raise ValueError(f"link test {command}")
        elif kind == 8:
            self.say("done", {k: v for k, v in self.bad.items() if v})
        else:
            raise ValueError(f"message {kind}")

    def datagram(self, kind, m, p):
        assert kind == 3 and self.on, "a probe when none is wanted"
        assert m[9] == 0xff and struct.unpack_from(">I", m, 5)[0] >> 10 & 0x7ff == 0x7ff, "probe"
        if len(m) + 28 <= self.console.a.mtu:
            self.put(m)


CONTROLS = {0x80: "up", 0x81: "down", 0x82: "left", 0x83: "right", 0x84: "L1", 0x85: "R1", 0x86: "L2", 0x87: "R2",
            0x88: "cross", 0x89: "circle", 0x8a: "square", 0x8b: "triangle"}
CLICKS = {0xac: "options", 0xad: "share", 0xae: "PS", 0xaf: "L3", 0xb0: "R3", 0xb1: "touchpad"}


def events(content, count):
    """In words, the newest first, as they stand in the datagram."""
    out, at = [], 0
    while at < len(content):
        if content[at] in (0xd0, 0xc0):
            x, y = content[at + 2] << 4 | content[at + 3] >> 4, (content[at + 3] & 15) << 8 | content[at + 4]
            out.append(f"finger {content[at + 1]} " + (f"at {x} {y}" if content[at] == 0xd0 else "lifted"))
            at += 5
            continue
        assert content[at] == 0x80, f"event {content[at]:02x}"
        c = content[at + 1]
        if c in CONTROLS:
            out.append(f"{CONTROLS[c]} {content[at + 2]}")
            at += 3
        else:
            out.append(f"{CLICKS[c if c in CLICKS else c + 0x20]} {255 if c in CLICKS else 0}")
            at += 2
    assert len(out) == count, f"{len(out)} events where {count} are said"
    return out


def in_words(m):
    """How the pad is turned (degrees a second), pulled (g) and held (x y z w), roughly; nothing where it lies still."""
    v = struct.unpack("<6HI", m)
    turning = [round(math.degrees(n / 65535 * 60 - 30) / 5) * 5 for n in v[:3]]
    pull = [round(n / 65535 * 10 - 5, 1) + 0.0 for n in v[3:6]]
    out, q = v[6] >> 1 & 3, []
    for i in range(3):
        q.append((v[6] >> 3 + 9 * i & 511) / 511 * 2 * 0.7071 - 0.7071)
    q.insert(out, math.sqrt(max(0, 1 - sum(n * n for n in q))) * (-1 if v[6] & 1 else 1))
    said = f"turning {turning} pull {pull} held {[round(n, 1) + 0.0 for n in q]}"
    return "" if said == "turning [0, 0, 0] pull [0.0, 1.0, 0.0] held [0.0, 0.0, 0.0, 1.0]" else said


class Stream(Talk):
    """UDP 9296."""

    def __init__(self, console):
        super().__init__(9296, console, "stream")
        self.version = 12 if console.a.ps5 else 9
        threading.Thread(target=self.play, daemon=True).start()

    def reset(self, peer):
        super().reset(peer)
        self.playing = False
        self.want_key = False
        self.newest = -1
        self.sticks = None
        self.motion = ""
        self.reports = [0, 0]
        self.asked = {"key picture": 0, "broken pictures": 0, "alive": 0}
        self.heard = time.time()

    def message(self, channel, kind, f):
        self.heard = time.time()
        if kind != 0:
            self.console.record("message", kind, "on", channel, {k: v for k, v in f.items() if kind != 5 or k == 1})
        if kind == 0:
            assert channel == 1, "channel"
            o = fields(f[2][0])
            assert o[1] == [self.version] and o[4] == [bytes(4)], "open"
            assert o[2][0].decode() == self.console.session_id, "session id"
            text = self.console.cipher.show_launch(base64.b64decode(o[3][0]))
            assert text[-1] == 0, "launch text"
            launch = json.loads(text[:-1])
            shown = {**launch, "handshakeKey": len(launch["handshakeKey"]), "network": {**launch["network"], "rtt": "?"}}
            self.console.record("open:", {k: v if k in (1, 4) else len(v[0]) for k, v in o.items() if k != 3}, json.dumps(shown))
            own = base64.b64decode(launch["handshakeKey"])
            r = launch["streamResolutions"][0]
            self.say(f"open: {r['resolution']['width']}x{r['resolution']['height']} at {r['maxFps']},",
                     launch["network"], launch.get("videoCodec", ""))
            theirs = o[5][0]
            assert hmac.new(own, theirs, hashlib.sha256).digest() == o[6][0], "signature"
            pair = ec.generate_private_key(ec.SECP256K1())
            shared = pair.exchange(ec.ECDH(), ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256K1(), theirs))
            ours = pair.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
            media = self.console.media
            description = message(13, 15, (1, field(1, media.width) + field(2, media.height) + field(3, media.sets)),
                                  (2, struct.pack(">BBIII", 2, 16, 48000, 480, 1)))
            if self.console.a.early:
                self.send(9, description)
            self.send(1, message(1, 3, (1, self.version), (2, 0), (3, 1), (4, 1), (5, ""), (8, ours),
                                 (9, hmac.new(own, ours, hashlib.sha256).digest())))
            self.into, self.out = Way(shared, own, 2), Way(shared, own, 3)
            if self.console.a.positions:
                self.position = self.console.a.positions
            if not self.console.a.early:
                self.send(9, description)
        elif kind == 14:
            assert channel == 9, "channel"
            self.playing = True
        elif kind == 21:
            q = fields(f[22][0])
            assert channel == 1 and q == {2: [1], 3: [2]}, "pad"
        elif kind == 13:
            q = fields(f[15][0])
            assert channel == 1 and q == {2: [struct.pack(">BBIII", 1, 16, 48000, 480, 1)]}, "microphone"
        elif kind == 3:
            self.asked["alive"] += 1
        elif kind == 5:
            assert channel == 2, "channel"
            q = fields(f[6][0])
            self.asked["broken pictures"] += 1
            self.say("pictures broken:", q[1][0], "to", q[2][0])
        elif kind == 25:
            assert channel == 2, "channel"
            self.asked["key picture"] += 1
            self.want_key = True
        elif kind == 8:
            self.say("goodbye:", fields(f[10][0])[1][0].decode())
            self.send(1, message(8, 10, (1, "until next time")))
            self.finish()
        else:
            raise ValueError(f"message {kind}")

    def finish(self):
        if self.playing:
            self.say("sums:", {"datagrams": self.seen, "asked": self.asked, "they report (came, lost)": self.reports,
                               "wrong": {k: v for k, v in self.bad.items() if v} or "nothing"})
        self.playing = False

    def idle(self):
        if self.playing and time.time() - self.heard > 10:
            self.say("nothing heard for 10 s")
            self.finish()

    def datagram(self, kind, m, p):
        self.heard = time.time()
        if kind == 5:
            came, lost = struct.unpack(">HH", m[3:7])
            assert len(m) == 15 and m[1:3] == b"\0\0", "report"
            self.reports[0] += came
            self.reports[1] += lost
            return
        assert kind in (1, 6), f"kind {kind}"
        number, count = struct.unpack(">HB", m[1:4])
        content = self.into.turn(p, m[12:])
        self.console.record("pad:", "state" if kind == 6 else "events", content.hex() if kind == 6 else f"{number} {count} {content.hex()}")
        if kind == 6:
            assert len(content) == (28 if self.console.a.ps5 else 25) and content[0] == 0xa0 and count == 0, "pad state"
            motion = in_words(content[1:17])
            if motion != self.motion:
                self.motion = motion
                self.say("motion", motion)
            sticks = struct.unpack(">4h", content[17:25])
            if sticks != self.sticks:
                self.sticks = sticks
                self.say("sticks", sticks)
            return
        said = events(content, count + 1)
        new = said[:max(0, min(len(said), number - self.newest))]
        if number - self.newest > len(said):
            self.say("EVENTS LOST FOR GOOD:", number - self.newest - len(said))
        for e in reversed(new):
            self.say("pad:", e)
            if e.startswith("cross"):      # the answer that can be timed at the other end
                self.send(3, bytes([0, 200 if e.endswith("255") else 0, 90 if e.endswith("255") else 0]), kind=7)
        self.newest = max(self.newest, number)

    # ── pictures and sound ───────────────────────────────────────────────────

    def picture(self, data):
        a = self.console.a
        size = 1400 - 21 - 2
        parts = [data[i:i + size] for i in range(0, len(data), size)]
        most = max(map(len, parts))
        own = [struct.pack(">H", most - len(p)) + p for p in parts]
        m = -(-len(own) * a.repair // 100)
        units = own + (repair_units(own, m) if m else [])
        out = []
        for i, u in enumerate(units):
            head = struct.pack(">BHHIBIIHB", 2, self.packet, self.frame, i << 21 | len(units) - 1 << 10 | m, 6, 0, 0, 0, 0)
            assert len(head) == 21
            out.append(self.seal(head + u, 21))
            self.packet = self.packet + 1 & U16
        if a.shuffle:
            for i in range(0, len(out) - 1, 7):
                out[i], out[i + 1] = out[i + 1], out[i]
        lost = sum(not self.put(d) for d in out)
        if lost > m:                       # (only such a picture may be missing at the other end)
            self.say("beyond repair: picture", self.frame, "| lost", lost, "of", len(out), "with", m, "for repair")
        self.frame = self.frame + 1 & U16
        return lost > m

    def sound(self, packets, n):
        """One new packet and copies of the two before it."""
        units = [packets[n % len(packets)]] + [packets[(n + k) % len(packets)] for k in (-2, -1)]
        size = len(units[0])
        head = struct.pack(">BHHIBII", 3, self.sound_packet, (n + self.console.a.numbers) & U16, 2 << 16 | size << 8 | 2 << 4 | 1, 5, 0, 0)
        head += b"\0" * (2 if self.console.a.ps5 else 1)
        self.put(self.seal(head + b"".join(units), len(head)))
        self.sound_packet = self.sound_packet + 1 & U16

    def go_wrong(self):
        kind, self.console.a.fault = self.console.a.fault, None
        self.say("fault:", kind)
        line = self.console.line
        if kind == "goodbye":
            self.send(1, message(8, 10, (1, "a reason of its own")))
        elif kind == "control":
            line.shutdown(socket.SHUT_WR)
        elif kind == "reset":
            line.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("HH", 1, 0))
            socket.close(line.detach())                     # (close() alone waits for those who read from it)
        elif kind == "silence":
            self.mute = True
        elif kind == "check":
            self.spoil = True
        elif kind == "deaf":
            self.deaf_until = time.time() + 8
        elif kind == "port":
            self.away_until = time.time() + 0.4

    def play(self):
        while True:
            if not self.playing:
                time.sleep(0.005)
                continue
            media = self.console.media
            self.frame = self.packet = self.sound_packet = self.console.a.numbers
            start = time.perf_counter()
            at = shown = heard = blank = 0
            step = 1 / media.fps
            self.say("playing")
            sent = open(self.console.a.sent, "w", buffering=1) if self.console.a.sent else None
            while self.playing:
                now = time.perf_counter() - start
                if self.console.a.fault and now >= self.console.a.fault_at:
                    blank = now + 3 if self.console.a.fault == "pictures" else 0
                    self.go_wrong()
                with self.lock:
                    if self.console.a.no_pictures or now < blank:
                        shown = int(now / step) + 1
                    if now >= shown * step:
                        if self.want_key:
                            self.want_key = False
                            at = media.next_key(at)
                        beyond = self.picture(media.pictures[at])
                        if sent:
                            sent.write(f"{at} {int(beyond)}\n")
                        at = (at + 1) % len(media.pictures)
                        shown += 1
                    if now >= heard * 0.01:
                        self.sound(media.sounds, heard)
                        heard += 1
                wait = start + min(shown * step, heard * 0.01) - time.perf_counter()
                if wait > 0:
                    time.sleep(wait)
