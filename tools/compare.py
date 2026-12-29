"""Whether what came is what console_double.py sent: pictures and sound packets,
byte for byte, and whether a decoder is content with the pictures as they come.

    python tools/compare.py out.bin [--fps 60]

The file: kind (1 parameter sets, 2 picture, 3 sound packet), length, bytes; or the
bridge's --dump, plain H.264 with the parameter sets before each key picture.
"""
import argparse
import struct
import subprocess
import tempfile
from pathlib import Path

from console_double import Media


def compare(sets, pictures, packets, media):
    out = []
    where = {}
    for i, p in enumerate(media.pictures):
        where.setdefault(p, []).append(i)
    n = len(media.pictures)
    strange = sum(p not in where for p in pictures)
    jumps = wrong_jumps = 0
    last = None
    for p in pictures:
        at = where.get(p)
        if at and last is not None and (last + 1) % n not in at:
            jumps += 1
            wrong_jumps += at[0] not in media.keys      # what follows a hole has to stand on its own
        last = at[0] if at else None
    out.append(f"pictures: {len(pictures)}, damaged {strange}, holes {jumps}, holes not closed by a key picture {wrong_jumps}")
    out.append(f"parameter sets: {'right' if sets == [media.sets] else f'WRONG, {len(sets)}'}")
    if packets:
        known = {}                                      # (a tone repeats itself: some packets are alike)
        for i, p in enumerate(media.sounds):
            known.setdefault(p, set()).add(i)
        made_up = sum(len(p) == 1 for p in packets)
        strange_sound = sum(len(p) > 1 and p not in known for p in packets)
        order = [known.get(p) for p in packets]
        breaks = sum(a is not None and b is not None and not any((i + 1) % len(media.sounds) in b for i in a)
                     for a, b in zip(order, order[1:]))
        out.append(f"sound packets: {len(packets)}, damaged {strange_sound}, made up for {made_up}, out of order {breaks}")
    with tempfile.NamedTemporaryFile(suffix=".h264", delete=False) as f:
        f.write(b"".join(sets) + b"".join(pictures))
    r = subprocess.run(["ffmpeg", "-v", "warning", "-f", "h264", "-i", f.name, "-f", "null", "-"], capture_output=True, text=True)
    Path(f.name).unlink()
    said = [l for l in r.stderr.splitlines() if l]
    out.append(f"decoder: {'content' if not said else said[:3]}")
    return out


def should_come(sent, media):
    """The film's picture numbers that have to come out, by the stand-in's --sent file: all but
    those lost beyond repair, and after each of them nothing until a key picture."""
    out, waiting = [], False
    for line in Path(sent).read_text().splitlines():
        at, beyond = map(int, line.split())
        waiting = beyond or (waiting and at not in media.keys)
        if not waiting:
            out.append(at)
    return out


def read(path):
    """Parameter sets, pictures, sound packets."""
    b, at, got = Path(path).read_bytes(), 0, {1: [], 2: [], 3: []}
    if Path(path).suffix == ".h264":
        units = [b"\0\0\0\1" + u for u in b.split(b"\0\0\0\1")[1:]]
        sets = {units[i] + units[i + 1] for i in range(len(units) - 1) if units[i][4] & 31 == 7}
        return list(sets), [u for u in units if u[4] & 31 in (1, 5)], []
    while at < len(b):
        kind, n = struct.unpack_from(">BI", b, at)
        got[kind].append(b[at + 5:at + 5 + n])
        at += 5 + n
    return got[1], got[2], got[3]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("file")
    p.add_argument("--fps", type=int, default=60)
    a = p.parse_args()
    print("\n".join(compare(*read(a.file), Media(1280, 720, a.fps))))


if __name__ == "__main__":
    main()
