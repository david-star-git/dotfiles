#!/usr/bin/env bash
# menus.sh wifi|bluetooth|mobile
# rofi-driven pickers and text prompts for the Control Center. Text input goes
# through rofi because layer-shell text fields are unreliable on Hyprland.
# Everything is plain nmcli / bluetoothctl / mmcli underneath.

theme="$HOME/.config/rofi/spotlight.rasi"

# menu PLACEHOLDER [-password]  (reads items on stdin, prints the chosen index,
# or the typed text when -password / "text" mode is used)
pick() { # pick PLACEHOLDER MESSAGE  -> prints chosen index, empty on cancel
    rofi -dmenu -i -no-default-config -config "$theme" -format i \
        -mesg "$2" -theme-str "entry { placeholder: \"$1\"; }" -theme-str 'window { y-offset: 12%; }'
}

ask() { # ask PLACEHOLDER MESSAGE [password]  -> prints typed text
    local pw=()
    [ "${3:-}" = "password" ] && pw=(-password)
    rofi -dmenu -no-default-config -config "$theme" "${pw[@]}" \
        -mesg "$2" -theme-str "entry { placeholder: \"$1\"; }" \
        -theme-str 'listview { lines: 0; } window { y-offset: 12%; }' </dev/null
}

note() { notify-send -a network "$1" "${2:-}"; }

"$HOME/.config/eww/scripts/popover.sh" close

# ------------------------------------------------------------------- Wi-Fi
wifi_menu() {
    if [ "$(nmcli radio wifi)" != "enabled" ]; then
        nmcli radio wifi on
        sleep 1
    fi
    nmcli dev wifi rescan >/dev/null 2>&1
    sleep 1

    local ssids=() secs=() labels=() actions=() line inuse ssid sig sec
    local sep=$'\x01'
    while IFS= read -r line; do
        line="${line//\\:/$sep}"
        IFS=: read -r inuse ssid sig sec <<<"$line"
        ssid="${ssid//$sep/:}"
        [ -n "$ssid" ] || continue
        # keep only the strongest entry per SSID (nmcli sorts by signal)
        local dup=0 s
        for s in "${ssids[@]}"; do [ "$s" = "$ssid" ] && dup=1 && break; done
        [ "$dup" -eq 1 ] && continue
        ssids+=("$ssid")
        secs+=("$sec")
        local mark="  " lock=""
        [ "$inuse" = "*" ] && mark="* "
        [ -n "$sec" ] && [ "$sec" != "--" ] && lock="  (secured)"
        labels+=("${mark}${ssid}   ${sig}%${lock}")
        actions+=("net")
    done < <(nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY dev wifi list 2>/dev/null)

    local items=("Hidden network..." "Forget a saved network..." "Disconnect")
    local item_actions=("hidden" "forget" "disconnect")
    local i total=$(( ${#labels[@]} ))
    local list=()
    for ((i = 0; i < total; i++)); do list+=("${labels[$i]}"); done
    list+=("${items[@]}")

    local choice
    choice="$(printf '%s\n' "${list[@]}" | pick "Wi-Fi networks" "Choose a network")"
    [ -n "$choice" ] || return 0

    if [ "$choice" -ge "$total" ]; then
        case "${item_actions[$((choice - total))]}" in
            hidden)
                local h pw
                h="$(ask "Network name (SSID)" "Hidden network")"; [ -n "$h" ] || return 0
                pw="$(ask "Password (leave empty if open)" "Password for $h" password)"
                wifi_connect "$h" "$pw" hidden
                ;;
            forget)
                local saved
                saved="$(nmcli -t -f NAME,TYPE con show | awk -F: '$2 == "802-11-wireless" { print $1 }')"
                [ -n "$saved" ] || { note "No saved networks"; return 0; }
                local n
                n="$(printf '%s\n' "$saved" | pick "Forget" "Choose a network to forget")"
                [ -n "$n" ] || return 0
                local name
                name="$(printf '%s\n' "$saved" | sed -n "$((n + 1))p")"
                nmcli con delete id "$name" >/dev/null && note "Forgot $name"
                ;;
            disconnect)
                local dev
                dev="$(nmcli -t -f DEVICE,TYPE dev | awk -F: '$2 == "wifi" { print $1; exit }')"
                [ -n "$dev" ] && nmcli dev disconnect "$dev" >/dev/null
                ;;
        esac
        return 0
    fi

    local ssid_sel="${ssids[$choice]}" sec_sel="${secs[$choice]}"
    if nmcli -t -f NAME con show | grep -qxF "$ssid_sel"; then
        wifi_connect "$ssid_sel" "" known
    elif [ -z "$sec_sel" ] || [ "$sec_sel" = "--" ]; then
        wifi_connect "$ssid_sel" "" open
    else
        local pw
        pw="$(ask "Password" "Password for $ssid_sel" password)"
        [ -n "$pw" ] || return 0
        wifi_connect "$ssid_sel" "$pw" new
    fi
}

wifi_connect() { # ssid password kind
    local ssid="$1" pw="$2" kind="$3" out rc
    note "Connecting to $ssid"
    case "$kind" in
        known)  out="$(nmcli con up id "$ssid" 2>&1)" ;;
        hidden) if [ -n "$pw" ]; then
                    out="$(nmcli dev wifi connect "$ssid" password "$pw" hidden yes 2>&1)"
                else
                    out="$(nmcli dev wifi connect "$ssid" hidden yes 2>&1)"
                fi ;;
        open)   out="$(nmcli dev wifi connect "$ssid" 2>&1)" ;;
        new)    out="$(nmcli dev wifi connect "$ssid" password "$pw" 2>&1)" ;;
    esac
    rc=$?
    if [ "$rc" -eq 0 ]; then
        note "Connected to $ssid"
    else
        # A failed new connection leaves a broken profile behind, remove it.
        [ "$kind" = "new" ] && nmcli con delete id "$ssid" >/dev/null 2>&1
        note "Could not connect to $ssid" "${out:0:140}"
    fi
}

# --------------------------------------------------------------- Bluetooth
bt_menu() {
    bluetoothctl show 2>/dev/null | grep -q 'Powered: yes' || bluetoothctl power on >/dev/null
    local macs=() labels=() mac name connected
    while read -r _ mac name; do
        [ -n "$mac" ] || continue
        connected="  "
        bluetoothctl info "$mac" 2>/dev/null | grep -q 'Connected: yes' && connected="* "
        macs+=("$mac"); labels+=("${connected}${name}")
    done < <(bluetoothctl devices Paired 2>/dev/null)

    local total=${#macs[@]} list=("${labels[@]}")
    list+=("Pair a new device..." "Advanced (terminal)")
    local choice
    choice="$(printf '%s\n' "${list[@]}" | pick "Bluetooth devices" "Choose a device")"
    [ -n "$choice" ] || return 0

    if [ "$choice" -lt "$total" ]; then
        mac="${macs[$choice]}"
        if bluetoothctl info "$mac" 2>/dev/null | grep -q 'Connected: yes'; then
            bluetoothctl disconnect "$mac" >/dev/null && note "Disconnected" "${labels[$choice]#??}"
        else
            if bluetoothctl connect "$mac" >/dev/null; then
                note "Connected" "${labels[$choice]#??}"
            else
                note "Could not connect" "${labels[$choice]#??}"
            fi
        fi
    elif [ "$choice" -eq "$total" ]; then
        note "Scanning for devices" "Put the device in pairing mode"
        bluetoothctl --timeout 10 scan on >/dev/null 2>&1
        local nmacs=() nlabels=() paired
        paired="$(bluetoothctl devices Paired 2>/dev/null | awk '{ print $2 }')"
        while read -r _ mac name; do
            grep -qxF "$mac" <<<"$paired" && continue
            # skip unnamed devices (name equals the address with dashes)
            [ "${name//-/:}" = "$mac" ] && continue
            nmacs+=("$mac"); nlabels+=("$name")
        done < <(bluetoothctl devices 2>/dev/null)
        [ "${#nmacs[@]}" -gt 0 ] || { note "No new devices found"; return 0; }
        local n
        n="$(printf '%s\n' "${nlabels[@]}" | pick "New devices" "Choose a device to pair")"
        [ -n "$n" ] || return 0
        mac="${nmacs[$n]}"
        if timeout 30 bluetoothctl --agent NoInputNoOutput pair "$mac" >/dev/null 2>&1; then
            bluetoothctl trust "$mac" >/dev/null
            bluetoothctl connect "$mac" >/dev/null
            note "Paired" "${nlabels[$n]}"
        else
            note "Pairing failed" "Devices that show a passkey need Advanced (terminal)."
        fi
    else
        kitty --class floating-term -e bluetoothctl
    fi
}

# ------------------------------------------------------------------ Mobile
mobile_menu() {
    local m locked=""
    m="$(mmcli -L 2>/dev/null | grep -o '/Modem/[0-9]*' | head -n1 | grep -o '[0-9]*$')"
    [ -n "$m" ] || { note "No mobile modem found"; return 0; }
    mmcli -m "$m" -K | awk -F' *: *' '$1 == "modem.generic.unlock-required" { print $2 }' | grep -q 'sim-pin' && locked=1

    local list=("Turn data on or off" "Set APN...")
    [ -n "$locked" ] && list=("Enter SIM PIN..." "${list[@]}")
    local choice
    choice="$(printf '%s\n' "${list[@]}" | pick "Mobile data" "Choose an action")"
    [ -n "$choice" ] || return 0
    case "${list[$choice]}" in
        "Enter SIM PIN...") "$HOME/.config/eww/scripts/act.sh" sim-unlock ;;
        "Turn data on or off") "$HOME/.config/eww/scripts/act.sh" wwan ;;
        "Set APN...")
            local apn
            apn="$(ask "APN" "Mobile data APN")"; [ -n "$apn" ] || return 0
            if nmcli -t -f NAME con show | grep -qx macglass-mobile; then
                nmcli con modify macglass-mobile gsm.apn "$apn" && note "APN saved" "$apn"
            else
                nmcli con add type gsm ifname '*' con-name macglass-mobile apn "$apn" \
                    connection.autoconnect no >/dev/null && note "APN saved" "$apn"
            fi
            ;;
    esac
}

case "${1:-}" in
    wifi) wifi_menu ;;
    bluetooth) bt_menu ;;
    mobile) mobile_menu ;;
    *) echo "usage: menus.sh wifi|bluetooth|mobile" >&2; exit 2 ;;
esac
