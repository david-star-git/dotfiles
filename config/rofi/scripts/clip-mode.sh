#!/usr/bin/env bash
# Custom rofi mode: clipboard history from cliphist.
# Rofi calls this with no argument to list entries, and with the chosen entry
# (plus $ROFI_INFO, the cliphist id) when the user selects one.

if [ -n "${1:-}" ]; then
    [ -n "${ROFI_INFO:-}" ] && printf '%s\n' "$ROFI_INFO" | cliphist decode | wl-copy
    exit 0
fi

cliphist list | while IFS=$'\t' read -r id text; do
    printf '%s\0info\x1f%s\n' "${text:0:120}" "$id"
done
