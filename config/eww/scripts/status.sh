#!/usr/bin/env bash
# status.sh battery|wwan|wifi|bluetooth|power|dnd|night|airplane|limit|usage|mixer|brightness
#           volume|media|wifilist|btlist
# Prints one JSON value (or plain number). Used by the eww bar and by the
# Control Panel (src/control_panel).

# Wrap slow system tools in a timeout: a hung daemon must never stall a poll.
for _c in nmcli bluetoothctl mmcli powerprofilesctl makoctl rfkill brightnessctl pactl wpctl vnstat playerctl; do
    eval "$_c() { timeout 3 \"\$(type -P $_c)\" \"\$@\"; }"
done
unset _c

battery() {
    local now=0 full=0 power=0 charging=false plugged=false list="[]" b st n f p idx=0
    for b in /sys/class/power_supply/BAT*; do
        [ -r "$b/status" ] || continue
        st="$(cat "$b/status")"
        n="$(cat "$b/energy_now" 2>/dev/null || cat "$b/charge_now" 2>/dev/null || echo 0)"
        f="$(cat "$b/energy_full" 2>/dev/null || cat "$b/charge_full" 2>/dev/null || echo 0)"
        p="$(cat "$b/power_now" 2>/dev/null || cat "$b/current_now" 2>/dev/null || echo 0)"
        now=$((now + n)); full=$((full + f)); power=$((power + p))
        [ "$st" = "Charging" ] && charging=true
        idx=$((idx + 1))
        list="$(jq -c --arg name "Battery $idx" \
            --argjson pct "$(cat "$b/capacity" 2>/dev/null || echo 0)" --arg st "$st" \
            '. + [{name:$name, pct:$pct, status:$st}]' <<<"$list")"
    done
    for b in /sys/class/power_supply/*/online; do
        [ "$(cat "${b%/online}/type" 2>/dev/null)" = "Mains" ] && [ "$(cat "$b")" = "1" ] && plugged=true
    done
    local pct=0 eta="" icon
    [ "$full" -gt 0 ] && pct=$((now * 100 / full))
    if ! $plugged && [ "$power" -gt 0 ]; then
        local mins=$((now * 60 / power))
        eta="$((mins / 60))h $((mins % 60))m left"
    elif $charging && [ "$power" -gt 0 ]; then
        local mins=$(((full - now) * 60 / power))
        eta="$((mins / 60))h $((mins % 60))m to full"
    fi
    if $charging; then icon="󰂄"; else icon="󰁹"; fi
    jq -cn --argjson pct "$pct" --argjson ch "$charging" --argjson pl "$plugged" \
        --arg eta "$eta" --arg icon "$icon" --argjson list "$list" \
        '{pct:$pct, charging:$ch, plugged:$pl, eta:$eta, icon:$icon, bats:$list}'
}

modem_id() {
    mmcli -L 2>/dev/null | grep -o '/Modem/[0-9]*' | head -n1 | grep -o '[0-9]*$'
}

wwan() {
    command -v mmcli >/dev/null 2>&1 || { echo '{"present":false}'; return; }
    local m info
    m="$(modem_id)"
    [ -n "$m" ] || { echo '{"present":false}'; return; }
    info="$(mmcli -m "$m" -K 2>/dev/null)"
    get() { awk -F' *: *' -v k="$1" '$1 == k { print $2; exit }' <<<"$info"; }
    local state carrier q lock tech data=false
    state="$(get modem.generic.state)"
    carrier="$(get modem.3gpp.operator-name)"
    q="$(get modem.generic.signal-quality.value)"
    lock="$(get modem.generic.unlock-required)"
    tech="$(get 'modem.generic.access-technologies.value[1]')"
    nmcli -t -f TYPE,STATE con show --active 2>/dev/null | grep -q '^gsm:' && data=true
    local profile=false apn=""
    if nmcli -t -f NAME con show 2>/dev/null | grep -qx macglass-mobile; then
        profile=true
        apn="$(nmcli -g gsm.apn con show macglass-mobile 2>/dev/null)"
    fi
    case "$tech" in lte) tech=LTE ;; umts|hspa|hspa-plus) tech=3G ;; gsm|gprs|edge) tech=2G ;; 5gnr) tech=5G ;; esac
    [ "$carrier" = "--" ] && carrier=""
    jq -cn --arg state "$state" --arg carrier "$carrier" --arg tech "$tech" --arg lock "$lock" \
        --argjson q "${q:-0}" --argjson data "$data" --argjson profile "$profile" --arg apn "$apn" \
        '{present:true, state:$state, carrier:$carrier, tech:$tech, quality:$q, locked:($lock != "--" and $lock != ""), data:$data,
          profile:$profile, apn:$apn,
          registered:($state == "registered" or $state == "connected" or $state == "connecting")}'
}

wifi() {
    local enabled=false ssid="" signal=0 line icon
    [ "$(nmcli radio wifi 2>/dev/null)" = "enabled" ] && enabled=true
    if $enabled; then
        line="$(nmcli -t -f ACTIVE,SSID,SIGNAL dev wifi 2>/dev/null | grep '^yes:' | head -n1)"
        if [ -n "$line" ]; then
            ssid="$(cut -d: -f2- <<<"$line" | sed 's/:[0-9]*$//')"
            signal="$(awk -F: '{ print $NF }' <<<"$line")"
        fi
    fi
    if $enabled; then icon="󰖩"; else icon="󰖪"; fi
    jq -cn --argjson e "$enabled" --arg ssid "$ssid" --argjson s "${signal:-0}" --arg icon "$icon" \
        '{enabled:$e, connected:($ssid != ""), ssid:$ssid, signal:$s, icon:$icon}'
}

bluetooth() {
    local on=false dev=""
    bluetoothctl show 2>/dev/null | grep -q 'Powered: yes' && on=true
    $on && dev="$(bluetoothctl devices Connected 2>/dev/null | head -n1 | cut -d' ' -f3-)"
    jq -cn --argjson on "$on" --arg dev "$dev" '{on:$on, device:$dev}'
}

power() { powerprofilesctl get 2>/dev/null || echo balanced; }

dnd() { makoctl mode 2>/dev/null | grep -q do-not-disturb && echo true || echo false; }

night() { [ "$(cat "$HOME/.cache/hypr/nightlight" 2>/dev/null)" = "on" ] && echo true || echo false; }

airplane() {
    local total blocked
    total="$(rfkill -n 2>/dev/null | wc -l)"
    blocked="$(rfkill -n -o SOFT 2>/dev/null | grep -c '^blocked')"
    [ "$total" -gt 0 ] && [ "$blocked" -eq "$total" ] && echo true || echo false
}

limit() {
    local v
    v="$(cat /sys/class/power_supply/BAT0/charge_control_end_threshold 2>/dev/null)"
    if [ -z "$v" ]; then
        echo '{"supported":false,"limit":100,"on":false}'
    else
        jq -cn --argjson v "$v" '{supported:true, limit:$v, on:($v < 100)}'
    fi
}

usage() {
    command -v vnstat >/dev/null 2>&1 || { echo '{"text":""}'; return; }
    local iface
    iface=""
    for n in /sys/class/net/ww*; do
        [ -e "$n" ] && { iface="${n##*/}"; break; }
    done
    [ -n "$iface" ] || { echo '{"text":""}'; return; }
    vnstat --json m -i "$iface" 2>/dev/null | jq -c '
        def h: . as $b | if $b > 1073741824 then "\(($b / 1073741824 * 10 | floor) / 10) GB"
                         else "\(($b / 1048576) | floor) MB" end;
        (.interfaces[0].traffic.months // []) | last // {rx:0, tx:0}
        | { text: "\((.rx + .tx) | h) this month" }' 2>/dev/null || echo '{"text":""}'
}

mixer() {
    pactl -f json list sink-inputs 2>/dev/null | jq -c '
        [ .[] | { id: .index,
                  name: (.properties["application.name"] // .properties["media.name"] // "App"),
                  vol: ((.volume | to_entries | .[0].value.value_percent // "0%") | rtrimstr("%") | tonumber) } ]' \
        || echo '[]'
}

# act.sh and osd.sh set brightness on a perceptual curve (brightnessctl -e4), so
# the raw level has to be mapped back or the slider lands in the wrong place.
brightness() {
    brightnessctl -m 2>/dev/null | awk -F, '$5 > 0 { v = int(100 * ($3 / $5) ^ 0.25 + 0.5); if (v > 100) v = 100; print v }'
}

volume() {
    local out vol muted=false
    out="$(wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null)"
    vol="$(awk '{ printf "%d", $2 * 100 + 0.5 }' <<<"$out")"
    grep -q MUTED <<<"$out" && muted=true
    jq -cn --argjson v "${vol:-0}" --argjson m "$muted" '{vol:$v, muted:$m}'
}

media() {
    local line status artist title art
    line="$(playerctl metadata --format '{{status}}|{{artist}}|{{title}}|{{mpris:artUrl}}' 2>/dev/null | head -n1)"
    IFS='|' read -r status artist title art <<<"$line"
    art="${art#file://}"
    case "$art" in http*) art="" ;; esac
    jq -cn --arg s "$status" --arg a "$artist" --arg t "$title" --arg r "$art" \
        '{active: ($s != ""), status: $s, artist: $a, title: $t, art: $r}'
}

# Visible Wi-Fi networks, one entry per SSID, active first, then by signal.
wifilist() {
    local saved
    saved="$(nmcli -t -f TYPE,NAME con show 2>/dev/null | sed -n 's/^802-11-wireless://p')"
    nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY dev wifi list 2>/dev/null \
        | sed 's/\\:/\x01/g' \
        | awk -F: '$2 != "" { print $1 "\t" $2 "\t" $3 "\t" $4 }' \
        | sed 's/\x01/:/g' \
        | jq -Rcs --arg saved "$saved" '
            ($saved | split("\n")) as $s
            | split("\n") | map(select(length > 0) | split("\t"))
            | map({ ssid: .[1],
                    signal: ((.[2] | tonumber?) // 0),
                    secure: ((.[3] // "") | (. != "" and . != "--")),
                    active: (.[0] == "*"),
                    saved: (.[1] as $n | any($s[]; . == $n)) })
            | group_by(.ssid) | map(sort_by(-.signal) | .[0])
            | sort_by([(.active | not), -.signal])'
}

# Known Bluetooth devices, connected first, then paired, then nearby.
btlist() {
    local mac name info p c
    bluetoothctl devices 2>/dev/null | while read -r _ mac name; do
        [ -n "$mac" ] || continue
        info="$(bluetoothctl info "$mac" 2>/dev/null)"
        p=no; c=no
        grep -q 'Paired: yes' <<<"$info" && p=yes
        grep -q 'Connected: yes' <<<"$info" && c=yes
        printf '%s\t%s\t%s\t%s\n' "$mac" "$name" "$p" "$c"
    done | jq -Rcs '
        split("\n") | map(select(length > 0) | split("\t"))
        | map({ mac: .[0], name: .[1], paired: (.[2] == "yes"), connected: (.[3] == "yes") })
        | sort_by([(.connected | not), (.paired | not), .name])'
}

case "${1:-}" in
    battery|wwan|wifi|bluetooth|power|dnd|night|airplane|limit|usage|mixer|brightness|volume|media|wifilist|btlist) "$1" ;;
    *) echo "usage: status.sh battery|wwan|wifi|bluetooth|power|dnd|night|airplane|limit|usage|mixer|brightness|volume|media|wifilist|btlist" >&2; exit 2 ;;
esac
