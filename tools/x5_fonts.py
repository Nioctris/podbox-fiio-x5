#!/usr/bin/env python3
"""Make the FiiO X5's larger copies of the scrim theme's fonts.

Usage: x5_fonts.py FONT_DIR OUT_DIR

Every font grows by SCALE. Glyphs are drawn anew from the system's Noto Sans
and Noto Sans CJK; what neither has, and the icons, are resampled from the
font in FONT_DIR. The icons gain one of our own, the USB trident, after the
last. Needs Pillow and NumPy.
"""
import struct, sys
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw, ImageFont

SCALE = 13 / 12
NOTO = Path("/usr/share/fonts/noto")
CJK = Path("/usr/share/fonts/noto-cjk")
# name: (em size as measured from the capitals, weight, new name)
FONTS = {
    "12-noto-sans": (11, "Regular", "13-noto-sans"),
    "18-noto-sans": (15, "Regular", "19-noto-sans"),
    "18-noto-sans-bold": (15, "Bold", "19-noto-sans-bold"),
    "22-noto-sans-medium": (18.4, "Medium", "24-noto-sans-medium"),
    "26-noto-sans-medium": (22, "Medium", "28-noto-sans-medium"),
    "24x24-icons": (24, None, "26x26-icons"),
}


class Font:
    def __init__(self, path):
        b = path.read_bytes()
        (self.maxw, self.h, self.asc, depth, self.first, self.default, self.n,
         nbits, noff, nw) = struct.unpack_from("<HHHHIIIIII", b, 4)
        assert b[:4] == b"RB12" and depth == 1 and noff == nw == self.n
        long = nbits >= 0xFFDB
        at = 36 + nbits + (-nbits % (4 if long else 2))
        self.off = struct.unpack_from("<%d%s" % (noff, "I" if long else "H"), b, at)
        self.w = b[at + noff * (4 if long else 2):][:nw]
        self.bits = b[36:36 + nbits]

    def glyph(self, i):
        """Coverage 0-15, height x width; the file has 15 for none"""
        n = self.w[i] * self.h
        raw = np.frombuffer(self.bits, np.uint8, (n + 1) // 2, self.off[i])
        px = np.empty(len(raw) * 2, np.uint8)
        px[0::2], px[1::2] = raw & 15, raw >> 4
        return 15 - px[:n].reshape(self.h, self.w[i])


def pack(g):
    v = 15 - g.reshape(-1).astype(np.uint8)
    if len(v) & 1:
        v = np.append(v, 0).astype(np.uint8)
    return (v[0::2] | v[1::2] << 4).tobytes()


def covered(path, index=0):
    from fontTools.ttLib import TTFont
    return set(TTFont(path, fontNumber=index, lazy=True).getBestCmap())


def draw(font, ch, width, h, asc):
    im = Image.new("L", (width, h), 0)
    ImageDraw.Draw(im).text((0, asc), ch, 255, font=font, anchor="ls")
    return (np.asarray(im).astype(int) * 15 + 127) // 255


def usb_icon(h):
    """The USB sign, h x h, drawn eight times larger and reduced"""
    k = h * 8 / 24
    im = Image.new("L", (h * 8, h * 8), 0)
    d = ImageDraw.Draw(im)

    def line(*pts):
        pts = [(x * k, y * k) for x, y in pts]
        d.line(pts, 255, round(1.9 * k), joint="curve")
        for x, y in pts:
            d.ellipse((x - .95 * k, y - .95 * k, x + .95 * k, y + .95 * k), 255)

    def dot(x, y, r):
        d.ellipse(((x - r) * k, (y - r) * k, (x + r) * k, (y + r) * k), 255)

    line((12, 5), (12, 20))
    d.polygon([(12 * k, 1 * k), (15.2 * k, 6 * k), (8.8 * k, 6 * k)], 255)
    dot(12, 20.4, 2.6)
    line((12, 17), (6.5, 13.5), (6.5, 11))
    dot(6.5, 10, 2.2)
    line((12, 14.5), (17.5, 11.5), (17.5, 9))
    d.rectangle((15.5 * k, 6.5 * k, 19.5 * k, 10.5 * k), 255)
    im = im.resize((h, h), Image.LANCZOS)
    return (np.asarray(im).astype(int) * 15 + 127) // 255


def main():
    src, out = Path(sys.argv[1]), Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    for name, (em, weight, new) in FONTS.items():
        old = Font(src / (name + ".fnt"))
        faces = []
        if weight:
            for path in (NOTO / f"NotoSans-{weight}.ttf",
                         CJK / f"NotoSansCJK-{weight}.ttc"):
                faces.append((ImageFont.truetype(str(path), em * SCALE,
                              layout_engine=ImageFont.Layout.BASIC), covered(path)))
        h = int(np.ceil(old.h * SCALE)) if weight else round(old.h * SCALE)
        asc = round(old.asc * SCALE)
        data, off, wid, count = bytearray(), [], bytearray(), [0, 0]
        blank = old.off[old.default - old.first]
        for i in range(old.n):
            code = i + old.first
            if old.off[i] == blank and code != old.default:
                off.append(None)
                wid.append(0)
                continue
            face = next((f for f, c in faces if code in c), None)
            if face:
                w = max(1, min(255, round(face.getlength(chr(code)))))
                g = draw(face, chr(code), w, h, asc)
            else:
                w = max(1, round(old.w[i] * SCALE)) if old.w[i] else 0
                im = Image.fromarray(old.glyph(i) * 17)
                g = (np.asarray(im.resize((w, h), Image.LANCZOS)).astype(int) * 15
                     + 127) // 255 if w else np.zeros((h, 0), int)
            count[face is None] += 1
            off.append(len(data))
            wid.append(w)
            data += pack(g)
        if not weight:
            assert old.first + old.n == ord("\u0127")  # as x5_theme.py names it
            off.append(len(data))
            wid.append(h)
            data += pack(usb_icon(h))
            old.n += 1
        d = old.default - old.first
        for i, o in enumerate(off):
            if o is None:
                off[i], wid[i] = off[d], wid[d]
        long = len(data) >= 0xFFDB
        pad = -len(data) % (4 if long else 2)
        head = b"RB12" + struct.pack("<HHHHIIIIII", max(wid), h, asc, 1, old.first,
                                     old.default, old.n, len(data), old.n, old.n)
        (out / (new + ".fnt")).write_bytes(
            head + data + b"\0" * pad
            + struct.pack("<%d%s" % (old.n, "I" if long else "H"), *off) + wid)
        print(f"{new}: height {h}, {count[0]} drawn, {count[1]} resampled, "
              f"{(out / (new + '.fnt')).stat().st_size} bytes")


if __name__ == "__main__":
    main()
