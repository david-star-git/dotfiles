#!/usr/bin/env python3
"""Pick the macglass accent for a wallpaper.

usage: accent.py IMAGE            print the accent name (green, blue, ...)
       accent.py IMAGE --debug    also print the hue histogram

How it works: the image is shrunk to 64x64 with ImageMagick (no Python
imaging library needed), every colorful pixel votes for its hue (weighted by
saturation and brightness, so a small vivid sun beats a big gray-blue haze),
the strongest hue wins, and that hue is mapped to the nearest of the accent
colors in palette.toml. Gray or very dark/bright images fall back to the
default accent.
"""

import colorsys
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
SIZE = 64
MIN_SAT = 0.22        # below this a pixel is "gray" and does not vote
MIN_VAL = 0.20        # too dark to have a visible hue
MAX_VAL = 0.98
MIN_SHARE = 0.015     # colorful pixels needed (share of the image) or fall back
BIN = 6               # degrees per histogram bin


def load_accents():
    with open(HERE / "palette.toml", "rb") as fh:
        pal = tomllib.load(fh)
    return pal["accent"]["default"], pal["accents"]


def hue_of(hex_color):
    h = hex_color.lstrip("#")
    r, g, b = (int(h[i:i + 2], 16) / 255 for i in (0, 2, 4))
    return colorsys.rgb_to_hsv(r, g, b)[0] * 360


def circ_dist(a, b):
    d = abs(a - b) % 360
    return min(d, 360 - d)


def read_pixels(path):
    im = shutil.which("magick") or shutil.which("convert")
    if im is None:
        raise RuntimeError("ImageMagick is needed (magick or convert)")
    cmd = [im, f"{path}[0]", "-auto-orient", "-resize", f"{SIZE}x{SIZE}!", "-alpha", "off",
           "-colorspace", "sRGB", "-depth", "8", "rgb:-"]
    data = subprocess.run(cmd, capture_output=True, check=True, timeout=30).stdout
    n = len(data) // 3
    return [(data[i * 3] / 255, data[i * 3 + 1] / 255, data[i * 3 + 2] / 255) for i in range(n)]


def dominant_hue(pixels):
    """Return (hue in degrees, share of colorful pixels) or (None, share)."""
    bins = [0.0] * (360 // BIN)
    colorful = 0
    for r, g, b in pixels:
        h, s, v = colorsys.rgb_to_hsv(r, g, b)
        if s < MIN_SAT or v < MIN_VAL or v > MAX_VAL:
            continue
        colorful += 1
        weight = (s ** 1.5) * (0.4 + v)
        bins[int(h * 360 // BIN) % len(bins)] += weight
    share = colorful / max(1, len(pixels))
    if share < MIN_SHARE:
        return None, share, bins
    n = len(bins)
    # Smooth over neighbours so a hue split across two bins still wins.
    smooth = [bins[i] + 0.5 * (bins[(i - 1) % n] + bins[(i + 1) % n]) for i in range(n)]
    best = max(range(n), key=lambda i: smooth[i])
    return best * BIN + BIN / 2, share, bins


def nearest_accent(hue, accents):
    return min(accents, key=lambda name: circ_dist(hue, hue_of(accents[name]["base"])))


def pick(path):
    default, accents = load_accents()
    try:
        hue, share, bins = dominant_hue(read_pixels(path))
    except (OSError, RuntimeError, subprocess.SubprocessError):
        return default, None, 0.0, []
    if hue is None:
        return default, None, share, bins
    return nearest_accent(hue, accents), hue, share, bins


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    name, hue, share, bins = pick(sys.argv[1])
    if "--debug" in sys.argv:
        print(f"hue {hue if hue is None else round(hue)}  colorful {share:.1%}", file=sys.stderr)
        top = sorted(range(len(bins)), key=lambda i: -bins[i])[:5]
        print("top bins: " + ", ".join(f"{i * BIN}deg={bins[i]:.1f}" for i in top), file=sys.stderr)
    print(name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
