#!/usr/bin/env python3
"""Make the FiiO X5 (400x360) copy of the scrim theme from the 320x240 one.

Usage: x5_theme.py SCRIM_DIR OUT_DIR   (both hold a .rockbox)
Every replacement must match, so a change upstream fails here, loudly.
"""
import re, shutil, struct, sys
from pathlib import Path

src, out = (Path(a) / ".rockbox" for a in sys.argv[1:3])


def bar(path):
    """Stretch a 24-bit bar image from 240 to 320 pixels."""
    b = path.read_bytes()
    off, w, h = struct.unpack_from("<I", b, 10)[0], *struct.unpack_from("<ii", b, 18)
    row, new = (w * 3 + 3) & ~3, 320
    head = bytearray(b[:off])
    body = b"".join(
        b"".join(b[off + y * row + (x * w // new) * 3:][:3] for x in range(new))
        for y in range(h))
    struct.pack_into("<i", head, 18, new)
    struct.pack_into("<I", head, 2, off + len(body))
    struct.pack_into("<I", head, 34, len(body))
    path.write_bytes(bytes(head) + body)


def edit(name, pairs):
    p = out / "wps" / name
    s = p.read_text()
    for a, b in pairs:
        if a not in s:
            sys.exit(f"{name}: not found: {a}")
        s = s.replace(a, b)
    p.write_text(s)


shutil.rmtree(out, ignore_errors=True)
(out / "wps").mkdir(parents=True)
shutil.copytree(src / "wps", out / "wps", dirs_exist_ok=True)
for d in ("scrim", "scrim_p"):
    for f in ("volband", "volfill"):
        bar(out / "wps" / d / f"{f}.bmp")

volume = [
    ("%Vl(Volume,0,0,320,35,", "%Vl(Volume,0,0,400,35,"),
    ("%Vl(Volume,8,6,304,24,", "%Vl(Volume,8,6,384,24,"),
    ("%Vl(Volume,40,15,240,6,-)", "%Vl(Volume,40,15,320,6,-)"),
    ("%dr(0,0,240,6,000000)%pv(0,0,240,6,", "%dr(0,0,320,6,000000)%pv(0,0,320,6,"),
]

edit("scrim.sbs", volume + [
    ("%Cl(0,-40,320,320,", "%Cl(0,-20,400,400,"),
    ("%dr(0,0,320,35,", "%dr(0,0,400,35,"),
    ("%dr(0,35,320,205,", "%dr(0,35,400,325,"),
    ("%dr(5,192,310,42,", "%dr(5,312,390,42,"),
    ("%dr(5,40,310,58,", "%dr(5,40,390,58,"),
    ("%dr(5,40,310,70,", "%dr(5,40,390,70,"),
    ("%Lb(Rows,300,30,-,48)", "%Lb(Rows,380,30,-,48)"),
    ("%Vl(Chrome,0,0,320,35,3)", "%Vl(Chrome,0,0,400,35,3)"),
    ("%Vl(ChromeG,10,8,200,", "%Vl(ChromeG,10,8,280,"),
    ("%Vl(ChromeN,10,8,152,", "%Vl(ChromeN,10,8,232,"),
    ("%Vl(Chrome,289,", "%Vl(Chrome,369,"),
    ("%Vl(ChromeG,210,", "%Vl(ChromeG,290,"),
    ("%Vl(ChromeN,162,", "%Vl(ChromeN,242,"),
    ("%Vi(-,10,46,300,184,-)", "%Vi(-,10,46,380,304,-)"),
    ("%Vi(covers,0,35,320,205,-)", "%Vi(covers,0,35,400,325,-)"),
    ("%Vi(notes,10,46,300,122,-)", "%Vi(notes,10,46,380,242,-)"),
    ("%Vi(album,10,114,300,120,-)", "%Vi(album,10,114,380,240,-)"),
    ("%Vi(shownotes,10,100,300,90,-)", "%Vi(shownotes,10,100,380,210,-)"),
    ("%Vi(art,10,41,300,192,-)", "%Vi(art,10,54,380,288,-)"),
    ("%Vl(Rows,46,5,250,", "%Vl(Rows,46,5,330,"),
    ("%Vl(Rows,46,5,219,", "%Vl(Rows,46,5,299,"),
    ("%Vl(Rows,12,5,284,", "%Vl(Rows,12,5,364,"),
    ("%Vl(Rows,12,5,253,", "%Vl(Rows,12,5,333,"),
    ("%Vl(Rows,272,", "%Vl(Rows,352,"),
    ("%Vl(Rows,60,14,230,", "%Vl(Rows,60,14,310,"),
    ("%Vl(Rows,60,14,206,", "%Vl(Rows,60,14,286,"),
    ("%Vl(Notes,13,194,294,", "%Vl(Notes,13,314,374,"),
    ("%Vl(AlbumHead,74,46,233,", "%Vl(AlbumHead,74,46,313,"),
    ("%Vl(AlbumHead,74,66,233,", "%Vl(AlbumHead,74,66,313,"),
    ("%Vl(AlbumHead,74,86,233,", "%Vl(AlbumHead,74,86,313,"),
    ("%Vl(ShowHead,68,49,239,", "%Vl(ShowHead,68,49,319,"),
    ("%Vl(ShowHead,68,70,239,", "%Vl(ShowHead,68,70,319,"),
])

# Quick settings: two columns of 182, the block centred under the title
p = out / "wps" / "scrim.sbs"
s = p.read_text()
s = re.sub(r"%dr\((12|164),(62|142),144,72,", lambda m:
           f"%dr({12 if m[1] == '12' else 206},{int(m[2]) + 59},182,72,", s)
s = re.sub(r"%Vl\((Quick[LTRB]),(\d+),(\d+),(\d+),", lambda m:
           "%%Vl(%s,%d,%d,%s," % (m[1], int(m[2]) + (42 if int(m[2]) > 160 else 0),
                                  int(m[3]) + 59, "136" if m[4] == "98" else m[4]), s)
p.write_text(s)

# Now Playing: the cover fills the screen, the panel lies across its foot
edit("scrim.wps", volume + [
    ("%Cl(80,0,240,240,", "%Cl(0,-20,400,400,"),
    (",>,230)", ",>,380)"),
    ("%dr(0,50,240,90,dominant<30:000000,-,10)|%dr(0,77,240,63,dominant<30:000000,-,10)",
     "%dr(0,215,400,145,dominant<30:000000,-,13)|%dr(0,243,400,117,dominant<30:000000,-,13)"),
    ("%dr(0,140,240,5,", "%dr(10,307,380,5,"),
    ("%Vl(Short,5,85,230,28,", "%Vl(Short,10,251,380,28,"),
    ("%Vl(Tall,5,58,230,55,", "%Vl(Tall,10,223,380,55,"),
    ("%Vl(Panel,5,113,230,20,", "%Vl(Panel,10,280,380,20,"),
    ("%Vl(Panel,0,140,240,5,", "%Vl(Panel,10,307,380,5,"),
    ("%Vl(Panel,5,150,30,14,3)", "%Vl(Panel,10,318,40,14,3)%Vf(!ffffff)"),
    ("%Vl(Panel,45,150,30,14,3)", "%Vl(Panel,340,318,50,14,3)%Vf(!ffffff)"),
    ("%Vl(Chrome,0,0,320,35,4)", "%Vl(Chrome,0,0,400,35,4)"),
    ("%V(0,200,80,40,-)", "%V(100,318,200,40,-)%Vf(vivid>60:ffffff)"),
    ("%Vl(Chrome,2,2,76,24,4)", "%Vl(Chrome,2,2,76,24,4)%Vf(!ffffff)"),
])

edit("scrim_p.wps", volume + [
    ("%Cl(0,-40,320,320,", "%Cl(0,-20,400,400,"),
    ("%Cl(88,10,145,145,c,c,-,8,", "%Cl(80,16,240,240,c,c,-,8,"),
    ("%dr(88,10,145,145,", "%dr(80,16,240,240,"),
    ("%dr(286,2,", "%dr(366,2,"), ("%dr(262,2,", "%dr(342,2,"),
    ("%dr(50,226,220,3,", "%dr(60,337,280,3,"),
    ("%V(50,226,220,3,", "%V(60,337,280,3,"),
    ("%V(15,171,290,28,", "%V(15,272,370,28,"),
    ("%V(15,196,290,20,", "%V(15,300,370,20,"),
    ("%V(15,220,30,14,", "%V(15,331,40,14,"),
    ("%V(275,220,30,14,", "%V(345,331,40,14,"),
    ("%V(238,6,", "%V(318,6,"),
    ("%Vl(Paused,136,56,", "%Vl(Paused,176,110,"),
])
