#!/usr/bin/env bash
# spotlight.sh [clipboard]
# Super+D / Super+Space: search apps and files. Tab cycles to clipboard history
# (and the calculator when the rofi-calc plugin is installed).
# Super+V opens clipboard history directly. Pressing the key again closes it.

# The native Spotlight (src/spotlight) is a resident process: running it again
# toggles it. The rofi version below is the fallback when it is not built.
native="$HOME/.local/bin/macglass-spotlight"
if [ -x "$native" ]; then
    mkdir -p "$HOME/.cache/macglass"
    exec "$native" "${1:-toggle}" 2>>"$HOME/.cache/macglass/spotlight.log"
fi

pkill -x rofi && exit 0

theme="$HOME/.config/rofi/spotlight.rasi"
scripts="$HOME/.config/rofi/scripts"
clip="clip:$scripts/clip-mode.sh"
files="files:$scripts/files-mode.sh"

if [ "${1:-}" = "clipboard" ]; then
    exec rofi -show clip -modes "$clip" -no-default-config -config "$theme"
fi

modes="combi,$clip,$files"
extra=()
if [ -e /usr/lib/rofi/calc.so ]; then
    modes="$modes,calc"
    extra=(-no-show-match -no-sort -calc-command "echo -n '{result}' | wl-copy")
fi

exec rofi -show combi -modes "$modes" -combi-modes "drun,files" \
    -no-default-config -config "$theme" "${extra[@]}"
