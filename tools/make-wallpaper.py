#!/usr/bin/env python3
"""Generate the default wallpaper (macglass dusk): graphite sky, a soft green
horizon glow, fine grain. Run once; the PNG/JPEG is committed to the repo.

usage: make-wallpaper.py OUT.jpg [WIDTH HEIGHT]
"""
import sys
import numpy as np
from PIL import Image, ImageFilter

out = sys.argv[1]
w = int(sys.argv[2]) if len(sys.argv) > 2 else 2560
h = int(sys.argv[3]) if len(sys.argv) > 3 else 1440
rng = np.random.default_rng(7)

yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
x = xx / w
y = yy / h

# base: dark graphite, slightly lighter toward the horizon
top = np.array([15, 15, 16], np.float32)
mid = np.array([26, 26, 29], np.float32)
img = top + (mid - top) * np.clip(y * 1.25, 0, 1)[..., None]

def glow(cx, cy, rx, ry, color, strength):
    d = ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2
    return np.exp(-d)[..., None] * np.array(color, np.float32) * strength

img += glow(0.62, 0.86, 0.55, 0.20, (48, 209, 88), 0.34)   # system green horizon
img += glow(0.30, 0.95, 0.40, 0.14, (64, 200, 224), 0.12)  # teal undertone
img += glow(0.80, 0.20, 0.35, 0.30, (94, 92, 230), 0.07)   # faint indigo high right

# vignette
v = 1 - 0.35 * (((x - 0.5) * 1.1) ** 2 + ((y - 0.5) * 1.1) ** 2)
img *= np.clip(v, 0.55, 1)[..., None]

# grain stops banding on blurred glass
img += rng.normal(0, 1.6, (h, w, 1)).astype(np.float32)

Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(0.6)).save(out, quality=92)
print("wrote", out)
