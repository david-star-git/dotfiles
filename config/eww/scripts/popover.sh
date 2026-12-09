#!/usr/bin/env bash
# popover.sh toggle control-center|calendar
# popover.sh close
# Opens a popover with a transparent full-screen "closer" under it, so a click
# anywhere else dismisses it. Pollers in the Control Center only run while it
# is open (cc_open).

popovers="control-center calendar"

close_all() {
    # shellcheck disable=SC2086
    eww close $popovers closer >/dev/null 2>&1
    eww update cc_open=false >/dev/null 2>&1
}

case "${1:-}" in
    close) close_all ;;
    toggle)
        name="$2"
        if eww active-windows 2>/dev/null | grep -q "^$name:"; then
            close_all
        else
            close_all
            eww open closer
            [ "$name" = "control-center" ] && eww update cc_open=true
            eww open "$name"
        fi
        ;;
    *) echo "usage: popover.sh toggle NAME | close" >&2; exit 2 ;;
esac
