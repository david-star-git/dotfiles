# macglass

A Hyprland setup for the ThinkPad T480. Graphite surfaces, one accent that
follows the wallpaper, glass panels, Apple-style spring motion. Everything comes from this repo and
`install.sh`, so a wiped laptop is one script away from the same desktop.

## What you get

- Top bar with workspaces, window title, clock, mobile signal, Wi-Fi, volume, battery
- Control Center (Super+.) with Wi-Fi, Bluetooth, mobile data, airplane mode, brightness,
  volume plus a per-app mixer, now playing, power profile, both batteries,
  charge limit, Focus and Night Light
- Spotlight (Super+D or Super+Space) for apps, files, clipboard history, a
  calculator, unit and currency conversion, web search and system actions. Tab
  cycles scopes, `>cmd` runs a command in a plain kitty window that stays open as a shell afterwards
  (Ctrl+Return runs it in the background instead), Ctrl+Return on an app opens it in kitty.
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
| Click the clock | Calendar |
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
LibreWolf, the start page, fastfetch, the Qt/GTK theme and Vesktop, and prints a
contrast check. `--check` fails if a generated file is out of date. The
generated files are build output and are not in git; `install.sh` writes them
(and runs `git rm --cached` once on an older checkout that still tracks them).

### Accent from the wallpaper

Every wallpaper change (selector, random) runs
`config/hypr/scripts/accent.sh`. It shrinks the wallpaper with ImageMagick,
lets every colorful pixel vote for its hue (weighted by saturation, so a vivid
subject beats a gray haze), and maps the winning hue to the nearest of seven
Apple accents: green, blue, purple, pink, red, orange, yellow. Gray or very dark
wallpapers keep the default (green). The choice is saved in
`~/.local/state/macglass/accent`, all themed files are rewritten, and these are
reloaded live: kitty, tmux, the bar, mako, Spotlight, Control Center, Calendar.
GTK and Qt apps, hyprlock, nvim, fastfetch and the browser pick it up the next
time they start. `--restore` at login does not re-theme.

    accent.sh                 re-read the current wallpaper
    accent.sh blue            force an accent (until the next wallpaper change)
    accent.sh --reset         back to the default

Terminal green, battery "ok" and syntax strings stay the fixed system green; only
the accent role moves. Colors and the seven accents live in `palette.toml`
(`[accents.*]`); the picker is `config/theme/macglass/accent.py IMAGE --debug`.

## Start page (LibreWolf)

`config/macglass/startpage` is a local page that LibreWolf opens as home page and
for new tabs: large clock with date and ISO week, greeting, search bar, quick
link tiles, today's and tomorrow's calendar events, and the weather. The
background is a soft copy of your wallpaper and the accent follows it.

- Edit `config/macglass/startpage/config.js`: name, time zone, search engine,
  search shortcuts (`g linux` searches Google, `gh`, `yt`, `aur`, `wiki`), the
  weather location (or `null` to switch it off) and the tiles.
- Press `/` to focus the search, Escape clears it. Typing an address opens it.
- Events come from the calendar: after every sync `macglass-calendar` writes the
  next 8 days to `startpage/events.js`. Nothing else reads your calendar.
- Weather is the only network request, to open-meteo.com (no key). Disable it in
  `config.js` if you do not want that.
- The page formats all times in the zone from `config.js`: LibreWolf reports UTC
  to web pages (resistFingerprinting), so the browser's own zone cannot be used.
- `./install.sh extras` writes `librewolf.overrides.cfg` (home page, startup
  page, new tab). The home page is a plain preference and reliable. Firefox has
  no setting for a custom new tab address, so the overrides file also points the
  internal new tab module at the page; this is best effort and depends on the
  LibreWolf build. If new tabs stay the stock page, install the "New Tab
  Override" add-on and give it `file:///home/YOU/.config/macglass/startpage/index.html`
  (or open the page from the home button).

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

## Spotlight extras

Type into Spotlight (all scope):

| You type | You get |
|---|---|
| `15% of 240`, `20% off 80`, `240 + 15%` | the answer, Return copies it |
| `30 km in mi`, `6 ft to cm`, `20 c to f`, `2 kg to lb`, `1 gib to mb`, `100 km/h to mph` | unit conversion (length, mass, volume, area, speed, data, time, temperature) |
| `100 usd in pyg`, `50 eur to brl`, `1500 dollars in gs` | currency conversion |
| `yt lofi beats`, `g something`, `w topic`, `aw hyprland`, `gh macglass`, `maps asuncion` | search that site directly |
| `https://example.com`, `www.example.com` | open the address |
| `lock`, `sleep`, `restart`, `shut down`, `log out`, `dnd`, `night light`, `power menu` | system actions. Log out, restart and shut down ask for a second Return |
| anything else | the usual results plus a last row "Search the web for ..." |

Currency rates come from the free open endpoint of exchangerate-api.com
(<https://www.exchangerate-api.com>, "Rates By Exchange Rate API", updated once a
day). It is the only network request Spotlight makes: one small download at most
once per 24 hours, started when Spotlight opens, cached in
`~/.cache/macglass/spotlight-rates.json`. Without the cache, or offline, the
last saved rates are used. Turn it off with `currency=false`.

Optional settings go in `~/.config/macglass/spotlight.conf` (see
`spotlight.conf.example`): the fallback search engine (or `off`), your own search
keywords and the currency switch. Searches open in your default browser.
`make -C src test` runs the conversion tests.

## Calendar

Click the clock in the bar. `macglass-calendar` (C, GTK4, `src/calendar`) shows
a month grid with ISO week numbers, one colored dot per calendar under days that
have events, and the events of the selected day below it. It syncs your Google
calendars read only, through their secret iCal links, and keeps a local copy, so
it works offline.

Setup (the installer creates `config/macglass/calendar.conf` from
`calendar.conf.example`):

1. Google Calendar on the web, Settings, click a calendar in the left list,
   "Integrate calendar", copy "Secret address in iCal format".
2. Paste it into `~/.config/macglass/calendar.conf`, one group per calendar:

        [general]
        week_start=monday
        refresh_minutes=15

        [Personal]
        url=https://calendar.google.com/calendar/ical/.../private-.../basic.ics
        color=sage

        [Clients]
        url=webcal://...
        color=#039be5
        name=Clients

Google does not put calendar colors into the feed, so they are set here (hex or
a Google name: tomato flamingo tangerine banana sage basil peacock blueberry
lavender grape graphite; without a color the Google palette is cycled).

- `calendar.conf` is gitignored because the links are secrets. A fresh install
  needs them pasted again. The file is created with mode 600.
- The links never appear on a command line: `curl` reads them from a private
  temporary config file, and they are stripped from error messages.
- Copies live in `~/.cache/macglass/calendar/`. When the network is down the
  status line says "Offline" and shows the saved copy. Click the status line or
  press `r` to retry. It refreshes on open (if older than 2 minutes) and every
  `refresh_minutes`.
- Reminders: `macglass-calendar` stays resident and sends a desktop notification
  (through `notify-send`, so mako's Focus mode silences them) before timed
  events. Default is 10 minutes before. Set `reminders=15, 5, 0` under
  `[general]` (up to four values, minutes, `0` = at the start, `none` = off).
  A calendar can override it with its own `reminders=`, or opt out with
  `notify=false`. All-day events never remind. Each reminder fires once, also
  across restarts (`~/.cache/macglass/calendar/reminded`), and config changes
  are picked up within 30 seconds.
- Keys: arrows or h j k l move by day and week, PageUp/PageDown change month,
  Home or `t` is today, `r` syncs, Escape closes. The mouse wheel changes month.
- Recurring events (daily to yearly, BYDAY, EXDATE, moved or cancelled single
  instances), time zones and all-day or multi-day events are handled. `make -C src test`
  builds `build/ics_test FILE FROM TO` to list the events of a feed for debugging.

        macglass-calendar [toggle|preload|quit|sync]

Colors and spacing live in `config/macglass/calendar.css`. Without the binary
the bar falls back to the old eww calendar.

## Files

`macglass-files` (Super+E) is the file manager: native C and GTK4, no KDE and no
libadwaita. One resident process, so windows open instantly. It is also the
default folder handler (`xdg-open`, "show in folder" through the
`org.freedesktop.FileManager1` D-Bus name).

- Views: list, icons and Miller columns (Ctrl+1/2/3), tabs (Ctrl+T), sidebar
  with places, mounted drives (eject button) and Trash, info pane (Ctrl+I).
- Keys: Return opens, F2 renames, Ctrl+Shift+N new folder, Ctrl+Z undo,
  Ctrl+C/X/V, Delete trashes, Ctrl+L edits the path, Ctrl+F filters, Alt+arrows
  history, `j k h l` move. Menu or Shift+F10 opens the context menu.
- Copy, move, trash and delete run in the background with progress and cancel,
  and the last operations can be undone. Copying or moving a folder into one that
  already has a folder of that name merges them, all the way down: files that exist
  on one side only all survive, and files on both sides ask (skip, replace or
  rename, with a box to apply the choice to the rest). Undo only removes what the
  merge created.
- Drag and drop works inside Files and to other apps (GIMP and friends).
- Devices come from udisks2 and GVfs (`gvfs`, `gvfs-mtp`, `gvfs-smb`).
- Archives open like folders. Double click (or Return) on a zip, jar, war, apk, whl, xpi, vsix, tar,
  tar.gz, tar.bz2, tar.xz, tar.zst, 7z, rar, iso, deb, rpm, cab, cpio or `.daedalus` file and the tab
  shows what is inside; the path bar reads `Documents > project.zip > src`, and Up at the top
  goes to the folder the archive is in. Behind the scenes the archive is unpacked into a staging
  folder (`~/.local/state/macglass/archives`) and everything you already know (copy, move, rename,
  drag and drop, thumbnails, Quick Look) works on it. Zip family, tar family (keeping its
  compression) and 7z can be edited: changes are written back about 5 seconds after you stop
  changing things, and again on quit. Text files inside open in Neovim (so editing works with a
  plain double click); images and other files only preview with Space. rar, iso, deb, rpm, cab and
  cpio are browse only, as are archives with duplicate names, hard links, special files or names
  that would escape the folder (the status bar says why). Password protected archives are refused.
  Saving is built not to lose files: the new archive is written next to the old one, read back
  completely and compared with your files, the old archive is kept in
  `~/.local/share/macglass/archive-backups/` (newest 10 per archive), and only then is it swapped in with a
  single rename. If the archive was changed by something else while you edited, nothing is
  overwritten: your edits go to `name (edited).zip`. If Files is killed or the machine loses
  power, the unsaved edits stay in the staging folder and the next start offers to save them,
  keep them as a folder or set them aside. Zip entries are written deflated, so entries that were stored
  uncompressed become compressed, and signatures (jar, apk) no longer match after an edit.
  Extra extensions to try as archives go into `~/.config/macglass/archive-formats.conf`, one per
  line. `make archive-test` runs the archive tests (crash injection, random kills, hostile archives).
- Network: servers live in their own sidebar section below Devices. Ctrl+K or
  "Add Server..." opens the dialog: a display name, SFTP (over SSH) or FTP, address,
  port, user and an optional start folder. SFTP sign-in is one of: your ssh-agent and
  `~/.ssh` keys (like the ssh command), a private key file (the dialog lists the keys in
  `~/.ssh`), a key held by gpg-agent (any GPG key with an authentication subkey), or a
  password. Passwords and key passphrases can be saved, always encrypted with a GPG key
  you pick (`~/.local/share/macglass/files/secrets/*.gpg`); they are decrypted only when
  connecting, so gpg-agent's pinentry asks for that key's passphrase as usual. Leave the
  box empty to be asked on every connect. FTP is plain FTP (the dialog says so), with
  password or anonymous login; GVfs has no FTPS. "Copy public key" gives the line to
  put into the server's `~/.ssh/authorized_keys`. Unknown SFTP hosts ask before logging
  in, with the fingerprint, and "Cancel Login" is the default answer. Servers behave
  like folders: copy, move, rename, drag and drop and previews all work, and the
  context menu has Connect, Disconnect, Edit and Remove. Servers are not watched for
  changes, so Files reloads after your own operations (F5 for the rest). Saved servers
  are written to `~/.local/share/macglass/files/ssh_config` and one `Include` line is
  added at the top of `~/.ssh/config`, so `ssh macglass-<id>` also works (the id is
  shown in the Edit dialog). Nothing here is in this repo: servers and secrets stay on
  the machine. Needs `openssh`; `gnupg` for GPG features. For gpg-agent sign-in the
  agent must serve ssh: `systemctl --user enable --now gpg-agent-ssh.socket` (Files
  tries to start it and tells you if it cannot). Saved-password decryption needs a
  graphical pinentry (pinentry-gtk, -gnome3 or -qt) if your GPG key has a passphrase.
- Space is Quick Look: a large preview of images, RAW, video, PDF and text.
  Arrows or `j k h l` move through the folder, Space or Escape closes.
- Thumbnails for images, RAW (through exiftool or dcraw), video, PDF and
  anything with a `.thumbnailer` file; cached in `~/.cache/thumbnails`.
- Inside a git repository names get a colored `[U]` untracked, `[M]` modified,
  `[A]`/`[R]`/`[D]` staged or `[!]` conflict tag at the end, and the status bar
  shows the branch.
- Info pane (Ctrl+I): preview, permissions, camera, lens, ISO, aperture and GPS
  for photos (exiftool, "All metadata..." shows everything),
  codec and duration for media (ffprobe), and a Calculate button for folder size.
- Remove Metadata (context menu) strips EXIF, GPS, camera, author and the rest,
  recursively for folders, and cannot be undone. It keeps orientation, rotation and
  the color profile. Covered: jpg, png, tiff, webp, heic, avif, gif, mp4, mov and
  m4a (exiftool); mp3, flac, ogg, wav, mkv and webm (ffmpeg, no re-encoding); PDF
  (exiftool, then a qpdf rewrite, because exiftool alone only hides the old data);
  Word, Excel, PowerPoint and OpenDocument files (author, last editor, company,
  custom properties, comment and tracked change authors) and SVG, through
  `config/macglass/files-strip-docs.py`. RAW files are skipped on purpose: stripping
  one removes data the raw converter needs. Needs `perl-image-exiftool`, plus
  `ffmpeg`, `qpdf` and `python` for the parts that use them (install.sh installs all).
- Open With > Other (Ctrl+Shift+O) has its own app list with search. Type a
  command into the search to run any program, tick the box to make it the default.
- Open as Administrator (Ctrl+Shift+A, the context menu, or the button shown for
  a folder you cannot read) opens that folder in a separate window running as
  root, marked with a red Administrator badge. Failed copies or deletes for lack
  of permission offer it too. It has no Trash (Delete asks, then deletes for good)
  and opens text files in nvim in a terminal. Setup: `./install.sh native`
  installs a root-owned copy of the binary in `/usr/local/libexec` and a polkit
  action for it; re-run it after rebuilding to update that copy. The copy is
  deliberate: a polkit action pointing at a binary your user can write would let
  any program running as you gain root.
- State (view, sort, hidden files) is saved to `~/.local/state/macglass/files.ini`;
  colors and spacing live in `config/macglass/files.css`.

```
macglass-files [PATH ...]        open a window (several paths become tabs)
macglass-files --select FILE     open the folder of FILE with FILE selected
macglass-files preload | quit
```

`macglass-files --admin PATH` exists but is meant for pkexec (see above); it does
nothing special unless it runs as root.

## Qt and GTK apps

`./install.sh theme` sets up Qt apps (qt6ct + a Kvantum theme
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
    config/theme/macglass/   palette.toml, generate.py and accent.py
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
