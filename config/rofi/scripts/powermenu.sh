#!/usr/bin/env bash
# Super+Escape: power menu in the Spotlight style.
# Log out ends the session, and autologin brings you straight back to the lock screen.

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
