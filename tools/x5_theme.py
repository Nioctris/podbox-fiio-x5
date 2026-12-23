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
# The X5 has no tuner
for p in ("scrim.fms", "scrim_p.fms", "scrim/dial_needle.bmp", "scrim_p/dial_needle.bmp"):
    (out / "wps" / p).unlink()
for d in ("scrim", "scrim_p"):
    for f in ("volband", "volfill"):
        bar(out / "wps" / d / f"{f}.bmp")

volume = [
    ("%Vl(Volume,0,0,320,35,", "%Vl(Volume,0,0,400,35,"),
    ("%Vl(Volume,8,6,304,24,", "%Vl(Volume,8,6,384,24,"),
    ("%Vl(Volume,40,15,240,6,-)", "%Vl(Volume,40,15,320,6,-)"),
    ("%dr(0,0,240,6,000000)%pv(0,0,240,6,", "%dr(0,0,320,6,000000)%pv(0,0,320,6,"),
]

# The USB mode row of the main menu names its mode, and has an icon of its own
p = out / "wps" / "scrim.sbs"
s = p.read_text()
s, n = re.subn(r"%\?if\(%Lk,=,10\)<\u010b\|(.*)", lambda m:
               "%?if(%ss(0,4,%LT),=,USB:)<\u012d|" + m[0] + ">", s)
if n != 1:
    sys.exit("scrim.sbs: no row icons")
p.write_text(s)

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
    ("%Vl(AlbumArtist,74,66,233,", "%Vl(AlbumArtist,74,66,313,"),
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
    # the panel goes on under the bar here, and needs no line to end it
    ("%dr(0,145,240,1,dominant<30:000000,-,10)", ""),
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

# Everything a twelfth larger, with the fonts of x5_fonts.py: rows of 33 (52
# with art), nine and six of them to a screen
FONTS = [("24x24-icons", "26x26-icons"), ("18-noto-sans", "19-noto-sans"),
         ("26-noto-sans-medium", "28-noto-sans-medium"),
         ("22-noto-sans-medium", "24-noto-sans-medium"),
         ("12-noto-sans", "13-noto-sans")]


def fonts(name):
    p = out / "wps" / name
    p.write_text(re.sub(r"%Fl\((\d+),([\w-]+?)(-bold)?\.fnt\)", lambda m:
                 f"%Fl({m[1]},{dict(FONTS)[m[2]]}{m[3] or ''}.fnt)", p.read_text()))


for f in ("scrim.sbs", "scrim.wps", "scrim_p.wps"):
    fonts(f)

edit("scrim.sbs", [
    ("%Lb(Rows,380,30,-,48)", "%Lb(Rows,380,33,-,52)"),
    ("%Vl(ChromeG,10,8,280,20,3)", "%Vl(ChromeG,10,7,274,22,3)"),
    ("%Vl(ChromeN,10,8,232,20,3)", "%Vl(ChromeN,10,7,226,22,3)"),
    ("%Vl(Chrome,369,5,24,24,2)", "%Vl(Chrome,367,4,26,26,2)"),
    ("%Vl(ChromeG,290,8,70,24,1)", "%Vl(ChromeG,286,7,76,24,1)"),
    ("%Vl(ChromeN,242,8,118,24,1)", "%Vl(ChromeN,238,7,124,24,1)"),
    ("%Vi(-,10,46,380,304,-)", "%Vi(-,10,49,380,297,-)"),
    ("%Vi(notes,10,46,380,242,-)", "%Vi(notes,10,41,380,264,-)"),
    ("%Vi(album,10,114,380,240,-)", "%Vi(album,10,119,380,231,-)"),
    ("%Vi(shownotes,10,100,380,210,-)", "%Vi(shownotes,10,105,380,198,-)"),
    ("%Vi(art,10,54,380,288,-)", "%Vi(art,10,42,380,312,-)"),
    ("%dr(5,312,390,42,", "%dr(5,309,390,46,"),
    ("%Vl(Notes,13,314,374,38,", "%Vl(Notes,13,311,374,42,"),
    # rows
    ("%Vl(Rows,2,3,24,24,2)", "%Vl(Rows,2,3,26,26,2)"),
    ("%Vl(Rows,0,5,30,20,3)", "%Vl(Rows,0,6,32,22,3)"),
    ("%Vl(Rows,36,0,3,30,-)", "%Vl(RowsBar,38,0,3,33,-)"),
    ("%Vl(Rows,2,0,3,30,-)", "%Vl(RowsBar,2,0,3,33,-)"),
    ("%dr(0,0,3,30,", "%dr(0,0,3,33,"),
    ("%Vl(Rows,46,5,330,20,-)", "%Vl(Rows,50,6,326,22,-)"),
    ("%Vl(Rows,46,5,299,20,-)", "%Vl(Rows,50,6,292,22,-)"),
    ("%Vl(Rows,12,5,364,20,-)", "%Vl(Rows,12,6,364,22,-)"),
    ("%Vl(Rows,12,5,333,20,-)", "%Vl(Rows,12,6,330,22,-)"),
    ("%Vl(Rows,352,3,24,24,2)", "%Vl(Rows,350,3,26,26,2)"),
    # tracks numbered after their disc
    ("%Vl(Rows,5,5,39,20,3)", "%Vl(Rows,5,6,43,22,3)"),
    ("%Vl(Rows,10,3,24,24,2)", "%Vl(Rows,11,3,26,26,2)"),
    ("%Vl(Rows,46,0,3,30,-)", "%Vl(RowsBar,50,0,3,33,-)"),
    ("%Vl(Rows,56,5,240,20,-)", "%Vl(Rows,61,6,315,22,-)"),
    ("%Vl(Rows,56,5,209,20,-)", "%Vl(Rows,61,6,281,22,-)"),
    # the scroll bar's track and thumb, beside each of the list's places
    ("%dr(315,46,1,184,", "%dr(395,49,1,297,"),
    ("%dr(315,46,1,122,", "%dr(395,41,1,264,"),
    ("%dr(315,114,1,120,", "%dr(395,119,1,231,"),
    ("%dr(315,100,1,90,", "%dr(395,105,1,198,"),
    ("%dr(315,41,1,192,", "%dr(395,42,1,312,"),
    ("%V(314,0,3,240,-)", "%V(394,0,3,360,-)"),
    ("%LB(0,46,3,184,", "%LB(0,49,3,297,"),
    ("%LB(0,46,3,122,", "%LB(0,41,3,264,"),
    ("%LB(0,114,3,120,", "%LB(0,119,3,231,"),
    ("%LB(0,100,3,90,", "%LB(0,105,3,198,"),
    ("%LB(0,41,3,192,", "%LB(0,42,3,312,"),
    # rows with art
    ("%Vl(Rows,10,12,24,24,2)", "%Vl(Rows,11,13,26,26,2)"),
    ("%Vl(Rows,0,2,44,44,-)", "%Vl(Rows,0,2,48,48,-)"),
    ("%Vl(Rows,50,0,3,48,-)", "%Vl(RowsBar,54,0,3,52,-)"),
    ("%dr(0,0,3,48,", "%dr(0,0,3,52,"),
    ("%Vl(Rows,60,14,310,20,-)", "%Vl(Rows,65,15,305,22,-)"),
    ("%Vl(Rows,60,14,286,20,-)", "%Vl(Rows,65,15,280,22,-)"),
    ("%Vl(Rows,352,12,24,24,2)", "%Vl(Rows,350,13,26,26,2)"),
    # headers
    ("%Vl(AlbumHead,74,46,313,20,3)", "%Vl(AlbumHead,74,44,313,21,3)"),
    ("%Vl(AlbumArtist,74,66,313,20,4)", "%Vl(AlbumArtist,74,65,313,21,4)"),
    ("%Vk(46,60)", "%Vk(44,63)"),
    ("%Vl(AlbumHead,74,86,313,20,4)", "%Vl(AlbumHead,74,86,313,21,4)"),
    ("%Vl(ShowHead,68,49,319,20,3)", "%Vl(ShowHead,68,48,319,21,3)"),
    ("%Vl(ShowHead,68,70,319,20,4)", "%Vl(ShowHead,68,70,319,21,4)"),
    ("%Vl(Volume,8,6,384,24,2)", "%Vl(Volume,8,5,384,26,2)"),
])
p = out / "wps" / "scrim.sbs"
s = p.read_text()
s = re.sub(r"%Vl\((Quick[LTRB]),(\d+),(\d+),(24|136),(24|20),", lambda m:
           "%%Vl(%s,%d,%d,%s," % (m[1], int(m[2]) + (0 if m[4] == "24" else 2),
                                  int(m[3]) - 1,
                                  "26,26" if m[4] == "24" else "134,22"), s)
p.write_text(s)

edit("scrim.wps", [
    ("%dr(0,215,400,145,", "%dr(0,210,400,150,"),
    ("%dr(0,243,400,117,", "%dr(0,241,400,119,"),
    ("%Vl(Short,10,251,380,28,", "%Vl(Short,10,248,380,30,"),
    ("%Vl(Tall,10,223,380,55,", "%Vl(Tall,10,217,380,61,"),
    ("%Vl(Panel,10,280,380,20,", "%Vl(Panel,10,280,380,22,"),
    ("%Vl(Panel,10,318,40,14,", "%Vl(Panel,10,318,46,15,"),
    ("%Vl(Panel,340,318,50,14,", "%Vl(Panel,334,318,56,15,"),
    ("%Vl(Chrome,2,2,76,24,4)", "%Vl(Chrome,2,2,80,26,4)"),
    ("%Vl(Volume,8,6,384,24,4)", "%Vl(Volume,8,5,384,26,4)"),
])
edit("scrim_p.wps", [
    ("%V(15,272,370,28,", "%V(15,271,370,28,"),
    ("%V(15,300,370,20,", "%V(15,301,370,22,"),
    ("%V(15,331,40,14,", "%V(12,331,46,15,"),
    ("%V(345,331,40,14,", "%V(342,331,46,15,"),
    ("%V(318,6,76,24,4)", "%V(316,5,80,26,4)"),
    ("%Vl(Volume,8,6,384,24,4)", "%Vl(Volume,8,5,384,26,4)"),
])

# A third look: scrim_p with a turning record (apps-ipod/skin/vinyl.c) for the
# cover. The arm shows a pause, so the bars and the fade go.
shutil.copytree(out / "wps" / "scrim_p", out / "wps" / "vinyl")
s = (out / "wps" / "scrim_p.wps").read_text()
s = s.replace("#scrim_p\n", "#vinyl\n", 1)
for a, b in [
    ("%Cl(80,16,240,240,c,c,-,8,original)%Cd(original)",
     "%Cl(92,52,168,168,c,c,-,-,vinyl)%Cd(vinyl)"),
    ("# Paused: fade the cover, under the pause bars below\n"
     "%?mp<||%dr(80,16,240,240,!000000,-,8,8)||>\n#\n", ""),
    ("# Pause bars over the cover while paused\n%?mp<||%Vd(Paused)||>\n#\n", ""),
]:
    if a not in s:
        sys.exit(f"vinyl.wps: not found: {a}")
    s = s.replace(a, b)
s, n = re.subn(r"# Pause bars, centred.*?\n(?=# Volume overlay)", "", s, flags=re.S)
if n != 1:
    sys.exit("vinyl.wps: no pause bars")
(out / "wps" / "vinyl.wps").write_text(s)
# The theme files name the fonts too: loading one must not undo the sizes above
(out / "themes").mkdir(exist_ok=True)
for name in ("scrim", "scrim_p"):
    s = (src / "themes" / f"{name}.cfg").read_text()
    s, n = re.subn(r"/18-noto-sans(-bold)?\.fnt", r"/19-noto-sans\1.fnt", s)
    if n != 2:
        sys.exit(f"{name}.cfg: fonts not found")
    s = re.sub(r"(?m)^fms: .*\n", "", s)
    (out / "themes" / f"{name}.cfg").write_text(s)
s = s.replace("#scrim_p\n", "#vinyl\n", 1).replace("wps: scrim_p\n", "wps: vinyl\n")
(out / "themes" / "vinyl.cfg").write_text(s)
# What a player without a config.cfg starts with
s = (src.parents[1] / "default-config.cfg").read_text()
s, n = re.subn(r"/18-noto-sans(-bold)?\.fnt", r"/19-noto-sans\1.fnt", s)
if n != 2:
    sys.exit("default-config.cfg: fonts not found")
s = re.sub(r"(?m)^fms: .*\n", "", s)
(out / "default-config.cfg").write_text(
    s + "\n# the X5 panel shows them at 62 Hz\nscreen transitions: slide\n")
