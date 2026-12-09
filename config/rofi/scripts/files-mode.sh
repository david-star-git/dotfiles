#!/usr/bin/env bash
# Custom rofi mode: find files under $HOME by name (uses fd when present).
# Selecting a file opens it with the default app.

root="$HOME"

if [ -n "${1:-}" ]; then
    xdg-open "$root/$1" >/dev/null 2>&1 &
    exit 0
fi

if command -v fd >/dev/null 2>&1; then
    fd --type f --hidden --exclude .git --exclude node_modules --exclude .cache . "$root" --max-depth 6 2>/dev/null
else
    find "$root" -maxdepth 6 -type f -not -path '*/.git/*' -not -path '*/node_modules/*' -not -path '*/.cache/*' 2>/dev/null
fi | sed "s|^$root/||" | head -n 5000
