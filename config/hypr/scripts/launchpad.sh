#!/usr/bin/env bash
# Super+A: full-screen icon grid of installed apps. Press again to close.
pkill -x rofi && exit 0
exec rofi -show drun -no-default-config -config "$HOME/.config/rofi/launchpad.rasi"
