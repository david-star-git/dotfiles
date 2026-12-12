#!/usr/bin/env bash
# wallpaper-set.sh IMAGE      set a wallpaper with a smooth transition
# wallpaper-set.sh --restore  set the last wallpaper, or the first image found
# wallpaper-set.sh --random   pick any image from the folder
# wallpaper-set.sh --lock     only refresh the lockscreen copy (no daemon needed)
#
# Images live in ~/Pictures/Wallpapers (override with WALLPAPER_DIR).

dir="${WALLPAPER_DIR:-$HOME/Pictures/Wallpapers}"
state="$HOME/.cache/hypr/wallpaper"
mkdir -p "$(dirname "$state")" "$dir"

list_images() {
    find "$dir" -maxdepth 1 -type f \( -iname '*.jpg' -o -iname '*.jpeg' -o -iname '*.png' \
        -o -iname '*.webp' -o -iname '*.gif' -o -iname '*.bmp' \) | sort
}

wait_for_daemon() {
    for _ in $(seq 1 50); do
        awww query >/dev/null 2>&1 && return 0
        sleep 0.1
    done
    return 1
}

# hyprlock reads a fixed path, so keep a PNG copy of the current wallpaper there.
lock_image="$HOME/.cache/hypr/lock-wallpaper.png"
make_lock_image() {
    local src="$1"
    if command -v magick >/dev/null 2>&1; then
        magick "${src}[0]" -resize '1920x1080^' -gravity center -extent 1920x1080 "$lock_image" 2>/dev/null && return 0
    fi
    cp -f "$src" "$lock_image"
}

set_image() {
    local retheme=1
    [ "${2:-}" = "--no-accent" ] && retheme=0
    wait_for_daemon || { echo "awww daemon is not running" >&2; exit 1; }
    printf '%s\n' "$1" > "$state"
    # The transition starts first; nothing heavy may delay or compete with it.
    awww img "$1" \
        --transition-type grow \
        --transition-pos center \
        --transition-duration 0.7 \
        --transition-fps 60 \
        --transition-bezier .25,.1,.25,1
    # Lock screen copy: detached and at low priority.
    setsid -f nice -n 19 "$0" --lock >/dev/null 2>&1
    # Recolor the system once the transition is over (the bar reload and the
    # panel restarts would otherwise make it stutter).
    if [ "$retheme" = 1 ] && [ -x "$HOME/.config/hypr/scripts/accent.sh" ]; then
        setsid -f sh -c 'sleep 0.9; exec nice -n 10 "$1" "$2"' _ \
            "$HOME/.config/hypr/scripts/accent.sh" "$1" >/dev/null 2>&1
    fi
}

case "${1:-}" in
    --restore)
        img=""
        [ -r "$state" ] && img="$(cat "$state")"
        [ -f "$img" ] || img="$(list_images | head -n1)"
        [ -n "$img" ] || { echo "no images in $dir" >&2; exit 1; }
        # Re-theme on restore only when no accent has been computed yet.
        if [ -e "${XDG_STATE_HOME:-$HOME/.local/state}/macglass/accent" ] \
            && [ -e "$HOME/.config/macglass/startpage/bg.jpg" ]; then
            set_image "$img" --no-accent
        else
            set_image "$img"
        fi
        ;;
    --lock)
        img=""
        [ -r "$state" ] && img="$(cat "$state")"
        [ -f "$img" ] || img="$(list_images | head -n1)"
        [ -n "$img" ] && make_lock_image "$img"
        ;;
    --random)
        img="$(list_images | shuf -n1)"
        [ -n "$img" ] || { echo "no images in $dir" >&2; exit 1; }
        set_image "$img"
        ;;
    "")
        echo "usage: wallpaper-set.sh IMAGE | --restore | --random" >&2
        exit 2
        ;;
    *)
        [ -f "$1" ] || { echo "not a file: $1" >&2; exit 1; }
        set_image "$1"
        ;;
esac
