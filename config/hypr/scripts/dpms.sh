#!/usr/bin/env bash
# dpms.sh on|off : screen power through hyprctl, tolerant of dispatcher syntax
# changes between the hyprlang and Lua configs.
state="${1:?usage: dpms.sh on|off}"
out="$(hyprctl dispatch dpms "$state" 2>&1)"
case "$out" in
    ok*) ;;
    *) hyprctl dispatch "hl.dsp.dpms({ action = \"$state\" })" >/dev/null 2>&1 ;;
esac
