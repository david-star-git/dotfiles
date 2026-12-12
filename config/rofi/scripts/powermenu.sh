#!/usr/bin/env bash
# Super+Escape: power menu. A strip of glass tiles (wlogout), the hovered one grows.
# Keys: l lock, e log out, u sleep, s shut down, r restart (h hibernate when swap exists).
# Log out ends the session, and autologin brings you straight back to the lock screen.
# Falls back to a rofi list when wlogout is not installed.

if command -v wlogout >/dev/null 2>&1; then
    pkill -x wlogout && exit 0

    dir="$HOME/.config/wlogout"
    layout="$dir/layout"
    count=5
    if swapon --noheadings 2>/dev/null | grep -q . && [ -e "$dir/layout-hibernate" ]; then
        layout="$dir/layout-hibernate"
        count=6
    fi

    # Size the strip from the focused monitor: about 76% wide and 38% tall.
    read -r w h < <(hyprctl monitors -j 2>/dev/null \
        | jq -r '[.[] | select(.focused)][0] | "\((.width / .scale) | floor) \((.height / .scale) | floor)"' 2>/dev/null)
    w="${w:-1920}"
    h="${h:-1080}"
    case "$w$h" in *[!0-9]*|"") w=1920; h=1080 ;; esac

    exec wlogout -l "$layout" --css "$dir/style.css" -b "$count" \
        -L $((w * 12 / 100)) -R $((w * 12 / 100)) -T $((h * 31 / 100)) -B $((h * 31 / 100)) \
        -c 0 -r 0 --protocol layer-shell
fi

options=("Lock" "Sleep" "Log out" "Restart" "Shut down")

choice="$(printf '%s\n' "${options[@]}" | rofi -dmenu -i -no-default-config \
    -config "$HOME/.config/rofi/spotlight.rasi" -format i -mesg "Power" \
    -theme-str 'entry { placeholder: "Choose an action"; } listview { lines: 5; }')"
[ -n "$choice" ] || exit 0

case "${options[$choice]}" in
    "Lock")     pidof hyprlock >/dev/null || hyprlock ;;
    "Sleep")    systemctl suspend ;;
    "Log out")  loginctl terminate-session "${XDG_SESSION_ID:-self}" ;;
    "Restart")  systemctl reboot ;;
    "Shut down") systemctl poweroff ;;
esac
