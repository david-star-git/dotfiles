#!/usr/bin/env bash
# act.sh ACTION [ARGS]: everything the bar and Control Center can click.

prompt() { # prompt LABEL [-password]
    local pw=()
    [ "${2:-}" = "-password" ] && pw=(-password)
    rofi -dmenu -no-default-config -config "$HOME/.config/rofi/spotlight.rasi" "${pw[@]}" \
        -mesg "$1" -theme-str 'listview { lines: 0; } window { y-offset: 12%; }' </dev/null
}

wwan_modem() { mmcli -L 2>/dev/null | grep -o '/Modem/[0-9]*' | head -n1 | grep -o '[0-9]*$'; }

wwan_data() {
    local con="macglass-mobile" apn
    if nmcli -t -f TYPE,STATE con show --active | grep -q '^gsm:'; then
        nmcli con down id "$con" >/dev/null 2>&1 || nmcli -t -f NAME,TYPE con show --active | awk -F: '$2=="gsm"{print $1}' | xargs -r -I{} nmcli con down id {}
        return
    fi
    if ! nmcli -t -f NAME con show | grep -qx "$con"; then
        apn="$(prompt "Mobile data APN")"
        [ -n "$apn" ] || return 0
        nmcli con add type gsm ifname '*' con-name "$con" apn "$apn" connection.autoconnect no >/dev/null
    fi
    nmcli con up id "$con"
}

sim_unlock() {
    local m sim pin
    m="$(wwan_modem)"; [ -n "$m" ] || return 0
    sim="$(mmcli -m "$m" -K | awk -F' *: *' '$1=="modem.generic.sim"{print $2}' | grep -o '[0-9]*$')"
    pin="$(prompt "SIM PIN" -password)"
    [ -n "$pin" ] || return 0
    mmcli -i "$sim" --pin="$pin" >/dev/null 2>&1 \
        || notify-send -a network -u critical "SIM PIN rejected" "Check the PIN. Too many attempts will lock the card."
}

workspace() {
    local out
    out="$(hyprctl dispatch workspace "$1" 2>&1)"
    case "$out" in
        ok*) ;;
        *) hyprctl dispatch "hl.dsp.focus({ workspace = $1 })" >/dev/null 2>&1 ;;
    esac
}

action="${1:-}"
shift
case "$action" in
    ws)             workspace "$1" ;;
    wifi)
        if [ "$(nmcli radio wifi)" = "enabled" ]; then nmcli radio wifi off; else nmcli radio wifi on; fi ;;
    bluetooth)
        if bluetoothctl show | grep -q 'Powered: yes'; then bluetoothctl power off; else bluetoothctl power on; fi ;;
    airplane)
        if [ "$("$HOME/.config/eww/scripts/status.sh" airplane)" = "true" ]; then rfkill unblock all; else rfkill block all; fi ;;
    wwan)           wwan_data ;;
    sim-unlock)     sim_unlock ;;
    dnd)            makoctl mode -t do-not-disturb >/dev/null ;;
    night)
        mkdir -p "$HOME/.cache/hypr"
        if [ "$(cat "$HOME/.cache/hypr/nightlight" 2>/dev/null)" = "on" ]; then
            hyprctl hyprsunset identity >/dev/null && echo off > "$HOME/.cache/hypr/nightlight"
        else
            hyprctl hyprsunset temperature 3800 >/dev/null && echo on > "$HOME/.cache/hypr/nightlight"
        fi
        ;;
    profile)        powerprofilesctl set "$1" ;;
    limit)          sudo -n /usr/local/bin/macglass-charge-limit toggle || notify-send -a power "Charge limit" "Helper is not installed. Run scripts/doctor.sh." ;;
    volume)         wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ "$(awk -v v="$1" 'BEGIN { printf "%.2f", v / 100 }')" ;;
    mute)           wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle ;;
    mixer)          pactl set-sink-input-volume "$1" "${2%.*}%" ;;
    brightness)     brightnessctl -e4 -n2 set "${1%.*}%" >/dev/null ;;
    media)          playerctl "$1" ;;
    lock)           hyprlock ;;
    *) echo "unknown action: $action" >&2; exit 2 ;;
esac
