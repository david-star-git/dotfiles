#!/usr/bin/env bash
# files.sh [ARGS...]: Super+E. Opens a Files window (macglass-files stays
# resident, so this is instant). Uses the full path because the Hyprland
# session does not have ~/.local/bin on PATH, and logs to
# ~/.cache/macglass/files.log so a failure can be read.
native="$HOME/.local/bin/macglass-files"
mkdir -p "$HOME/.cache/macglass"
if [ ! -x "$native" ]; then
    notify-send "Files" "macglass-files is not installed (run ./install.sh native)" 2>/dev/null
    exit 1
fi
exec "$native" "$@" 2>>"$HOME/.cache/macglass/files.log"
