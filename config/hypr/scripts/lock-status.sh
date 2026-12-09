#!/usr/bin/env bash
# One line for the lockscreen footer: mobile signal, then battery.
out=""
if command -v mmcli >/dev/null 2>&1; then
    m="$(mmcli -L 2>/dev/null | grep -o '/Modem/[0-9]*' | head -n1 | grep -o '[0-9]*$')"
    if [ -n "$m" ]; then
        q="$(mmcli -m "$m" 2>/dev/null | awk '/signal quality/ { gsub("[^0-9]", "", $4); print $4 }')"
        [ -n "$q" ] && out="LTE ${q}%   "
    fi
fi
total=0
n=0
for b in /sys/class/power_supply/BAT*; do
    [ -r "$b/capacity" ] || continue
    total=$((total + $(cat "$b/capacity")))
    n=$((n + 1))
done
[ "$n" -gt 0 ] && out="${out}Battery $((total / n))%"
printf '%s\n' "$out"
