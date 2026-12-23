#!/usr/bin/env python3
"""Pack the card made by build-x5.sh for download.

Usage: make_release.py CARD NUMBER OUTDIR

Writes OUTDIR/podbox-fiio-x5-NUMBER.zip, to be unpacked into the root of a
card, and OUTDIR/SHA256SUMS. The same card always gives the same archive.
"""
import hashlib, re, sys, zipfile
from pathlib import Path

NEEDED = ["factory.x5", ".rockbox/rockbox-info.txt", ".rockbox/docs/COPYING.txt",
          ".rockbox/docs/LICENSES.txt", ".rockbox/fonts/LICENSE-Noto.txt",
          ".rockbox/fonts/LICENSE-Material-Design-Icons.txt",
          ".rockbox/games/LICENSE-font.txt", ".rockbox/speech/LICENSE-cmudict.txt"]
# what a used card has and a download must not
PERSONAL = re.compile(r"\.rockbox/(config\.cfg.*|otg\.txt|nvram\.bin|.*\.tcd|"
                      r"\.playlist_control|.*\.log)$")


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    card, number, out = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
    files = {p.relative_to(card).as_posix(): p for p in card.rglob("*") if p.is_file()}
    for f in NEEDED:
        if f not in files:
            sys.exit(f"{card}: no {f}")
    for f in files:
        if PERSONAL.match(f) or not f.startswith((".rockbox/", "factory.x5")):
            sys.exit(f"{f} does not belong in a release: use a newly built card")
    info = files[".rockbox/rockbox-info.txt"].read_text()
    version = re.search(r"^Version: ([0-9a-f]{10})-(\d\d)(\d\d)(\d\d)$", info, re.M)
    if not version or "Target: fiiox5\n" not in info:
        sys.exit("not a build for the X5 from a clean commit")
    commit, year, month, day = version.groups()
    readme = (Path(__file__).parent / "README.txt").read_text()
    readme = readme.replace("@N@", number).replace("@COMMIT@", commit)
    data = {f: p.read_bytes() for f, p in files.items()}
    data["PODBOX-X5.txt"] = readme.replace("\n", "\r\n").encode()
    out.mkdir(parents=True, exist_ok=True)
    archive = out / f"podbox-fiio-x5-{number}.zip"
    with zipfile.ZipFile(archive, "w") as z:
        for f in sorted(data):
            i = zipfile.ZipInfo(f, (2000 + int(year), int(month), int(day), 0, 0, 0))
            i.compress_type, i.external_attr = zipfile.ZIP_DEFLATED, 0o644 << 16
            z.writestr(i, data[f], compresslevel=9)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    (out / "SHA256SUMS").write_text(f"{digest}  {archive.name}\n")
    print(f"{archive}: {len(data)} files, {archive.stat().st_size} bytes")


if __name__ == "__main__":
    main()
