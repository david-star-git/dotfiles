# macglass

A Hyprland setup for the ThinkPad T480. Graphite surfaces, one green accent,
glass panels, Apple-style spring motion. Everything comes from this repo and
`install.sh`, so a wiped laptop is one script away from the same desktop.

## What you get

- Top bar with workspaces, window title, clock, mobile signal, Wi-Fi, volume, battery
- Control Center (Super+.) with Wi-Fi, Bluetooth, mobile data, airplane mode, brightness,
  volume plus a per-app mixer, now playing, power profile, both batteries,
  charge limit, Focus and Night Light
- Spotlight (Super+D or Super+Space) for apps, files, clipboard history and a
  calculator. Tab cycles scopes, `>cmd` runs a command, Ctrl+Return opens in kitty.
  Launchpad (Super+A) is the rofi icon grid.
- Lock screen with a big clock and fingerprint support. Autologin on tty1 lands
  on it, and the LUKS passphrase is the real boot gate.
- Notifications as glass pills at the top, grouped, with a Focus mode
- Your wallpapers: drop images into `~/Pictures/Wallpapers`
- The same palette in kitty, tmux, nvim, the bar, rofi, mako, hyprlock, LibreWolf and Vesktop

## Install

    git clone <your private repo> ~/dotfiles && cd ~/dotfiles
    ./install.sh

Pick components in the checklist. The new ones are `hyprland`, `eww`, `session`,
`native` (builds Spotlight and the Control Center), `power`, `extras` and
(optional) `fingerprint`. The script is safe to run again.
Afterwards:

    scripts/doctor.sh

It lists what is installed, linked and running, and runs
`Hyprland --verify-config` on the Lua config. Reboot to land on the lock screen.
tty2 stays a normal login if anything goes wrong.

## Keys

| Keys | Action |
| --- | --- |
| Super+Return | terminal (first window attaches tmux `main`, later ones get a plain shell) |
| Super+Shift+Return | terminal with a fresh tmux session |
| Super+D / Super+Space | Spotlight |
| Super+A | Launchpad |
| Super+V | clipboard history |
| Super+. | Control Center |
| Super+, | Focus (do not disturb) |
| Super+N | bring back the last notification |
| Super+Shift+W | wallpaper picker |
| Super+Escape | power menu |
| Super+Ctrl+Q | lock |
| Super+J / L / K / O-umlaut or arrows | focus left / down / up / right |
| Super+R | resize mode (arrows or h j k l, Return to leave) |
| Super+1..0 | workspace 1 to 10 (Shift moves the window) |
| Super+Q / F / Shift+Space | close / fullscreen / float |
| Super+Shift+S / T | screenshot to clipboard / text from screen (OCR) |
| Super+Shift+R | reload config |

Three-finger horizontal swipe switches workspaces.

## Changing the look

Edit `config/theme/macglass/palette.toml`, then:

    python3 config/theme/macglass/generate.py

That rewrites the colors for kitty, tmux, nvim, eww, rofi, mako, hyprlock,
Hyprland, LibreWolf and Vesktop, and prints a contrast check. `--check` fails if
a generated file is out of date.

## Native Spotlight and Control Center

Both are small C programs (GTK4 + gtk4-layer-shell) in `src/`. `./install.sh native`
installs the build dependencies and runs `make -C src install`, which puts
`macglass-spotlight` and `macglass-control-panel` in `~/.local/bin`. They stay
resident (preloaded by `session-start.sh`) so opening is instant, and they
reuse `config/eww/scripts/status.sh` and `act.sh` as backends. Buttons update the
screen first and the system state follows in the background.

    macglass-spotlight [toggle|preload|quit|clipboard]
    macglass-control-panel [toggle|preload|quit|wifi|bluetooth|mobile]

Wi-Fi passwords, hidden networks, the SIM PIN and the APN are typed into real
GTK entries inside the panel. The Wi-Fi password is handed to `nmcli` as an
argument, so it is visible in the process list for a moment. Right chevrons on
the Wi-Fi, Bluetooth and Mobile tiles open the pickers.

Styling is runtime CSS in `config/macglass/` (linked to `~/.config/macglass`).
`palette.css` is generated, so changing colors needs no rebuild. Glyph code
points live in `src/common/glyphs.h`. Env overrides: `MACGLASS_SCRIPTS`,
`MACGLASS_CONFIG`. If the binaries are missing, the old rofi Spotlight and eww
Control Center are used automatically. Build output is gitignored.

## Qt and GTK apps

`./install.sh theme` sets up Dolphin and other Qt apps (qt6ct + a Kvantum theme
named macglass, built from the installed KvFlat theme plus the palette), KDE
colors (`kdeglobals`), GTK 3/4 settings and WhiteSur icons and cursors from the
AUR. Colors come from `palette.toml` like everything else. The installer
creates every directory it links into.

## Battery

Charge limit defaults to 80% (restarts charging at 75%). Change it in
`/etc/macglass/charge.conf`. The switch in the Control Center flips between
limited and full. The helper is copied to `/usr/local/bin` and owned by root.
Do not symlink it: sudo runs it without a password, so your user must not be
able to edit it. On battery, blur and shadows get lighter automatically.

## Layout

    config/hypr/      hyprland.lua, hyprlock.conf, hypridle.conf, scripts/
    src/              native Spotlight + Control Center (C), Makefile
    config/macglass/  runtime CSS for the native programs
    config/eww/       bar, calendar, fallback Control Center, scripts/
    config/rofi/      Launchpad, fallback Spotlight, scripts/
    config/mako/      notifications (generated)
    config/theme/     Qt/GTK theme files, kdeglobals, qt6ct colors, kvantum.py
    config/theme/macglass/   palette.toml and generate.py
    system/           autologin, charge limit, sudoers, udev, lid handling
    assets/           default wallpaper
    scripts/doctor.sh

## Things to check on first boot

This was written without a Hyprland machine to run it on, so a few details are
unconfirmed. `scripts/doctor.sh` catches most of them.

- Hyprland 0.56 Lua API: the config passes a syntax and stub check, but only
  `Hyprland --verify-config` can confirm every option name. Likely spots:
  submap names, `hl.device` fields for the trackpoint, window and layer
  animation leaf names.
- Spring speed: animation `speed` with springs is my best reading of the docs.
  If motion feels too slow or too fast, change the multiplier in `spring()`.
- Layer rules: the native programs need `ignore_alpha` blur rules for namespaces
  `macglass-spotlight` and `macglass-cc` (already in `hyprland.lua`). If the blur
  covers the whole screen instead of the card, check those.
- Bar icons are Nerd Font glyphs. If one shows as a box, swap the character in
  `config/eww/eww.yuck` and `scripts/status.sh`.
- Mobile data: shows only if ModemManager sees a WWAN modem. Check with `mmcli -L`.
- Fingerprint: needs the optional `fingerprint` component (python-validity).
  The service names come from the AUR package and may differ.
- `config/hypr/keybinds.conf` and `hyprland.conf` from the old setup are not used
  any more. Delete them so nothing is confusing.
- The security component no longer disables Bluetooth, because the Control Center uses it.
