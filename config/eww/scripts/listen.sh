#!/usr/bin/env bash
# listen.sh workspaces|title|volume|media
# Long-running feeders for eww deflisten. Each prints one line per change.

hypr_sock="$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock"

hypr_events() {
    socat -U - "UNIX-CONNECT:$hypr_sock"
}

workspaces() {
    emit() {
        # main: always workspaces 1..5, in place, so the bar can transition class
        # changes on fixed widgets. extra: any workspace above 5 that exists.
        jq -cn --argjson w "$(hyprctl workspaces -j)" --argjson a "$(hyprctl activeworkspace -j)" '
            def st($i): if $i == $a.id then "active"
                        elif ($w | map(select(.id == $i and .windows > 0)) | length) > 0 then "occupied"
                        else "empty" end;
            { main:  [ range(1; 6) as $i | { id: $i, state: st($i) } ],
              extra: [ ($w | map(select(.id > 5)) | map(.id) | unique | .[]) as $i | { id: $i, state: st($i) } ] }'
    }
    emit
    hypr_events | while read -r line; do
        case "$line" in
            workspace*">>"*|createworkspace*|destroyworkspace*|openwindow*|closewindow*|movewindow*|focusedmon*)
                emit ;;
        esac
    done
}

title() {
    emit() {
        local t
        t="$(hyprctl activewindow -j 2>/dev/null | jq -r '.title // ""')"
        printf '%s\n' "${t:0:70}"
    }
    emit
    hypr_events | while read -r line; do
        case "$line" in
            activewindow*">>"*|closewindow*|workspace*">>"*|windowtitle*) emit ;;
        esac
    done
}

volume() {
    emit() {
        local out vol muted icon
        out="$(wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null)"
        vol="$(awk '{ printf "%d", $2 * 100 + 0.5 }' <<<"$out")"
        muted=false
        grep -q MUTED <<<"$out" && muted=true
        if $muted || [ "${vol:-0}" -eq 0 ]; then
            icon="󰖁"
        elif [ "$vol" -lt 34 ]; then
            icon="󰕿"
        elif [ "$vol" -lt 67 ]; then
            icon="󰖀"
        else
            icon="󰕾"
        fi
        jq -cn --argjson v "${vol:-0}" --argjson m "$muted" --arg i "$icon" '{vol:$v, muted:$m, icon:$i}'
    }
    emit
    pactl subscribe 2>/dev/null | while read -r line; do
        case "$line" in
            *"on sink #"*|*"on server"*) emit ;;
        esac
    done
}

media() {
    idle='{"active":false,"status":"","artist":"","title":"","art":""}'
    echo "$idle"
    while true; do
        playerctl -F metadata --format '{{status}}|{{artist}}|{{title}}|{{mpris:artUrl}}' 2>/dev/null \
            | while IFS='|' read -r status artist title art; do
                art="${art#file://}"
                case "$art" in http*) art="" ;; esac
                jq -cn --arg s "$status" --arg a "$artist" --arg t "$title" --arg r "$art" \
                    '{active: ($s != ""), status: $s, artist: $a, title: $t, art: $r}'
            done
        echo "$idle"
        sleep 2
    done
}

case "${1:-}" in
    workspaces|title|volume|media) "$1" ;;
    *) echo "usage: listen.sh workspaces|title|volume|media" >&2; exit 2 ;;
esac
