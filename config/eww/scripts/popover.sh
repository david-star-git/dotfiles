#!/usr/bin/env bash
# popover.sh toggle control-center|calendar
# popover.sh close
# Opens a popover with a transparent full-screen "closer" under it, so a click
# anywhere else dismisses it. Pollers in the Control Center only run while it
# is open (cc_open). If the eww daemon stops answering, it is restarted so the
# button never goes dead.

popovers="control-center calendar"
scripts="$HOME/.config/eww/scripts"

alive() { timeout 1.5 eww ping >/dev/null 2>&1; }

close_all() {
    # shellcheck disable=SC2086
    timeout 3 eww close $popovers closer >/dev/null 2>&1
    timeout 2 eww update cc_open=false >/dev/null 2>&1
}

case "${1:-}" in
    close)
        close_all ;;
    toggle)
        name="$2"
        if ! alive; then
            "$scripts/bar-restart.sh"
        fi
        if timeout 2 eww active-windows 2>/dev/null | grep -q "^$name:"; then
            close_all
        else
            close_all
            timeout 3 eww open closer
            [ "$name" = "control-center" ] && timeout 2 eww update cc_open=true
            timeout 3 eww open "$name"
        fi
        ;;
    *) echo "usage: popover.sh toggle NAME | close" >&2; exit 2 ;;
esac
