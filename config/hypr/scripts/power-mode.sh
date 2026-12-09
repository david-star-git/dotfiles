#!/usr/bin/env bash
# power-mode.sh [--watch]
#
# Writes "ac" or "battery" to ~/.cache/hypr/power-mode and reloads Hyprland
# when the value changes. hyprland.lua reads that file to pick blur passes,
# blur size and shadow range.
#
#   (no argument)  apply once
#   --watch        apply now, then again on every power-supply event

state_dir="$HOME/.cache/hypr"
state_file="$state_dir/power-mode"
mkdir -p "$state_dir"

on_ac() {
    local type_file dir
    for type_file in /sys/class/power_supply/*/type; do
        [ -r "$type_file" ] || continue
        dir="${type_file%/type}"
        if [ "$(cat "$type_file")" = "Mains" ] && [ "$(cat "$dir/online" 2>/dev/null)" = "1" ]; then
            return 0
        fi
    done
    return 1
}

apply() {
    local new="battery" old=""
    on_ac && new="ac"
    [ -r "$state_file" ] && old="$(cat "$state_file")"
    [ "$new" = "$old" ] && return 0
    printf '%s\n' "$new" > "$state_file"
    hyprctl reload >/dev/null 2>&1
}

apply
if [ "${1:-}" = "--watch" ]; then
    udevadm monitor --udev --subsystem-match=power_supply 2>/dev/null | while read -r _; do
        sleep 1
        apply
    done
fi
