"""Makes release/<name>-<version>-win64.zip out of dist/, and prints the sums.

    build.bat
    python tools/pack.py

The name and the version are what the exe itself says. The files lie in the archive without a
folder around them; the same dist/ gives the same archive, byte for byte.
"""
import hashlib
import json
import re
import subprocess
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
FILES = ("LICENSE.txt", "README.md", "licenses/OpenSSL.txt", "licenses/Opus.txt", "licenses/THIRD-PARTY.txt")


def main():
    dist = HERE / "dist"
    exes = list(dist.glob("*.exe"))
    if len(exes) != 1:
        sys.exit("dist/ has no exe: run build.bat first")
    said = json.loads(subprocess.run([str(exes[0]), "version"], capture_output=True, check=True, timeout=20).stdout)
    name = said["name"]
    title = re.search(r'BRIDGE_TITLE "(.+?)"', (HERE / "CMakeLists.txt").read_text("utf-8"))[1]
    readme = (dist / "README.md").read_text("utf-8")
    if exes[0].stem != name or not readme.startswith(f"# {title}\n") or f"{name}.exe version" not in readme:
        sys.exit("the exe, its own word and README.md do not have the same name")
    if (dist / "README.md").read_bytes() != (HERE / "README.md").read_bytes():
        sys.exit("README.md is newer than dist/: run build.bat again")
    files = (exes[0].name, *FILES)
    there = {f.relative_to(dist).as_posix() for f in dist.rglob("*") if f.is_file()}
    if there != set(files):
        sys.exit(f"dist/ is not what it should be: {sorted(there ^ set(files))}")

    out = HERE / "release" / f"{name}-{said['version']}-win64.zip"
    out.parent.mkdir(exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for f in files:
            entry = zipfile.ZipInfo(f, (2026, 1, 1, 0, 0, 0))
            entry.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(entry, (dist / f).read_bytes())
    for f in (out, exes[0]):
        b = f.read_bytes()
        print(f"{f.name}  {len(b)} bytes  sha256 {hashlib.sha256(b).hexdigest()}")
    print(out)


if __name__ == "__main__":
    main()
