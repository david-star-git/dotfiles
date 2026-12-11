#!/usr/bin/env python3
"""Build the Kvantum theme "macglass" from the installed KvFlat theme.

usage: kvantum.py OUT_DIR   (OUT_DIR is normally ~/.config/Kvantum)

KvFlat supplies the widget artwork (SVG) and the layout hacks. The palette
colors from config/theme/Kvantum/GeneralColors.kvconfig replace its colors.
Needs the kvantum package, which ships the base themes in /usr/share/Kvantum.
"""

import re
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
COLORS = HERE.parent / "Kvantum" / "GeneralColors.kvconfig"
BASES = ["KvFlat", "KvGnomeDark", "KvAdaptaDark"]
ROOTS = [Path("/usr/share/Kvantum"), Path.home() / ".local/share/Kvantum"]


def find_base():
    for name in BASES:
        for root in ROOTS:
            cfg, svg = root / name / f"{name}.kvconfig", root / name / f"{name}.svg"
            if cfg.exists() and svg.exists():
                return name, cfg, svg
    return None


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    base = find_base()
    if base is None:
        print("kvantum.py: no base theme found in /usr/share/Kvantum (install kvantum)")
        return 1
    name, cfg, svg = base
    out = Path(sys.argv[1]) / "macglass"
    out.mkdir(parents=True, exist_ok=True)

    text = cfg.read_text()
    # Drop the old color section, then append ours.
    text = re.sub(r"^\[GeneralColors\][^\[]*", "", text, flags=re.M)
    text = text.rstrip() + "\n\n" + COLORS.read_text()
    (out / "macglass.kvconfig").write_text(text)
    shutil.copyfile(svg, out / "macglass.svg")
    (Path(sys.argv[1]) / "kvantum.kvconfig").write_text("[General]\ntheme=macglass\n")
    print(f"macglass Kvantum theme written to {out} (base {name})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
