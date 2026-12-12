#!/usr/bin/env bash
# accent.sh [IMAGE]     take the accent from IMAGE (default: current wallpaper)
# accent.sh NAME        force an accent: green blue purple pink red orange yellow
# accent.sh --reset     back to the default accent (green)
# accent.sh --hex       print the current accent as rrggbb
#
# wallpaper-set.sh runs this after every wallpaper change. It maps the
# wallpaper's dominant color to one of the seven Apple accents, rewrites every
# themed file (config/theme/macglass/generate.py) and reloads what can be
# reloaded live: kitty, tmux, the bar, mako and the native panels. GTK and Qt
# apps, hyprlock, nvim and the browser pick it up the next time they start.

self="$(readlink -f "$0")"
config_root="$(dirname "$self")/../.."
gen="$config_root/theme/macglass/generate.py"
cache="$HOME/.cache/macglass"
state="$HOME/.cache/hypr/wallpaper"
mkdir -p "$cache"

[ -f "$gen" ] || { echo "accent.sh: generator not found at $gen" >&2; exit 1; }

# accent.sh --hex prints the current accent as rrggbb (used by the screenshot selector).
if [ "${1:-}" = "--hex" ]; then
    exec python3 "$gen" --hex
fi

# One run at a time, in order, so quick wallpaper flips cannot interleave.
exec 9>"${XDG_RUNTIME_DIR:-/tmp}/macglass-accent.lock"
flock 9

before="$(python3 "$gen" --print 2>/dev/null)"

case "${1:-}" in
    --reset)
        python3 "$gen" --reset --quiet >/dev/null
        ;;
    green|blue|purple|pink|red|orange|yellow)
        python3 "$gen" --accent "$1" --quiet >/dev/null
        ;;
    *)
        img="${1:-}"
        [ -n "$img" ] || { [ -r "$state" ] && img="$(cat "$state")"; }
        [ -f "$img" ] || { echo "accent.sh: no wallpaper to read" >&2; exit 1; }
        python3 "$gen" --wallpaper "$img" --quiet >/dev/null
        # The start page uses a soft copy of the wallpaper as its background.
        "$(dirname "$self")/startpage-bg.sh" "$img" >/dev/null 2>&1 9>&-
        ;;
esac

after="$(python3 "$gen" --print 2>/dev/null)"
[ "$before" = "$after" ] && exit 0

# Kvantum bakes the colors into its theme, so rebuild it (Qt apps, next start).
if [ -d "$HOME/.config/Kvantum" ]; then
    python3 "$config_root/theme/macglass/kvantum.py" "$HOME/.config/Kvantum" >/dev/null 2>&1
fi

# kitty reloads its config on SIGUSR1 (colors-macglass.conf is included).
pkill -USR1 -x kitty 2>/dev/null

# tmux: re-read the theme on the running server, if there is one.
tmux has-session 2>/dev/null && tmux source-file "$HOME/.config/tmux/theme.conf" 2>/dev/null

# Bar and notifications.
eww ping >/dev/null 2>&1 && eww reload >/dev/null 2>&1
makoctl reload >/dev/null 2>&1

# Native panels keep their CSS in memory: restart the resident copies.
for b in macglass-spotlight macglass-control-panel macglass-calendar; do
    bin="$HOME/.local/bin/$b"
    [ -x "$bin" ] || continue
    if pgrep -f "/$b" >/dev/null 2>&1; then
        "$bin" quit >/dev/null 2>&1
        sleep 0.2
        # Detached, and without the lock (9>&-): the resident copy lives on.
        setsid -f "$bin" preload >>"$cache/${b#macglass-}.log" 2>&1 9>&-
    fi
done
exit 0
