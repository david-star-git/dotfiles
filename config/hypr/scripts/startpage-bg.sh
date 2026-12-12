#!/usr/bin/env bash
# startpage-bg.sh [IMAGE]  write a soft copy (blurred, tones kept) of the wallpaper for the
# LibreWolf start page (config/macglass/startpage/bg.jpg).

state="$HOME/.cache/hypr/wallpaper"
img="${1:-}"
[ -n "$img" ] || { [ -r "$state" ] && img="$(cat "$state")"; }
[ -f "$img" ] || exit 1

out="$HOME/.config/macglass/startpage/bg.jpg"
mkdir -p "$(dirname "$out")"
if command -v magick >/dev/null 2>&1; then im=magick; else im=convert; fi
tmp="$out.tmp.jpg"
"$im" "${img}[0]" -auto-orient -resize '1920x1080^' -gravity center -extent 1920x1080 \
    -virtual-pixel mirror -blur 0x5 -modulate 100,104 -quality 88 "$tmp" 2>/dev/null && mv -f "$tmp" "$out"
