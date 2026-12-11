#!/usr/bin/env bash
# toggle.sh KEY on|off
# Runs after the Control Center tile has already flipped itself (optimistic
# update). Does the real work in the background, then syncs the tile with the
# actual state and drops the override.

key="$1"
target="${2:-}"
scripts="$HOME/.config/eww/scripts"

"$scripts/act.sh" "$key" "$target"

case "$key" in
    wifi|bluetooth|wwan|airplane|dnd|night)
        eww update "$key=$("$scripts/status.sh" "$key")" ;;
esac
eww update "o_${key}="
