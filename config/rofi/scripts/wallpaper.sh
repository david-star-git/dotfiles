#!/usr/bin/env bash
# Super+Shift+W: pick a wallpaper from ~/Pictures/Wallpapers.
# A glass band with tall cards. Thumbnails are cached in ~/.cache/macglass/wall-thumbs.

dir="${WALLPAPER_DIR:-$HOME/Pictures/Wallpapers}"
set_script="$HOME/.config/hypr/scripts/wallpaper-set.sh"
cache="$HOME/.cache/macglass/wall-thumbs"
state="$HOME/.cache/hypr/wallpaper"
mkdir -p "$dir" "$cache"

pkill -x rofi && exit 0

mapfile -t files < <(find "$dir" -maxdepth 1 -type f \( -iname '*.jpg' -o -iname '*.jpeg' -o -iname '*.png' -o -iname '*.webp' \) | sort)
[ "${#files[@]}" -gt 0 ] || { notify-send -a wallpaper "No wallpapers" "Drop images into $dir"; exit 0; }

if command -v magick >/dev/null 2>&1; then
    im_cmd=magick
else
    im_cmd=convert
fi

# Card size follows the screen: six columns, tall portrait cards.
read -r w h < <(hyprctl monitors -j 2>/dev/null \
    | jq -r '[.[] | select(.focused)][0] | "\((.width / .scale) | floor) \((.height / .scale) | floor)"' 2>/dev/null)
case "${w}${h}" in *[!0-9]*|"") w=1920; h=1080 ;; esac
card_h=$((h * 37 / 100))
card_w=$((card_h * 11 / 16))
tw=$((card_w * 2))
th=$((card_h * 2))
radius=$((card_h * 2 / 10))

# One cropped, rounded PNG per wallpaper. The cache key includes size and mtime.
make_thumb() {
    local src="$1" out="$2" mask
    [ -s "$out" ] && return 0
    mask="$out.mask.png"
    "$im_cmd" -size "${tw}x${th}" xc:none -fill white \
        -draw "roundrectangle 0,0,$((tw - 1)),$((th - 1)),$radius,$radius" "$mask" 2>/dev/null
    "$im_cmd" "${src}[0]" -auto-orient -thumbnail "${tw}x${th}^" -gravity center -extent "${tw}x${th}" \
        -alpha set "$mask" -compose DstIn -composite "PNG32:$out" 2>/dev/null
    rm -f "$mask"
}
export -f make_thumb
export tw th radius
export im_cmd

thumbs=()
jobs_list=()
for f in "${files[@]}"; do
    key="$(printf '%s|%s|%s' "$f" "$(stat -c %Y "$f")" "${tw}x${th}" | md5sum | cut -c1-16)"
    thumbs+=("$cache/$key.png")
    jobs_list+=("$f" "$cache/$key.png")
done
# shellcheck disable=SC2016
printf '%s\0' "${jobs_list[@]}" | xargs -0 -n2 -P4 bash -c 'make_thumb "$0" "$1"'

# Preselect the current wallpaper.
selected=0
if [ -r "$state" ]; then
    current="$(cat "$state")"
    for i in "${!files[@]}"; do
        [ "${files[$i]}" = "$current" ] && selected=$i && break
    done
fi

choice="$(
    for i in "${!files[@]}"; do
        printf '%s\0icon\x1f%s\n' "$(basename "${files[$i]}")" "${thumbs[$i]}"
    done | rofi -dmenu -i -no-default-config -config "$HOME/.config/rofi/wallpaper.rasi" \
        -show-icons -p "" -format i -selected-row "$selected" \
        -theme-str "element-icon { size: ${card_h}px; } window { height: $((card_h + 150))px; }"
)"
[ -n "$choice" ] && "$set_script" "${files[$choice]}"
