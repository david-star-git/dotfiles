#!/usr/bin/env bash
# First kitty window attaches to tmux session "main" (creating it if needed).
# Windows opened while "main" is already attached get a plain shell.

user_shell="${SHELL:-/bin/zsh}"

# Already inside tmux, or tmux is missing: plain shell.
if [ -n "${TMUX:-}" ] || ! command -v tmux >/dev/null 2>&1; then
    exec "$user_shell"
fi

if tmux has-session -t main 2>/dev/null; then
    attached="$(tmux display-message -p -t main '#{session_attached}' 2>/dev/null || echo 0)"
    if [ "${attached:-0}" -eq 0 ]; then
        exec tmux attach-session -t main
    fi
    exec "$user_shell"
fi

exec tmux new-session -s main
