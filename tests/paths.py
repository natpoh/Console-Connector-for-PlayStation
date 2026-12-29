"""Paths of the PC it was built on, inside a finished exe: python tests/paths.py <exe>

Every text that holds a drive with a folder, or a word that must not be there, as plain bytes and as
UTF-16. Ends with 1 where there is one."""
import re
import sys
from pathlib import Path

DRIVE = re.compile(rb"(?<![A-Za-z])[A-Za-z]:[\\/]{1,2}[A-Za-z0-9_. ()-]{2,}[\\/][\x20-\x7e]*")
WORDS = re.compile(rb"[\x20-\x7e]*(?:vcpkg|worktrees|\.pdb|Users[\\/])[\x20-\x7e]*", re.I)

# Where OpenSSL looks for its settings on any PC: its own words, the same everywhere.
OPENSSLS = ("C:\\Program Files\\Common Files\\SSL", "C:\\Program Files\\OpenSSL\\")


def paths(exe):
    data = Path(exe).read_bytes()
    wide = b"\0".join(data[i::2] for i in (0, 1))   # (each half of the bytes: UTF-16 at even and at odd places)
    found = {m.group().decode() for b in (data, wide) for r in (DRIVE, WORDS) for m in r.finditer(b)}
    return sorted(f for f in found if not f.startswith(OPENSSLS))


if __name__ == "__main__":
    found = paths(sys.argv[1])
    print(f"{len(found)} paths or words")
    for f in found:
        print("   ", f[:200])
    sys.exit(1 if found else 0)
