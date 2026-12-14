#!/usr/bin/env bash
# Started once by hyprland.lua on hyprland.start. Everything the session
# needs is launched here, so the list is easy to read and to change.

mkdir -p "$HOME/.cache/hypr" "$HOME/Pictures/Wallpapers"
log="$HOME/.cache/hypr/session.log"
: > "$log"

# Portals, dbus-activated apps and systemd user units need to see the session.
vars="WAYLAND_DISPLAY XDG_CURRENT_DESKTOP XDG_SESSION_TYPE HYPRLAND_INSTANCE_SIGNATURE"
# shellcheck disable=SC2086
dbus-update-activation-environment --systemd $vars 2>>"$log"
# shellcheck disable=SC2086
systemctl --user import-environment $vars 2>>"$log"

# start NAME CMD...: launch a daemon unless it is already running.
start() {
    local name="$1"
    shift
    pgrep -x "$name" >/dev/null && return 0
    "$@" >>"$log" 2>&1 &
}

# Lock first: the machine boots to a locked desktop (LUKS is the boot gate).
"$HOME/.config/hypr/scripts/wallpaper-set.sh" --lock >>"$log" 2>&1
pgrep -x hyprlock >/dev/null || hyprlock >>"$log" 2>&1 &

systemctl --user start hyprpolkitagent.service 2>>"$log"

start awww-daemon awww-daemon
start mako mako
start hypridle hypridle
start hyprsunset hyprsunset

# Clipboard history for Spotlight (Super+V).
pgrep -f "wl-paste --type text --watch cliphist" >/dev/null \
    || wl-paste --type text --watch cliphist store >>"$log" 2>&1 &
pgrep -f "wl-paste --type image --watch cliphist" >/dev/null \
    || wl-paste --type image --watch cliphist store >>"$log" 2>&1 &

# Wallpaper: restore the last one, then watch the folder for new images.
"$HOME/.config/hypr/scripts/wallpaper-set.sh" --restore >>"$log" 2>&1
pgrep -f wallpaper-watch.sh >/dev/null || "$HOME/.config/hypr/scripts/wallpaper-watch.sh" >>"$log" 2>&1 &

# Effects follow the power source (full glass on AC, lighter on battery).
pgrep -f "power-mode.sh --watch" >/dev/null || "$HOME/.config/hypr/scripts/power-mode.sh" --watch >>"$log" 2>&1 &

# Bar. The Control Center and calendar open on demand.
eww daemon >>"$log" 2>&1
eww open bar >>"$log" 2>&1

mkdir -p "$HOME/.cache/macglass"
# Native Spotlight, Control Panel, Calendar and Files stay resident (hidden) so they open instantly.
for bin in macglass-spotlight macglass-control-panel macglass-calendar macglass-files; do
    [ -x "$HOME/.local/bin/$bin" ] && "$HOME/.local/bin/$bin" preload >>"$HOME/.cache/macglass/${bin#macglass-}.log" 2>&1 &
done
