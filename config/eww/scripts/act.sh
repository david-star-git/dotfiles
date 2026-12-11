#!/usr/bin/env bash
# act.sh ACTION [ARGS]: everything the bar and Control Center can click.

prompt() { # prompt LABEL [-password]
    local pw=()
    [ "${2:-}" = "-password" ] && pw=(-password)
    rofi -dmenu -no-default-config -config "$HOME/.config/rofi/spotlight.rasi" "${pw[@]}" \
        -mesg "$1" -theme-str 'listview { lines: 0; } window { y-offset: 12%; }' </dev/null
}

wwan_modem() { mmcli -L 2>/dev/null | grep -o '/Modem/[0-9]*' | head -n1 | grep -o '[0-9]*$'; }

# wwan_data [on|off]: connect or disconnect mobile data. Unlocks the SIM first
# when it asks for a PIN.
wwan_data() {
    local con="macglass-mobile" apn want="${1:-}" active=0 m
    nmcli -t -f TYPE,STATE con show --active | grep -q '^gsm:' && active=1
    if [ -z "$want" ]; then
        if [ "$active" -eq 1 ]; then want=off; else want=on; fi
    fi
    if [ "$want" = "off" ]; then
        nmcli con down id "$con" >/dev/null 2>&1
        return
    fi
    m="$(wwan_modem)"
    if [ -n "$m" ] && mmcli -m "$m" -K 2>/dev/null | awk -F' *: *' '$1 == "modem.generic.unlock-required" { print $2 }' | grep -q 'sim-pin'; then
        sim_unlock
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

# ---- Control Panel actions: print a short message, exit non-zero on failure.
first_line() { head -n1 | cut -c1-140; }

wifi_connect() { # SSID [PASSWORD] [hidden]
    local ssid="$1" secret="${2:-}" hidden="${3:-}" out rc args=()
    [ "$hidden" = "hidden" ] && args=(hidden yes)
    if [ -z "$secret" ] && nmcli -t -f NAME con show | grep -qxF "$ssid"; then
        out="$(nmcli con up id "$ssid" 2>&1)"; rc=$?
    elif [ -n "$secret" ]; then
        out="$(nmcli dev wifi connect "$ssid" password "$secret" "${args[@]}" 2>&1)"; rc=$?
        # A failed first attempt leaves a broken profile behind. Remove it.
        [ "$rc" -ne 0 ] && nmcli con delete id "$ssid" >/dev/null 2>&1
    else
        out="$(nmcli dev wifi connect "$ssid" "${args[@]}" 2>&1)"; rc=$?
    fi
    if [ "$rc" -eq 0 ]; then echo "Connected to $ssid"; else echo "$out" | first_line; fi
    return "$rc"
}

wifi_disconnect() {
    local dev
    dev="$(nmcli -t -f DEVICE,TYPE dev | awk -F: '$2 == "wifi" { print $1; exit }')"
    [ -n "$dev" ] && nmcli dev disconnect "$dev" 2>&1 | first_line
}

bt_pair() { # MAC
    if timeout 30 bluetoothctl --agent NoInputNoOutput pair "$1" >/dev/null 2>&1; then
        bluetoothctl trust "$1" >/dev/null 2>&1
        bluetoothctl connect "$1" >/dev/null 2>&1
        echo "Paired"
    else
        echo "Pairing failed. Devices that show a passkey need bluetoothctl."
        return 1
    fi
}

mobile_apn() { # APN
    if nmcli -t -f NAME con show | grep -qx macglass-mobile; then
        nmcli con modify macglass-mobile gsm.apn "$1" 2>&1 | first_line
    else
        nmcli con add type gsm ifname '*' con-name macglass-mobile apn "$1" \
            connection.autoconnect no 2>&1 | first_line
    fi
}

sim_pin() { # PIN
    local m sim
    m="$(wwan_modem)"; [ -n "$m" ] || { echo "No modem"; return 1; }
    sim="$(mmcli -m "$m" -K | awk -F' *: *' '$1=="modem.generic.sim"{print $2}' | grep -o '[0-9]*$')"
    if mmcli -i "$sim" --pin="$1" >/dev/null 2>&1; then
        echo "SIM unlocked"
    else
        echo "PIN rejected. Too many attempts will lock the card."
        return 1
    fi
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
        t="${1:-}"
        [ -n "$t" ] || { [ "$(nmcli radio wifi)" = "enabled" ] && t=off || t=on; }
        nmcli radio wifi "$t" ;;
    bluetooth)
        t="${1:-}"
        [ -n "$t" ] || { bluetoothctl show | grep -q 'Powered: yes' && t=off || t=on; }
        bluetoothctl power "$t" ;;
    airplane)
        t="${1:-}"
        [ -n "$t" ] || { [ "$("$HOME/.config/eww/scripts/status.sh" airplane)" = "true" ] && t=off || t=on; }
        if [ "$t" = "on" ]; then rfkill block all; else rfkill unblock all; fi ;;
    wwan)           wwan_data "${1:-}" ;;
    wifi-scan)      nmcli dev wifi rescan >/dev/null 2>&1 ;;
    wifi-connect)   wifi_connect "$@" ;;
    wifi-forget)    nmcli con delete id "$1" 2>&1 | first_line ;;
    wifi-disconnect) wifi_disconnect ;;
    bt-connect)     bluetoothctl connect "$1" 2>&1 | tail -n1 | cut -c1-140; bluetoothctl info "$1" | grep -q 'Connected: yes' ;;
    bt-disconnect)  bluetoothctl disconnect "$1" >/dev/null 2>&1 ;;
    bt-forget)      bluetoothctl remove "$1" >/dev/null 2>&1 ;;
    bt-scan)        bluetoothctl --timeout 8 scan on >/dev/null 2>&1 ;;
    bt-pair)        bt_pair "$1" ;;
    mobile-apn)     mobile_apn "$1" ;;
    sim-pin)        sim_pin "$1" ;;
    sim-unlock)     sim_unlock ;;
    dnd)
        t="${1:-}"
        [ -n "$t" ] || { makoctl mode | grep -q do-not-disturb && t=off || t=on; }
        if [ "$t" = "on" ]; then makoctl mode -a do-not-disturb >/dev/null; else makoctl mode -r do-not-disturb >/dev/null; fi ;;
    night)
        t="${1:-}"
        [ -n "$t" ] || { [ "$(cat "$HOME/.cache/hypr/nightlight" 2>/dev/null)" = "on" ] && t=off || t=on; }
        mkdir -p "$HOME/.cache/hypr"
        if [ "$t" = "on" ]; then
            hyprctl hyprsunset temperature 3800 >/dev/null && echo on > "$HOME/.cache/hypr/nightlight"
        else
            hyprctl hyprsunset identity >/dev/null && echo off > "$HOME/.cache/hypr/nightlight"
        fi ;;
    profile)
        powerprofilesctl set "$1" ;;
    limit)
        sudo -n /usr/local/bin/macglass-charge-limit toggle \
            || notify-send -a power "Charge limit" "Helper is not installed. Run scripts/doctor.sh." ;;
    volume)         wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ "$(awk -v v="$1" 'BEGIN { printf "%.2f", v / 100 }')" ;;
    mute)           wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle ;;
    mixer)          pactl set-sink-input-volume "$1" "${2%.*}%" ;;
    brightness)     brightnessctl -e4 -n2 set "${1%.*}%" >/dev/null ;;
    media)          playerctl "$1" ;;
    lock)           hyprlock ;;
    *) echo "unknown action: $action" >&2; exit 2 ;;
esac
