#!/usr/bin/env bash
# doctor.sh: checks that the macglass setup is installed and wired correctly.
#
#   scripts/doctor.sh          run all checks
#
# Prints PASS / WARN / FAIL per check. Exit code is 1 when anything FAILs.
# Safe to run any time, and from a tty or inside the session.

# shellcheck disable=SC2015
# The pass/warn/fail helpers always succeed, so "A && pass || fail" is safe.
repo="$(cd "$(dirname "$(realpath "$0")")/.." && pwd)"
cfg="$HOME/.config"
fails=0
warns=0

pass() { printf '  PASS  %s\n' "$1"; }
warn() { printf '  WARN  %s\n' "$1"; warns=$((warns + 1)); }
fail() { printf '  FAIL  %s\n' "$1"; fails=$((fails + 1)); }
section() { printf '\n%s\n' "$1"; }

need_cmd() { # need_cmd CMD [hint] [level]
    if command -v "$1" >/dev/null 2>&1; then pass "command: $1"
    elif [ "${3:-fail}" = "warn" ]; then warn "missing command: $1 ${2:+($2)}"
    else fail "missing command: $1 ${2:+($2)}"; fi
}

linked() { # linked PATH EXPECTED_TARGET
    local t
    t="$(readlink -f "$1" 2>/dev/null)"
    if [ "$t" = "$(readlink -f "$2")" ]; then pass "linked: $1"
    else fail "not linked to the repo: $1 (run install.sh)"; fi
}

section "Commands"
for c in Hyprland hyprlock hypridle hyprsunset eww rofi mako awww awww-daemon cliphist \
         grim slurp wl-copy wl-paste playerctl brightnessctl wpctl pactl nmcli bluetoothctl \
         powerprofilesctl jq socat inotifywait notify-send tmux kitty; do
    need_cmd "$c"
done
need_cmd mmcli "ModemManager, only needed for mobile data" warn
need_cmd vnstat "data usage" warn
need_cmd magick "ImageMagick, lock screen wallpaper copy" warn
need_cmd wlogout "AUR wlogout, the power menu falls back to a rofi list without it" warn
need_cmd fd "faster file search in Spotlight" warn
need_cmd start-hyprland "falls back to Hyprland" warn

section "Config links"
linked "$cfg/hypr" "$repo/config/hypr"
linked "$cfg/eww" "$repo/config/eww"
linked "$cfg/rofi" "$repo/config/rofi"
linked "$cfg/macglass" "$repo/config/macglass"
linked "$cfg/mako" "$repo/config/mako"
linked "$cfg/kitty" "$repo/config/kitty"
linked "$cfg/tmux" "$repo/config/tmux"
linked "$cfg/nvim" "$repo/config/nvim"

section "Native shell (Spotlight, Control Panel, Calendar, Files)"
for b in macglass-spotlight macglass-control-panel macglass-calendar macglass-files; do
    [ -x "$HOME/.local/bin/$b" ] && pass "$b built" || fail "$b missing (run install.sh native)"
done
pkg-config --exists gtk4-layer-shell-0 2>/dev/null && pass "gtk4-layer-shell present" || warn "gtk4-layer-shell not found (needed to rebuild)"
[ -f "$cfg/macglass/palette.css" ] && pass "palette.css present" || fail "palette.css missing (run theme/generate.py)"
for f in spotlight.css control-panel.css calendar.css files.css; do
    [ -f "$cfg/macglass/$f" ] && pass "$f present" || fail "$f missing (the panels render unstyled without it)"
done

if [ -f "$cfg/macglass/calendar.conf" ]; then
    n=$(grep -c '^url=' "$cfg/macglass/calendar.conf")
    [ "$n" -gt 0 ] && pass "calendar: $n calendar link(s) configured" || warn "calendar.conf has no url= lines (paste your secret iCal links)"
    [ "$(stat -c %a "$cfg/macglass/calendar.conf")" = "600" ] || warn "calendar.conf is readable by others (chmod 600 it, the links are secrets)"
else
    warn "calendar.conf missing (copy calendar.conf.example and add your iCal links)"
fi
need_cmd curl "needed to sync the calendar" warn

section "Files"
need_cmd gio "package glib2, used for trash and mounts" fail
pgrep -x gvfsd >/dev/null && pass "gvfs running" || warn "gvfsd not running (install gvfs; trash, MTP and network shares need it)"
need_cmd udisksctl "package udisks2, mounts USB sticks and cards" warn
need_cmd ffmpegthumbnailer "optional, video thumbnails" warn
need_cmd exiftool "optional, RAW photo previews and Remove Metadata (perl-image-exiftool)" warn
need_cmd qpdf "optional, Remove Metadata on PDF files" warn
need_cmd python3 "optional, Remove Metadata on Word, Excel, OpenDocument and SVG files" warn
[ -f "${MACGLASS_CONFIG:-$HOME/.config/macglass}/files-strip-docs.py" ] && pass "metadata helper installed" || warn "files-strip-docs.py missing (re-run install.sh)"
need_cmd ssh "optional, SFTP servers in Files (openssh)" warn
need_cmd gpg "optional, GPG keys and encrypted saved passwords for servers (gnupg)" warn
need_cmd bsdtar "optional, Extract Here and Compress (libarchive); browsing archives is built in" warn
need_cmd git "optional, git badges in project folders" warn
[ -x /usr/local/libexec/macglass-files-admin ] && [ -f /usr/share/polkit-1/actions/dev.macglass.files.policy ] \
    && pass "Files: Open as Administrator is set up" || warn "Files: Administrator helper missing (run install.sh native)"
if [ -x /usr/local/libexec/macglass-files-admin ] && [ -x "$HOME/.local/bin/macglass-files" ] \
    && ! cmp -s /usr/local/libexec/macglass-files-admin "$HOME/.local/bin/macglass-files"; then
    warn "Files: Administrator helper is an older build than ~/.local/bin/macglass-files (run install.sh native)"
fi
[ "$(xdg-mime query default inode/directory 2>/dev/null)" = "dev.macglass.Files.desktop" ] && pass "Files is the default folder handler" || warn "default folder handler is not Files (run install.sh native)"

section "Qt and GTK theme (Qt apps and friends)"
need_cmd kvantummanager "package kvantum, needed for the Qt style" fail
[ -e "$cfg/Kvantum/macglass/macglass.kvconfig" ] && [ -e "$cfg/Kvantum/macglass/macglass.svg" ] && pass "Kvantum theme macglass built" || fail "Kvantum theme missing (run install.sh theme)"
[ -e "$cfg/qt6ct/qt6ct.conf" ] && [ -e "$cfg/qt6ct/colors/macglass.conf" ] && pass "qt6ct configured" || fail "qt6ct config missing (run install.sh theme)"
[ -e "$cfg/kdeglobals" ] && pass "kdeglobals linked" || warn "kdeglobals missing (run install.sh theme)"
[ -e "$cfg/gtk-4.0/settings.ini" ] && pass "GTK settings linked" || warn "GTK settings missing (run install.sh theme)"
ls -d /usr/share/icons/WhiteSur*dark* "$HOME"/.local/share/icons/WhiteSur*dark* >/dev/null 2>&1 && pass "WhiteSur icons present" || warn "WhiteSur icons missing (run install.sh theme)"
ls -d /usr/share/icons/WhiteSur*cursor* "$HOME"/.icons/WhiteSur*cursor* "$HOME"/.local/share/icons/WhiteSur*cursor* >/dev/null 2>&1 && pass "WhiteSur cursors present" || warn "WhiteSur cursors missing (run install.sh theme)"

section "Palette"
if python3 "$repo/config/theme/macglass/generate.py" --check >/dev/null 2>&1; then
    pass "generated files match palette.toml"
else
    fail "generated files are stale (run: python3 config/theme/macglass/generate.py)"
fi

acc="$(python3 "$repo/config/theme/macglass/generate.py" --print 2>/dev/null)"
[ -n "$acc" ] && pass "accent: $acc (follows the wallpaper)" || warn "could not read the accent"
[ -x "$cfg/hypr/scripts/accent.sh" ] && pass "accent.sh installed" || fail "config/hypr/scripts/accent.sh missing or not executable"
command -v magick >/dev/null 2>&1 || command -v convert >/dev/null 2>&1 \
    && pass "ImageMagick present (wallpaper accent, start page background)" \
    || warn "ImageMagick missing: accent cannot follow the wallpaper (pacman -S imagemagick)"

section "LibreWolf start page"
sp="$cfg/macglass/startpage"
for f in index.html style.css app.js config.js palette.css; do
    [ -f "$sp/$f" ] && pass "startpage/$f" || fail "startpage/$f missing"
done
[ -f "$sp/bg.jpg" ] && pass "startpage/bg.jpg (wallpaper background)" || warn "no startpage/bg.jpg yet (change the wallpaper once)"
[ -f "$sp/events.js" ] && pass "startpage/events.js (calendar snapshot)" || warn "no startpage/events.js yet (the calendar writes it after a sync)"
ov=""
for d in "$HOME/.librewolf" "$cfg/librewolf"; do [ -f "$d/librewolf.overrides.cfg" ] && ov="$d/librewolf.overrides.cfg"; done
if [ -n "$ov" ]; then
    grep -q "startpage/index.html" "$ov" && pass "LibreWolf homepage set in $ov" || warn "$ov does not mention the start page (re-run: ./install.sh extras)"
else
    warn "no librewolf.overrides.cfg (run: ./install.sh extras)"
fi

section "Hyprland config"
if command -v Hyprland >/dev/null 2>&1; then
    out="$(Hyprland --verify-config -c "$cfg/hypr/hyprland.lua" 2>&1)"
    if printf '%s' "$out" | grep -qi 'config ok'; then
        pass "hyprland.lua verifies"
    else
        fail "hyprland.lua did not verify:"
        printf '%s\n' "$out" | head -n 15 | sed 's/^/          /'
    fi
fi
if [ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ]; then
    errs="$(hyprctl configerrors 2>/dev/null)"
    if [ -z "$errs" ] || printf '%s' "$errs" | grep -qi 'no errors'; then
        pass "running config has no errors"
    else
        fail "running config reports errors:"
        printf '%s\n' "$errs" | head -n 15 | sed 's/^/          /'
    fi
fi
[ -f "$cfg/hypr/hyprland.conf" ] && warn "old hyprland.conf present next to hyprland.lua (delete it to avoid confusion)"
[ -x "$cfg/hypr/scripts/session-start.sh" ] && pass "scripts are executable" || fail "scripts not executable (run install.sh hyprland)"

section "Fonts"
for f in "SF Pro" "MonoLisa" "Symbols Nerd Font"; do
    if fc-list | grep -qi "$f"; then pass "font: $f"
    else
        case "$f" in
            "SF Pro") warn "SF Pro not found, UI falls back to Inter (put the files in fonts/)" ;;
            *) fail "font missing: $f" ;;
        esac
    fi
done

section "Services"
for s in NetworkManager bluetooth power-profiles-daemon; do
    systemctl is-active --quiet "$s" && pass "service: $s" || fail "service not running: $s"
done
systemctl is-active --quiet ModemManager && pass "service: ModemManager" || warn "ModemManager not running"
systemctl is-active --quiet vnstat && pass "service: vnstat" || warn "vnstat not running"
systemctl is-enabled --quiet macglass-charge-limit.service 2>/dev/null \
    && pass "service: macglass-charge-limit enabled" || warn "charge limit service not enabled (install.sh power)"

section "Battery"
helper=/usr/local/bin/macglass-charge-limit
if [ -x "$helper" ]; then
    [ "$(stat -c %U "$helper")" = root ] && pass "charge-limit helper is root-owned" || fail "charge-limit helper not owned by root"
    [ -L "$helper" ] && fail "charge-limit helper is a symlink (must be a copy)"
    if sudo -n -l "$helper" toggle >/dev/null 2>&1; then
        pass "sudoers rule lets the Control Center toggle the limit"
    else
        warn "no passwordless sudo rule for the charge limit (install.sh power)"
    fi
else
    warn "charge-limit helper not installed (install.sh power)"
fi
for b in /sys/class/power_supply/BAT*; do
    [ -e "$b" ] || continue
    if [ -r "$b/charge_control_end_threshold" ]; then
        pass "$(basename "$b") thresholds: start=$(cat "$b/charge_control_start_threshold" 2>/dev/null) end=$(cat "$b/charge_control_end_threshold")"
    else
        warn "$(basename "$b") has no charge thresholds (thinkpad_acpi not loaded?)"
    fi
done

section "Autologin"
[ -f /etc/systemd/system/getty@tty1.service.d/autologin.conf ] && pass "getty autologin drop-in" || warn "no autologin (install.sh session)"
grep -qs 'hypr/autologin.zsh' "$HOME/.zprofile" && pass "$HOME/.zprofile starts Hyprland" || warn "$HOME/.zprofile does not start Hyprland"
for dm in sddm gdm lightdm; do
    systemctl is-enabled --quiet "$dm" 2>/dev/null && fail "$dm is still enabled and will fight autologin"
done

section "Hardware"
if command -v mmcli >/dev/null 2>&1; then
    mmcli -L 2>/dev/null | grep -q '/Modem/' && pass "mobile modem detected" \
        || warn "no mobile modem (SIM slot without a WWAN card? the LTE module hides itself)"
fi
if lsusb 2>/dev/null | grep -qi '06cb:009a'; then
    if systemctl is-active --quiet open-fprintd 2>/dev/null; then pass "fingerprint reader: open-fprintd running"
    else warn "fingerprint reader present, support not installed (optional: install.sh fingerprint)"; fi
fi

section "Session (only meaningful inside Hyprland)"
if [ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ]; then
    pgrep -x mako >/dev/null && pass "mako running" || fail "mako not running"
    pgrep -x hypridle >/dev/null && pass "hypridle running" || fail "hypridle not running"
    pgrep -x awww-daemon >/dev/null && pass "awww-daemon running" || fail "awww-daemon not running"
    eww ping >/dev/null 2>&1 && pass "eww daemon responds" || fail "eww daemon not running (see $HOME/.cache/hypr/session.log)"
    eww active-windows 2>/dev/null | grep -q '^bar' && pass "bar is open" || fail "bar not open"
    for b in macglass-spotlight macglass-control-panel macglass-calendar macglass-files; do
        pid=$(pgrep -f "/$b" | head -n1)
        if [ -z "$pid" ]; then
            warn "$b not resident (starts on first key press)"
        else
            started=$(date -d "$(ps -o lstart= -p "$pid")" +%s 2>/dev/null || echo 0)
            built=$(stat -c %Y "$HOME/.local/bin/$b" 2>/dev/null || echo 0)
            if [ "$started" -lt "$built" ]; then
                fail "$b is running an OLD build (run: $b quit, then press its key)"
            else
                pass "$b resident"
            fi
        fi
    done
else
    warn "not inside a Hyprland session, skipped"
fi

printf '\n%d failed, %d warnings\n' "$fails" "$warns"
[ "$fails" -eq 0 ]
