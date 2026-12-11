#!/usr/bin/env bash
# Restart eww (bar plus popovers). Bound to Super+Shift+B and called by
# popover.sh when the daemon stops answering.
pkill -x eww 2>/dev/null
sleep 0.3
eww daemon >/dev/null 2>&1
sleep 0.4
eww update cc_open=false >/dev/null 2>&1
eww open bar >/dev/null 2>&1
