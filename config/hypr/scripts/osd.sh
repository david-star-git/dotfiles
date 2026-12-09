#!/usr/bin/env bash
# osd.sh volume up|down|mute   osd.sh mic mute   osd.sh brightness up|down
# Shows a progress pill through mako, replacing the previous one in place.

sink="@DEFAULT_AUDIO_SINK@"
source_="@DEFAULT_AUDIO_SOURCE@"

show() { # title percent
    notify-send -a osd -t 1200 \
        -h string:x-canonical-private-synchronous:osd \
        -h "int:value:$2" "$1"
}

volume_percent() {
    wpctl get-volume "$1" | awk '{ printf "%d", $2 * 100 + 0.5 }'
}

is_muted() {
    wpctl get-volume "$1" | grep -q MUTED
}

case "$1 $2" in
    "volume up")   wpctl set-volume -l 1.25 "$sink" 5%+ ;;
    "volume down") wpctl set-volume "$sink" 5%- ;;
    "volume mute") wpctl set-mute "$sink" toggle ;;
    "mic mute")
        wpctl set-mute "$source_" toggle
        if is_muted "$source_"; then show "Microphone off" 0; else show "Microphone on" 100; fi
        exit 0
        ;;
    "brightness up")   brightnessctl -e4 -n2 set 5%+ >/dev/null ;;
    "brightness down") brightnessctl -e4 -n2 set 5%- >/dev/null ;;
    *) echo "usage: osd.sh volume up|down|mute | mic mute | brightness up|down" >&2; exit 2 ;;
esac

case "$1" in
    volume)
        if is_muted "$sink"; then
            show "Volume muted" 0
        else
            show "Volume" "$(volume_percent "$sink")"
        fi
        ;;
    brightness)
        pct="$(brightnessctl -m | awk -F, '{ gsub("%", "", $4); print $4 }')"
        show "Brightness" "$pct"
        ;;
esac
