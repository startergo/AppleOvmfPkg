#!/usr/bin/env python3
# tools/screen-profile.py - describe a guest screenshot without OCR (the 10.6 menu bar font is 12 px and
# OCR gave nothing on it).  Usage: tools/screen-profile.py <image.png|ppm> [rows]
# Prints the size, the per-row top colours for a few sample rows and the overall top colours, so a
# wallpaper / black screen / panic text ("You need to restart your computer") can be told apart by
# their colour signature.  Pure python (no PIL): PNG/PPM -> BMP via sips, BMP parsed here.
# sips writes BMP rows TOP-DOWN (negative height): rows start at the pixel-array offset.
import subprocess, sys, struct, os, tempfile
from collections import Counter

src = sys.argv[1]
nrows = int(sys.argv[2]) if len(sys.argv) > 2 else 12
tmp = tempfile.mkdtemp()
bmp = os.path.join(tmp, "s.bmp")
subprocess.run(["sips", "-s", "format", "bmp", src, "--out", bmp], check=True, capture_output=True)
d = open(bmp, "rb").read()
off = struct.unpack_from("<I", d, 10)[0]
w, h = struct.unpack_from("<ii", d, 18)
bpp = struct.unpack_from("<H", d, 28)[0]
topdown = h < 0
h = abs(h)
bpp //= 8
stride = (w * bpp + 3) & ~3
print(f"{src}: {w}x{h} {bpp*8} bpp {'top-down' if topdown else 'bottom-up'}")


def row(y):
    o = off + y * stride
    return [(d[o + x * bpp + 2], d[o + x * bpp + 1], d[o + x * bpp]) for x in range(w)]


def hexs(c):
    return "%02x%02x%02x" % c


total = Counter()
for y in range(0, h, 8):
    total.update(row(y))
print("overall top colours (every 8th row):", ", ".join(f"{hexs(c)}x{n}" for c, n in total.most_common(6)))
for y in sorted(set([0, 1, 2, 5, 8, 10, 11, 12, 14, h // 4, h // 2, 3 * h // 4, h - 2] + list(range(0, h, max(1, h // nrows))))):
    if 0 <= y < h:
        c = Counter(row(y))
        print(f"row {y:4d}: " + ", ".join(f"{hexs(k)}x{n}" for k, n in c.most_common(4)))
