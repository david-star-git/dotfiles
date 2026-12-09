#!/usr/bin/env bash
# Super+Shift+W: pick a wallpaper from ~/Pictures/Wallpapers with thumbnails.

dir="${WALLPAPER_DIR:-$HOME/Pictures/Wallpapers}"
set_script="$HOME/.config/hypr/scripts/wallpaper-set.sh"
mkdir -p "$dir"

mapfile -t files < <(find "$dir" -maxdepth 1 -type f \( -iname '*.jpg' -o -iname '*.jpeg' -o -iname '*.png' -o -iname '*.webp' \) | sort)
[ "${#files[@]}" -gt 0 ] || { notify-send -a wallpaper "No wallpapers" "Drop images into $dir"; exit 0; }

choice="$(
    for f in "${files[@]}"; do
        printf '%s\0icon\x1f%s\n' "$(basename "$f")" "$f"
    done | rofi -dmenu -i -no-default-config -config "$HOME/.config/rofi/launchpad.rasi" \
        -show-icons -p "" -theme-str 'listview { columns: 4; lines: 2; } element-icon { size: 160px; }'
)"
[ -n "$choice" ] && "$set_script" "$dir/$choice"
