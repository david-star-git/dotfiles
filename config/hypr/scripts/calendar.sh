#!/usr/bin/env bash
# calendar.sh [toggle|sync|quit]
# Clicking the clock opens the native calendar (src/calendar), which shows your
# Google calendars from secret iCal links (see config/macglass/calendar.conf).
# Falls back to the eww calendar popover when the binary is not built.

native="$HOME/.local/bin/macglass-calendar"

if [ -x "$native" ]; then
    # Only one popover at a time.
    eww close calendar closer >/dev/null 2>&1
    mkdir -p "$HOME/.cache/macglass"
    exec "$native" "${1:-toggle}" 2>>"$HOME/.cache/macglass/calendar.log"
fi

exec "$HOME/.config/eww/scripts/popover.sh" toggle calendar
