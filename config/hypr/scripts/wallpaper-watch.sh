#!/usr/bin/env bash
# Watches the wallpaper folder. When an image is dropped in, a notification
# offers to set it. The picker (Super+Shift+W) always lists the current files,
# so nothing needs registering.

dir="${WALLPAPER_DIR:-$HOME/Pictures/Wallpapers}"
mkdir -p "$dir"

offer() {
    local file="$1" choice
    choice="$(notify-send --wait -a wallpaper -A set="Set as wallpaper" \
        "New wallpaper" "$(basename "$file")")"
    [ "$choice" = "set" ] && "$HOME/.config/hypr/scripts/wallpaper-set.sh" "$file"
}

inotifywait -m -q -e close_write -e moved_to --format '%f' "$dir" | while read -r name; do
    case "${name,,}" in
        *.jpg|*.jpeg|*.png|*.webp|*.gif|*.bmp)
            offer "$dir/$name" &
            ;;
    esac
done
