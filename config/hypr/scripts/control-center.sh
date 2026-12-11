#!/usr/bin/env bash
# control-center.sh [wifi|bluetooth|mobile]
# Toggle the Control Center. Uses the native panel (src/control_panel) and falls
# back to the eww popover when the panel has not been built.

native="$HOME/.local/bin/macglass-control-panel"

if [ -x "$native" ]; then
    # Only one popover at a time.
    eww close calendar closer >/dev/null 2>&1
    mkdir -p "$HOME/.cache/macglass"
    exec "$native" "${1:-toggle}" 2>>"$HOME/.cache/macglass/control-panel.log"
fi

exec "$HOME/.config/eww/scripts/popover.sh" toggle control-center
