# macglass

A Hyprland setup for the ThinkPad T480. Graphite surfaces, one green accent,
glass panels, Apple-style spring motion. Everything comes from this repo and
`install.sh`, so a wiped laptop is one script away from the same desktop.

## What you get

- Top bar with workspaces, window title, clock, mobile signal, Wi-Fi, volume, battery
- Control Center (Super+.) with Wi-Fi, Bluetooth, mobile data, airplane mode, brightness,
  volume plus a per-app mixer, now playing, power profile, both batteries,
  charge limit, Focus and Night Light
- Spotlight (Super+D or Super+Space) for apps and files, Tab for clipboard history
  and the calculator. Launchpad (Super+A) is the icon grid.
- Lock screen with a big clock and fingerprint support. Autologin on tty1 lands
  on it, and the LUKS passphrase is the real boot gate.
- Notifications as glass pills at the top, grouped, with a Focus mode
- Your wallpapers: drop images into `~/Pictures/Wallpapers`
- The same palette in kitty, tmux, nvim, the bar, rofi, mako, hyprlock, LibreWolf and Vesktop

## Install

    git clone <your private repo> ~/dotfiles && cd ~/dotfiles
    ./install.sh

Pick components in the checklist. The new ones are `hyprland`, `eww`, `session`,
`power`, `extras` and (optional) `fingerprint`. The script is safe to run again.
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

## Text input

Anything that needs typing opens a small rofi prompt: Wi-Fi passwords, hidden
networks, the SIM PIN and the APN. Right chevron on the Wi-Fi, Bluetooth and
Mobile Data tiles opens the pickers. The tile itself toggles.

## Battery

Charge limit defaults to 80% (restarts charging at 75%). Change it in
`/etc/macglass/charge.conf`. The switch in the Control Center flips between
limited and full. The helper is copied to `/usr/local/bin` and owned by root.
Do not symlink it: sudo runs it without a password, so your user must not be
able to edit it. On battery, blur and shadows get lighter automatically.

## Layout

    config/hypr/      hyprland.lua, hyprlock.conf, hypridle.conf, scripts/
    config/eww/       bar, Control Center, calendar, scripts/
    config/rofi/      Spotlight, Launchpad, scripts/
    config/mako/      notifications (generated)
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
- Bar icons are Nerd Font glyphs. If one shows as a box, swap the character in
  `config/eww/eww.yuck` and `scripts/status.sh`.
- Mobile data: shows only if ModemManager sees a WWAN modem. Check with `mmcli -L`.
- Fingerprint: needs the optional `fingerprint` component (python-validity).
  The service names come from the AUR package and may differ.
- `config/hypr/keybinds.conf` and `hyprland.conf` from the old setup are not used
  any more. Delete them so nothing is confusing.
- The security component no longer disables Bluetooth, because the Control Center uses it.
