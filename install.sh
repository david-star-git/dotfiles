#!/bin/bash

# =============================================================================
# install.sh - dotfiles installer
#
# Pure bash TUI, no external deps (no whiptail/dialog).
# Controls: up/down or j/k to navigate, Space to toggle, Enter to confirm, q quit.
#
# Repo layout this script assumes:
#   config/home/     - dotfiles that live directly in $HOME (.zshrc, .mbsyncrc...)
#   config/nvim/     - goes to ~/.config/nvim
#   config/tmux/     - goes to ~/.config/tmux
#   config/kitty/    - goes to ~/.config/kitty
#   config/neomutt/  - goes to ~/.config/neomutt
#   config/fastfetch/- goes to ~/.config/fastfetch
#   config/theme/    - Kvantum, GTK configs and .themes
#   config/hypr/     - goes to ~/.config/hypr (hyprland.lua, scripts/)
#   config/eww/      - goes to ~/.config/eww (bar + Control Center)
#   config/rofi/     - goes to ~/.config/rofi (Launchpad, fallback Spotlight)
#   config/macglass/ - goes to ~/.config/macglass (styles for src/)
#   src/             - C sources for Spotlight and the Control Panel
#   config/mako/     - goes to ~/.config/mako (notifications)
#   system/          - root-owned files: autologin, charge limit, sudoers
#   assets/          - default wallpaper, copied to ~/Pictures/Wallpapers
#   fonts/           - goes to ~/.fonts
#
# All configs are symlinked, never copied, so the repo is always the source
# of truth. Editing a config file edits the repo directly.
# =============================================================================

# -- Privilege check -----------------------------------------------------------
# Never run as root - sudo is called explicitly only where elevated access is
# actually required (pacman, sysctl, ufw, etc.).
if [ "$EUID" -eq 0 ]; then
    echo ""
    echo "  Do NOT run this script as root."
    echo "  Run as a normal user - sudo is used internally where needed."
    echo ""
    exit 1
fi

export ORIGINAL_USER="$USER"
export ORIGINAL_HOME="$HOME"

# Resolve the real path to the repo root, regardless of where the script is
# called from.
SCRIPT_DIR="$(dirname "$(realpath "$0")")"

# =============================================================================
# Colors
# =============================================================================

RESET="\033[0m"
BOLD="\033[1m"
DIM="\033[2m"
FG_WHITE="\033[97m"
FG_CYAN="\033[96m"
FG_GREEN="\033[92m"
FG_YELLOW="\033[93m"
FG_RED="\033[91m"
BG_SELECTED="\033[48;5;236m"

ok()   { echo -e "${FG_GREEN}  + $1${RESET}"; }
info() { echo -e "${FG_CYAN}  > $1${RESET}"; }
warn() { echo -e "${FG_YELLOW}  ! $1${RESET}"; }
err()  { echo -e "${FG_RED}  x $1${RESET}"; }

# =============================================================================
# Pure bash TUI checklist
# =============================================================================
# Renders a navigable checkbox list using only tput + bash builtins.
# No whiptail, dialog, or other external tools required.
#
# Usage:
#   tui_checklist RESULT_VAR "Title" "tag:description:on|off" ...
#
# After the function returns, RESULT_VAR is set to a space-separated string
# of the tags the user left toggled on, e.g. "zsh nvim kitty".

tui_checklist() {
    local result_var="$1"
    local title="$2"
    shift 2
    local -a items=("$@")

    local count=${#items[@]}
    local -a tags descs states

    # Parse each "tag:description:on|off" entry into three parallel arrays.
    for i in "${!items[@]}"; do
        IFS=':' read -r tags[$i] descs[$i] states[$i] <<< "${items[$i]}"
    done

    local cursor=0

    tput civis    # hide cursor while drawing
    tput smcup    # switch to alternate screen buffer (restores terminal on exit)

    # -- Draw function - redraws the entire screen on every keypress -----------
    _draw() {
        tput clear
        local COLUMNS; COLUMNS=$(tput cols 2>/dev/null || echo 80)
        local width=$(( COLUMNS < 70 ? COLUMNS : 70 ))
        local pad=$(( (width - ${#title} - 4) / 2 ))

        # Centered title box
        printf "\n${BOLD}${FG_CYAN}"
        printf "%${pad}s+"; printf '=%.0s' $(seq 1 $(( ${#title} + 2 ))); printf "+\n"
        printf "%${pad}s| %s |\n" "" "$title"
        printf "%${pad}s+"; printf '=%.0s' $(seq 1 $(( ${#title} + 2 ))); printf "+${RESET}\n\n"

        # Checklist rows
        for i in "${!tags[@]}"; do
            local box="${FG_RED}[ ]${RESET}"
            [[ "${states[$i]}" == "on" ]] && box="${FG_GREEN}[+]${RESET}"

            if [ "$i" -eq "$cursor" ]; then
                printf "${BG_SELECTED}${BOLD}${FG_WHITE}  > %b  %-14s  %s${RESET}\n" \
                    "$box" "${tags[$i]}" "${descs[$i]}"
            else
                printf "    %b  ${DIM}%-14s  %s${RESET}\n" \
                    "$box" "${tags[$i]}" "${descs[$i]}"
            fi
        done

        printf "\n${DIM}  up/down navigate   Space toggle   Enter confirm   q quit${RESET}\n"
    }

    # -- Key reader - handles multi-byte escape sequences for arrow keys -------
    _read_key() {
        local key seq
        IFS= read -rsn1 key
        # Arrow keys send a 3-byte escape sequence: ESC [ A/B/C/D
        if [[ "$key" == $'\x1b' ]]; then
            IFS= read -rsn2 -t 0.1 seq
            key="${key}${seq}"
        fi
        printf '%s' "$key"
    }

    # -- Main input loop -------------------------------------------------------
    while true; do
        _draw
        local key; key=$(_read_key)
        case "$key" in
            $'\x1b[A'|k) (( cursor > 0 )) && (( cursor-- )) ;;
            $'\x1b[B'|j) (( cursor < count - 1 )) && (( cursor++ )) ;;
            ' ')
                [[ "${states[$cursor]}" == "on" ]] \
                    && states[$cursor]="off" \
                    || states[$cursor]="on"
                ;;
            ''|$'\n') break ;;
            q|Q)
                tput rmcup; tput cnorm
                echo ""; echo "  Installation cancelled."; exit 0 ;;
        esac
    done

    tput rmcup
    tput cnorm

    # Build result string from all items still toggled on
    local result=""
    for i in "${!tags[@]}"; do
        [[ "${states[$i]}" == "on" ]] && result+="${tags[$i]} "
    done
    printf -v "$result_var" '%s' "${result% }"
}

# =============================================================================
# Utility helpers
# =============================================================================

# --- link ---
# Creates a symlink from src to dest, replacing anything already at dest.
# If src doesn't exist yet it's created as a directory.
link() {
    local src="$1" dest="$2"
    mkdir -p "$(dirname "$dest")"
    # An older install linked whole folders (for example ~/.config/qt6ct into the
    # repo). Linking a file inside such a folder would point it at itself.
    if [ -e "$src" ] && [ ! -L "$dest" ] && [ -e "$dest" ] \
        && [ "$(readlink -f "$src")" = "$(readlink -f "$dest")" ]; then
        warn "$dest already resolves to $src - skipped."
        return
    fi
    [ ! -e "$src" ] && { warn "Source $src missing - creating."; mkdir -p "$src"; }
    { [ -L "$dest" ] || [ -d "$dest" ] || [ -f "$dest" ]; } && rm -rf "$dest"
    ln -s "$src" "$dest"
    ok "Linked $(basename "$dest") > $src"
}

# --- link_home_files ---
# Links every file and directory inside config/home/ directly into $HOME.
# This handles all dotfiles that live at the root of the home directory
# (.zshrc, .mbsyncrc, .scripts, etc.) without hardcoding each filename.
# Adding a new dotfile to config/home/ is enough - no script changes needed.
link_home_files() {
    local home_config="$SCRIPT_DIR/config/home"
    if [ ! -d "$home_config" ]; then
        warn "config/home/ not found - skipping home dotfile links."
        return
    fi

    info "Linking config/home/* > $ORIGINAL_HOME/..."
    while IFS= read -r -d '' src; do
        local name; name=$(basename "$src")
        link "$src" "$ORIGINAL_HOME/$name"
    done < <(find "$home_config" -maxdepth 1 -mindepth 1 -print0)
}

# One unknown package name makes pacman abort the whole transaction, so on
# failure retry one by one and report what could not be installed.
pacman_install() {
    sudo pacman -S --noconfirm --needed "$@" && return 0
    warn "Bulk install failed, retrying one package at a time..."
    local pkg failed=()
    for pkg in "$@"; do
        sudo pacman -S --noconfirm --needed "$pkg" || failed+=("$pkg")
    done
    if [ "${#failed[@]}" -gt 0 ]; then
        warn "Not installed: ${failed[*]}"
        return 1
    fi
}

ensure_yay() {
    command -v yay &>/dev/null && { ok "yay already installed"; return; }
    info "Installing yay AUR helper..."
    sudo pacman -S --needed --noconfirm base-devel git
    local tmp; tmp=$(mktemp -d)
    git clone https://aur.archlinux.org/yay.git "$tmp"
    pushd "$tmp" >/dev/null || return; makepkg -si --noconfirm; popd >/dev/null || return
    rm -rf "$tmp"
    ok "yay installed"
}

yay_install() { ensure_yay; yay -S --noconfirm --needed "$@"; }

# =============================================================================
# Components
# =============================================================================

# --- zsh ---
# Installs zsh and its plugin ecosystem, then links all dotfiles from
# config/home/ into $HOME (which includes .zshrc, .scripts, and anything
# else living there). Sets zsh as the default login shell.
install_zsh() {
    info "Installing zsh..."
    pacman_install zsh zsh-syntax-highlighting zsh-autosuggestions \
        zsh-completions zsh-history-substring-search yt-dlp ffmpeg
    yay_install zsh-command-not-found-git
    link_home_files
    if [ "$SHELL" != "$(which zsh)" ]; then
        chsh -s "$(which zsh)"
        ok "Default shell set to zsh (takes effect on next login)"
    fi
    mkdir -p "$ORIGINAL_HOME/.config"
    link "$SCRIPT_DIR/config/zsh" "$ORIGINAL_HOME/.config/zsh"
    ok "zsh done"
}

# --- nvim ---
# Installs neovim, supporting CLI tools (fzf, ripgrep, etc.), and the
# Packer plugin manager. Runs PackerSync headlessly on first install so
# plugins are ready immediately without manually opening nvim.
install_nvim() {
    info "Installing neovim..."
    pacman_install neovim fzf bat ripgrep eza lazygit wl-clipboard xclip
    mkdir -p "$ORIGINAL_HOME/.config"
    link "$SCRIPT_DIR/config/nvim" "$ORIGINAL_HOME/.config/nvim"

    local packer="$ORIGINAL_HOME/.local/share/nvim/site/pack/packer/start/packer.nvim"
    if [ ! -d "$packer" ]; then
        info "Cloning Packer plugin manager..."
        git clone --depth 1 https://github.com/wbthomason/packer.nvim "$packer"
        ok "Packer cloned"
    fi

    info "Syncing plugins headlessly - this may take a moment..."
    nvim --headless -c 'autocmd User PackerComplete quitall' -c 'PackerSync' 2>/dev/null
    ok "nvim done"
}

# --- tmux ---
# Installs tmux and TPM (Tmux Plugin Manager). Plugins defined in tmux.conf
# are installed on first tmux launch via TPM (Prefix+I to trigger manually).
install_tmux() {
    info "Installing tmux..."
    pacman_install tmux
    mkdir -p "$ORIGINAL_HOME/.config"
    link "$SCRIPT_DIR/config/tmux" "$ORIGINAL_HOME/.config/tmux"

    local tpm="$ORIGINAL_HOME/.tmux/plugins/tpm"
    if [ ! -d "$tpm" ]; then
        info "Cloning TPM..."
        mkdir -p "$ORIGINAL_HOME/.tmux/plugins"
        git clone https://github.com/tmux-plugins/tpm "$tpm"
        ok "TPM cloned - press Prefix+I inside tmux to install plugins"
    fi
    ok "tmux done"
}

# --- kitty ---
# Installs kitty terminal emulator and links its config from the repo.
# Kitty reloads config live with Ctrl+Shift+F5 - no restart needed.
# Supports inline images via: kitty +kitten icat <file>
install_kitty() {
    info "Installing kitty..."
    pacman_install kitty
    mkdir -p "$ORIGINAL_HOME/.config"
    link "$SCRIPT_DIR/config/kitty" "$ORIGINAL_HOME/.config/kitty"
    ok "kitty done"
}

# =============================================================================
# Mailing list installer - sourced by install.sh
#
# Provides install_mailing_list() which creates the Maildir structure and
# links the neomutt config for a single mailing list.
#
# Usage (in install.sh or called directly):
#   install_mailing_list "AUR"           - sets up ~/Mail/AUR
#   install_mailing_list "OssSecurity"   - sets up ~/Mail/OssSecurity
#   install_mailing_list "Arch"          - sets up ~/Mail/Arch
#
# To add a new mailing list to the system:
#   1. Create config/neomutt/lists/<name>.muttrc in the repo.
#   2. Add a sort_mail rule in config/home/.scripts/mailsort.sh.
#   3. Call install_mailing_list "<name>" from the relevant install block.
#      The name must match the Maildir folder used in mailsort.sh exactly.
# =============================================================================

# --- install_mailing_list ---
# Creates the three standard Maildir subdirectories for a mailing list folder.
# Maildir requires new/, cur/, and tmp/ to exist - without them mbsync and
# neomutt will refuse to use the folder.
#
# This function is idempotent - safe to run multiple times.
install_mailing_list() {
    local name="$1"   # folder name under ~/Mail/, e.g. "AUR"
    local dir="$ORIGINAL_HOME/Mail/$name"

    info "Setting up Maildir for list: $name"
    mkdir -p "$dir"/{new,cur,tmp}
    ok "Maildir created: ~/Mail/$name"
}

# --- install_neomutt (extended version) ---
# Drop this into install.sh in place of the existing install_neomutt().
# Adds list Maildir setup and mailsort installation on top of the base config.
install_neomutt() {
    info "Installing neomutt mail stack..."
    pacman_install neomutt isync msmtp gnupg pass notmuch w3m poppler urlscan

    info "Linking neomutt config..."
    mkdir -p "$ORIGINAL_HOME/.config"
    link "$SCRIPT_DIR/config/neomutt" "$ORIGINAL_HOME/.config/neomutt"

    # .mbsyncrc and other home dotfiles come from config/home/
    link_home_files

    # local.muttrc holds machine-specific settings and is gitignored.
    # Create it empty so neomutt's source directive doesn't error on startup.
    local local_rc="$SCRIPT_DIR/config/neomutt/local.muttrc"
    [ ! -f "$local_rc" ] && { touch "$local_rc"; ok "Created empty local.muttrc"; }

    # Ensure the lists/ directory exists inside the neomutt config so the
    # wildcard source in neomuttrc doesn't produce an error on a fresh install.
    mkdir -p "$SCRIPT_DIR/config/neomutt/lists"

    # -- Mailing list Maildir setup --------------------------------------------
    # Add a call here for every mailing list you're subscribed to.
    # The folder name must match what mailsort.sh uses in its sort_mail calls.
    install_mailing_list "AUR"
    install_mailing_list "OssSecurity"
    install_mailing_list "Arch"

    # -- mailsort --------------------------------------------------------------
    # mailsort.sh lives in config/home/.scripts/ which link_home_files already
    # symlinks wholesale to ~/.scripts/. No separate link is needed here -
    # just ensure the script is executable in the repo so it works through
    # the symlink.
    chmod +x "$SCRIPT_DIR/config/home/.scripts/mailsort.sh"
    ok "mailsort installed"

    ok "neomutt done"
}

# Regenerates every themed file from palette.toml and the saved accent. The
# generated files are build output (the accent follows the wallpaper), so an
# older checkout that still tracks them gets them removed from the index once.
gen_palette() {
    python3 "$SCRIPT_DIR/config/theme/macglass/generate.py" --quiet >/dev/null && ok "palette generated"
    if command -v git >/dev/null 2>&1 && git -C "$SCRIPT_DIR" rev-parse --git-dir >/dev/null 2>&1; then
        local f tracked=()
        while IFS= read -r f; do
            git -C "$SCRIPT_DIR" ls-files --error-unmatch -- "$f" >/dev/null 2>&1 && tracked+=("$f")
        done < <(python3 "$SCRIPT_DIR/config/theme/macglass/generate.py" --list-outputs)
        if [ "${#tracked[@]}" -gt 0 ]; then
            git -C "$SCRIPT_DIR" rm --cached -q -- "${tracked[@]}"
            warn "Generated theme files are no longer tracked. Commit once: git commit -m 'untrack generated theme files'"
        fi
    fi
}

# --- theme ---
# Links Kvantum (Qt theming engine), GTK 3 and GTK 4 themes, the WhiteSur
# GTK/icon/cursor theme, the shared color palette, and the fonts directory.
# Runs fc-cache to register new fonts immediately without a logout.
#
# Theme: macglass (graphite + System Green). Colors come from
# config/theme/macglass/palette.toml; generate.py writes the kdeglobals, qt6ct
# scheme and GTK css, and kvantum.py builds the Kvantum theme from KvFlat.
# WhiteSur icons and cursors come from the AUR.
install_theme() {
    info "Installing theme..."
    pacman_install kvantum qt6ct nwg-look kded
    # An older installer left dangling links here. They block the AUR packages
    # ("exists in filesystem"), so remove them when they point into this repo.
    local stale target
    for stale in /usr/share/icons/WhiteSur /usr/share/icons/WhiteSur-dark; do
        if [ -L "$stale" ]; then
            target="$(readlink "$stale")"
            case "$target" in
                "$SCRIPT_DIR"/*|*/config/theme/icons/*) sudo rm -f "$stale" && ok "Removed stale link $stale" ;;
            esac
        fi
    done
    yay_install whitesur-icon-theme whitesur-cursor-theme-git \
        || warn "WhiteSur icons or cursors failed to install (AUR). Retry: yay -S whitesur-icon-theme whitesur-cursor-theme-git"

    local cfg="$ORIGINAL_HOME/.config"
    mkdir -p "$cfg" "$ORIGINAL_HOME/.local/share" "$ORIGINAL_HOME/.cache/macglass"

    # Clean up what the older installer left behind: whole-folder links into the
    # repo, and a self-referencing qt6ct/colors link.
    local legacy
    for legacy in "$cfg/qt6ct" "$cfg/Kvantum"; do
        [ -L "$legacy" ] && rm -f "$legacy"
    done
    [ -L "$SCRIPT_DIR/config/theme/qt6ct/colors" ] && rm -f "$SCRIPT_DIR/config/theme/qt6ct/colors"
    mkdir -p "$SCRIPT_DIR/config/theme/qt6ct/colors"

    info "Generating theme files..."
    gen_palette

    link "$SCRIPT_DIR/fonts"                       "$ORIGINAL_HOME/.fonts"
    link "$SCRIPT_DIR/config/theme/environment.d"  "$cfg/environment.d"
    link "$SCRIPT_DIR/config/theme/gtk-3.0"        "$cfg/gtk-3.0"
    link "$SCRIPT_DIR/config/theme/gtk-4.0"        "$cfg/gtk-4.0"
    link "$SCRIPT_DIR/config/theme/kdeglobals"     "$cfg/kdeglobals"

    # qt6ct: the color scheme is linked from the repo. qt6ct.conf is written here
    # because it needs absolute paths.
    mkdir -p "$cfg/qt6ct"
    link "$SCRIPT_DIR/config/theme/qt6ct/colors"   "$cfg/qt6ct/colors"
    cat > "$cfg/qt6ct/qt6ct.conf" <<QT6CT
[Appearance]
color_scheme_path=$cfg/qt6ct/colors/macglass.conf
custom_palette=true
icon_theme=WhiteSur-dark
standard_dialogs=default
style=kvantum

[Fonts]
fixed="MonoLisa,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1"
general="Inter,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1"

[Interface]
activate_item_on_single_click=1
buttonbox_layout=0
cursor_flash_time=1000
dialog_buttons_have_icons=1
double_click_interval=400
gui_effects=@Invalid()
keyboard_scheme=2
menus_have_icons=true
show_shortcuts_in_context_menus=true
stylesheets=@Invalid()
toolbutton_style=4
underline_shortcut=1
wheel_scroll_lines=3
QT6CT
    ok "qt6ct configured"

    # Kvantum: macglass is built from the installed KvFlat theme plus the palette.
    if python3 "$SCRIPT_DIR/config/theme/macglass/kvantum.py" "$cfg/Kvantum"; then
        ok "Kvantum theme macglass installed"
    else
        warn "Kvantum theme not built. Qt apps keep the default style."
    fi

    info "Refreshing font cache..."
    fc-cache -f "$ORIGINAL_HOME/.fonts" 2>/dev/null
    ok "theme done"
}

# --- security ---
# Hardens the system in three layers:
#   1. UFW firewall  - deny all inbound by default, allow all outbound
#   2. sysctl        - kernel and network hardening parameters
#   3. Tor           - local SOCKS5 proxy on 127.0.0.1:9050
#
# Also disables services that widen the attack surface unnecessarily:
# avahi (mDNS), cups (printing), sshd. Bluetooth stays on for the Control Center.
# Re-enable any of them manually with: sudo systemctl enable --now <name>
install_security() {
    info "Installing security packages..."
    pacman_install ufw tor torsocks
    yay_install aide

    info "Configuring UFW firewall..."
    # Drop all unsolicited inbound connections. Outbound is unrestricted.
    # To open a specific port later: sudo ufw allow 22/tcp
    sudo ufw default deny incoming
    sudo ufw default allow outgoing
    sudo ufw enable
    sudo systemctl enable --now ufw
    ok "UFW enabled and set to start on boot"

    info "Disabling unused/risky services..."
    for svc in avahi-daemon cups sshd; do
        systemctl is-enabled "$svc" &>/dev/null && \
            sudo systemctl disable --now "$svc" && ok "Disabled $svc"
    done

    info "Applying sysctl hardening..."
    sudo tee /etc/sysctl.d/99-hardening.conf >/dev/null <<'EOF'
# Hide kernel symbol addresses from all users including root
kernel.kptr_restrict = 2
# Restrict dmesg output to root only
kernel.dmesg_restrict = 1
# Reverse path filtering - drop packets whose source has no return route
# through the interface they arrived on (prevents IP spoofing)
net.ipv4.conf.all.rp_filter = 1
net.ipv4.conf.default.rp_filter = 1
# Reject ICMP redirect messages - prevents route table poisoning
net.ipv4.conf.all.accept_redirects = 0
net.ipv6.conf.all.accept_redirects = 0
net.ipv4.conf.all.send_redirects = 0
# Full address space layout randomization
kernel.randomize_va_space = 2
# Prevent TOCTOU race attacks via hardlinks and symlinks
fs.protected_hardlinks = 1
fs.protected_symlinks = 1
EOF
    sudo sysctl --system >/dev/null
    ok "sysctl hardening applied"

    info "Configuring Tor..."
    # Local-only SOCKS5 proxy - not exposed to the network.
    # Use: torsocks <command>  or point apps at 127.0.0.1:9050
    sudo tee /etc/tor/torrc >/dev/null <<'EOF'
SocksPort 9050
SocksListenAddress 127.0.0.1
EOF
    ok "Tor configured (start manually: sudo systemctl start tor)"
    ok "security done"
}

# --- fastfetch ---
# Installs fastfetch and links its config directory from the repo.
install_fastfetch() {
    info "Installing fastfetch..."
    pacman_install fastfetch
    mkdir -p "$ORIGINAL_HOME/.config"
    link "$SCRIPT_DIR/config/fastfetch" "$ORIGINAL_HOME/.config/fastfetch"
    ok "fastfetch done"
}

# --- vlc ---
# Installs VLC and required plugins for h264/h265/mpeg2/mkv/subtitle support.
install_vlc() {
    info "Installing VLC..."
    pacman_install vlc vlc-plugin-ffmpeg vlc-plugin-mpeg2 vlc-plugin-matroska vlc-plugin-dvd vlc-plugin-freetype vlc-plugin-ass
    ok "VLC done"
}

# --- helpers used by the macglass components ---------------------------------

# ensure_line FILE LINE: append LINE to FILE unless it is already there.
ensure_line() {
    local file="$1" line="$2"
    touch "$file"
    grep -qxF "$line" "$file" || printf '%s\n' "$line" >> "$file"
}

# rofi 2.x has native Wayland support; older setups need the rofi-wayland fork.
install_rofi() {
    local major
    major="$(pacman -Si rofi 2>/dev/null | awk '/^Version/ { split($3, v, "."); print v[1]; exit }')"
    if [ "${major:-0}" -ge 2 ]; then
        info "Installing rofi..."
        pacman_install rofi
    else
        info "Installing rofi (wayland fork)..."
        yay_install rofi-wayland
    fi
    # Optional calculator for Spotlight. Not fatal if it is unavailable.
    pacman_install libqalculate 2>/dev/null || true
    yay_install rofi-calc 2>/dev/null || warn "rofi-calc not installed (Spotlight works without the calculator)"
}

# --- hyprland ---
# Compositor, lock/idle/night-light daemons, portals, clipboard, wallpaper
# daemon and the tools the session scripts call. Config lives in config/hypr
# (hyprland.lua plus scripts/), config/rofi and config/mako.
install_hyprland() {
    info "Installing Hyprland stack..."
    pacman_install hyprland hyprlock hypridle hyprsunset hyprpolkitagent \
        xdg-desktop-portal-hyprland hyprcursor awww cliphist grim slurp wl-clipboard \
        libnotify playerctl inotify-tools imagemagick fd papirus-icon-theme \
        tesseract tesseract-data-eng mako python
    install_rofi

    info "Generating palette outputs..."
    gen_palette

    info "Making scripts executable..."
    chmod +x "$SCRIPT_DIR"/config/hypr/scripts/*.sh \
             "$SCRIPT_DIR"/config/eww/scripts/*.sh \
             "$SCRIPT_DIR"/config/rofi/scripts/*.sh \
             "$SCRIPT_DIR"/config/kitty/shell.sh 2>/dev/null

    info "Linking hyprland, rofi and mako config..."
    mkdir -p "$ORIGINAL_HOME/.config"
    link "$SCRIPT_DIR/config/hypr" "$ORIGINAL_HOME/.config/hypr"
    link "$SCRIPT_DIR/config/rofi" "$ORIGINAL_HOME/.config/rofi"
    link "$SCRIPT_DIR/config/mako" "$ORIGINAL_HOME/.config/mako"

    # Wallpapers: a real folder (not a link), seeded with the default image.
    # Drop more images in and the watcher offers to use them.
    info "Setting up wallpaper folder..."
    mkdir -p "$ORIGINAL_HOME/Pictures/Wallpapers" "$ORIGINAL_HOME/.cache/awww" "$ORIGINAL_HOME/.cache/hypr"
    cp -n "$SCRIPT_DIR"/assets/wallpapers/* "$ORIGINAL_HOME/Pictures/Wallpapers/" 2>/dev/null
    ok "Wallpapers: ~/Pictures/Wallpapers"

    ok "hyprland done"
}

# --- eww bar ---
# eww draws the top bar, the Control Center and the calendar. The scripts in
# config/eww/scripts read NetworkManager, ModemManager, BlueZ, PipeWire and
# power-profiles-daemon, so those are installed and enabled here.
install_eww() {
    info "Installing eww bar stack..."
    yay_install eww-git wlogout

    pacman_install \
        pipewire pipewire-pulse wireplumber \
        networkmanager modemmanager \
        bluez bluez-utils \
        power-profiles-daemon brightnessctl upower \
        iptables rfkill \
        jq socat vnstat \
        python-gobject pamixer \
        gtk-layer-shell gtk4-layer-shell \
        ttf-nerd-fonts-symbols-mono inter-font

    info "Enabling services..."
    for svc in NetworkManager ModemManager bluetooth power-profiles-daemon vnstat; do
        sudo systemctl enable --now "$svc" \
            && ok "Enabled $svc" \
            || warn "Could not enable $svc"
    done

    info "Linking eww config..."
    mkdir -p "$ORIGINAL_HOME/.config"
    link "$SCRIPT_DIR/config/eww" "$ORIGINAL_HOME/.config/eww"
    link "$SCRIPT_DIR/config/wlogout" "$ORIGINAL_HOME/.config/wlogout"

    ok "eww bar done"
}

# Files as the default folder handler: desktop entry, the FileManager1 D-Bus
# service (so "show in folder" from browsers and other apps opens it) and
# the inode/directory association.
install_files_integration() {
    local apps="$ORIGINAL_HOME/.local/share/applications"
    local dbus="$ORIGINAL_HOME/.local/share/dbus-1/services"

    mkdir -p "$apps" "$dbus"
    # absolute path: the Hyprland session does not have ~/.local/bin on PATH
    sed "s|@BIN@|$ORIGINAL_HOME/.local/bin|" "$SCRIPT_DIR/config/applications/dev.macglass.Files.desktop" \
        > "$apps/dev.macglass.Files.desktop"
    sed "s|@BIN@|$ORIGINAL_HOME/.local/bin|" \
        "$SCRIPT_DIR/config/dbus-services/org.freedesktop.FileManager1.service.in" \
        > "$dbus/org.freedesktop.FileManager1.service"
    update-desktop-database "$apps" 2>/dev/null || true
    xdg-mime default dev.macglass.Files.desktop inode/directory \
        && ok "Files is now the default folder handler" \
        || warn "Could not set the default folder handler"
    install_files_admin
}

# "Open as Administrator" in Files. The helper is a root-owned COPY of the
# binary and the polkit action points at that copy, never at the user-writable
# one: pkexec would otherwise run whatever your user can write to as root.
# Re-run install.sh to update the helper after a rebuild.
install_files_admin() {
    local helper=/usr/local/libexec/macglass-files-admin
    local policy=/usr/share/polkit-1/actions/dev.macglass.files.policy

    pacman_install polkit 2>/dev/null || true
    if sudo install -Dm755 "$ORIGINAL_HOME/.local/bin/macglass-files" "$helper" \
        && sed "s|@HELPER@|$helper|" "$SCRIPT_DIR/config/polkit/dev.macglass.files.policy.in" \
            | sudo tee "$policy" >/dev/null; then
        ok "Files can open folders as Administrator (polkit, helper in /usr/local/libexec)"
    else
        warn "Could not install the Administrator helper (Files still works without it)"
    fi
}

# --- native shell (Spotlight, Control Panel, Calendar, Files; C and GTK4) ---
# Sources live in src/. They are compiled here and installed to ~/.local/bin.
# Build output stays in src/build (git ignores it). The look comes from the
# stylesheets in config/macglass, so restyling needs no rebuild.
install_native() {
    info "Installing build tools and GTK4 libraries..."
    pacman_install base-devel pkgconf gtk4 gtk4-layer-shell json-glib \
        wl-clipboard cliphist playerctl fd curl \
        gvfs gvfs-mtp gvfs-smb udisks2 xdg-utils shared-mime-info
    # Thumbnails and archives for Files. Optional: Files still works without them.
    pacman_install ffmpegthumbnailer poppler libarchive perl-image-exiftool git qpdf python ffmpeg openssh gnupg 2>/dev/null \
        || warn "Some optional Files helpers were not installed (video/RAW thumbnails, archives, metadata removal, SFTP servers)"

    info "Generating palette outputs..."
    gen_palette

    info "Linking macglass styles..."
    mkdir -p "$ORIGINAL_HOME/.config" "$ORIGINAL_HOME/.local/bin"
    link "$SCRIPT_DIR/config/macglass" "$ORIGINAL_HOME/.config/macglass"
    chmod +x "$SCRIPT_DIR"/config/eww/scripts/*.sh "$SCRIPT_DIR"/config/hypr/scripts/*.sh 2>/dev/null

    info "Compiling src/ (spotlight, control_panel, calendar, files)..."
    if make -C "$SCRIPT_DIR/src" PREFIX="$ORIGINAL_HOME/.local" install; then
        ok "Installed macglass-spotlight, macglass-control-panel, macglass-calendar and macglass-files to ~/.local/bin"
        # Restart the resident copies so a rebuild takes effect now.
        local b
        for b in macglass-spotlight macglass-control-panel macglass-calendar macglass-files; do
            "$ORIGINAL_HOME/.local/bin/$b" quit >/dev/null 2>&1
            pkill -f "/$b" 2>/dev/null
        done
        ok "Old panels stopped; run Super+D / Super+. or relogin to start the new build"
        install_files_integration
        # The calendar links are secrets, so calendar.conf is not in git.
        local conf="$SCRIPT_DIR/config/macglass/calendar.conf"
        if [ ! -e "$conf" ]; then
            cp "$SCRIPT_DIR/config/macglass/calendar.conf.example" "$conf"
            chmod 600 "$conf"
            warn "Calendar: paste your secret iCal links into ~/.config/macglass/calendar.conf"
        fi
    else
        warn "Build failed. The rofi Spotlight and eww Control Center keep working as fallback."
    fi
    ok "native shell done"
}

# --- session ---
# Autologin on tty1 straight into Hyprland, which starts hyprlock first. The
# disk is unlocked by LUKS at boot, so this is the second gate. tty2 stays a
# normal login. Replaces a display manager (SDDM is disabled if enabled).
install_session() {
    info "Setting up autologin..."
    local dm
    for dm in sddm gdm lightdm greetd; do
        if systemctl is-enabled "$dm" &>/dev/null; then
            sudo systemctl disable "$dm" && ok "Disabled $dm (takes effect on reboot)"
        fi
    done

    sudo mkdir -p /etc/systemd/system/getty@tty1.service.d
    sed "s/__USER__/$ORIGINAL_USER/" "$SCRIPT_DIR/system/getty-autologin.conf.in" \
        | sudo tee /etc/systemd/system/getty@tty1.service.d/autologin.conf >/dev/null
    sudo install -Dm644 "$SCRIPT_DIR/system/logind-macglass.conf" /etc/systemd/logind.conf.d/macglass.conf
    sudo systemctl daemon-reload
    ok "getty autologin for $ORIGINAL_USER on tty1"

    ensure_line "$ORIGINAL_HOME/.zprofile" '[ -r ~/.config/hypr/autologin.zsh ] && source ~/.config/hypr/autologin.zsh'
    ok "$ORIGINAL_HOME/.zprofile starts Hyprland on tty1"
    ok "session done (reboot to try it)"
}

# --- power ---
# power-profiles-daemon for Saver/Balanced/Performance, plus a ThinkPad charge
# limit for both batteries. The helper is COPIED to /usr/local/bin as root,
# never symlinked: sudo runs it as root without a password, so it must not be
# writable by your user.
install_power() {
    info "Installing power management..."
    if pacman -Q tlp &>/dev/null; then
        warn "TLP is installed and conflicts with power-profiles-daemon."
        warn "Remove it with: sudo pacman -Rns tlp   (then re-run this step)"
    fi
    pacman_install power-profiles-daemon
    sudo systemctl enable --now power-profiles-daemon

    sudo install -Dm755 -o root -g root "$SCRIPT_DIR/system/macglass-charge-limit" /usr/local/bin/macglass-charge-limit
    [ -e /etc/macglass/charge.conf ] || sudo install -Dm644 "$SCRIPT_DIR/system/charge.conf" /etc/macglass/charge.conf
    sudo install -Dm644 "$SCRIPT_DIR/system/macglass-charge-limit.service" /etc/systemd/system/macglass-charge-limit.service
    sudo install -Dm644 "$SCRIPT_DIR/system/99-macglass-battery.rules" /etc/udev/rules.d/99-macglass-battery.rules

    local tmp; tmp="$(mktemp)"
    sed "s/__USER__/$ORIGINAL_USER/" "$SCRIPT_DIR/system/sudoers-macglass.in" > "$tmp"
    if sudo visudo -cf "$tmp" >/dev/null; then
        sudo install -m440 -o root -g root "$tmp" /etc/sudoers.d/macglass
        ok "sudoers rule installed (charge limit only)"
    else
        err "sudoers file failed validation, not installed"
    fi
    rm -f "$tmp"

    sudo systemctl daemon-reload
    sudo udevadm control --reload
    sudo systemctl enable --now macglass-charge-limit.service \
        && ok "Charge limit applied ($(sudo /usr/local/bin/macglass-charge-limit status))" \
        || warn "Charge limit service failed (check: journalctl -u macglass-charge-limit)"
    ok "power done"
}

# --- fingerprint (optional) ---
# The T480's Synaptics 06cb:009a reader is not supported by stock libfprint.
# python-validity (AUR) plus open-fprintd drive it. hyprlock talks to fprintd
# over D-Bus, so no PAM edits are needed. Enroll afterwards with:
#   fprintd-enroll
install_fingerprint() {
    info "Installing fingerprint support (python-validity)..."
    if pacman -Q fprintd &>/dev/null; then
        warn "Stock fprintd conflicts with open-fprintd. Remove it: sudo pacman -Rns fprintd"
    fi
    yay_install python-validity open-fprintd fprintd-clients
    for svc in python3-validity open-fprintd; do
        sudo systemctl enable --now "$svc" \
            && ok "Enabled $svc" \
            || warn "Could not enable $svc (check the AUR package for the current unit names)"
    done
    ok "fingerprint installed. Enroll with: fprintd-enroll"
}

# --- extras ---
# LibreWolf and Vesktop themes, and the zsh prompt. LibreWolf needs a profile
# to exist: start it once, close it, then run this step again.
install_extras() {
    info "Installing app themes..."
    yay_install librewolf-bin vesktop-bin
    gen_palette

    # LibreWolf keeps its profile in ~/.librewolf, or under ~/.config/librewolf
    # on newer builds. Take the most recently used profile (newest prefs.js).
    local root best="" newest=0 pj mtime
    for root in "$ORIGINAL_HOME/.librewolf" "$ORIGINAL_HOME/.config/librewolf/librewolf" "$ORIGINAL_HOME/.config/librewolf"; do
        [ -d "$root" ] || continue
        while IFS= read -r pj; do
            mtime="$(stat -c %Y "$pj")"
            if [ "$mtime" -gt "$newest" ]; then newest="$mtime"; best="${pj%/prefs.js}"; fi
        done < <(find "$root" -maxdepth 2 -name prefs.js 2>/dev/null)
    done
    if [ -n "$best" ]; then
        mkdir -p "$best/chrome"
        local f
        for f in userChrome.css userContent.css palette.css; do
            ln -sfn "$SCRIPT_DIR/config/librewolf/$f" "$best/chrome/$f"
        done
        # A real file, not a link: it needs the absolute path of the start page.
        local ov
        ov="$(dirname "$best")/librewolf.overrides.cfg"
        rm -f "$ov"
        sed "s|@HOME@|$ORIGINAL_HOME|g" "$SCRIPT_DIR/config/librewolf/librewolf.overrides.cfg.in" > "$ov"
        ok "LibreWolf themed, start page set (profile $best). Restart LibreWolf."
    else
        warn "No LibreWolf profile found (looked in ~/.librewolf and ~/.config/librewolf)."
        warn "Start LibreWolf once, close it, then re-run 'extras'. Or tell me: find ~ -maxdepth 4 -name prefs.js"
    fi

    mkdir -p "$ORIGINAL_HOME/.config/vesktop/themes"
    ln -sfn "$SCRIPT_DIR/config/vesktop/themes/macglass.theme.css" "$ORIGINAL_HOME/.config/vesktop/themes/macglass.theme.css"
    ok "Vesktop theme linked (enable 'macglass' in Vesktop > Themes)"

    ensure_line "$ORIGINAL_HOME/.zshrc" '[ -r ~/.config/zsh/prompt-macglass.zsh ] && source ~/.config/zsh/prompt-macglass.zsh'
    ok "zsh prompt enabled"
    ok "extras done"
}

# =============================================================================
# Main
# =============================================================================

main() {
    local selected=""

    # Security and neomutt default to off - they need manual configuration
    # after install and can break things if applied blindly on a new machine.
    tui_checklist selected "dotfiles installer" \
        "zsh:zsh + plugins + default shell:on" \
        "nvim:neovim + packer + plugins:on" \
        "tmux:tmux + TPM:on" \
        "kitty:kitty terminal:on" \
        "theme:Kvantum + GTK + fonts:on" \
        "hyprland:Hyprland, lock, idle, rofi, wallpapers:on" \
        "eww:eww bar + calendar + services:on" \
        "native:Spotlight + Control Panel (C, GTK4):on" \
        "session:tty1 autologin into the lock screen:on" \
        "power:power profiles + battery charge limit:on" \
        "extras:LibreWolf, Vesktop, zsh prompt:on" \
        "fastfetch:fastfetch system info:on" \
        "fingerprint:T480 fingerprint reader (AUR, optional):off" \
        "neomutt:neomutt + full mail stack:off" \
        "security:UFW + sysctl + Tor:off" \
        "vlc:VLC media player:off"

    if [ -z "$selected" ]; then
        echo ""; warn "Nothing selected - nothing to do."; exit 0
    fi

    echo ""
    echo -e "${BOLD}${FG_CYAN}==========================================${RESET}"
    echo -e "${BOLD}  Installing: ${FG_WHITE}$selected${RESET}"
    echo -e "${BOLD}${FG_CYAN}==========================================${RESET}"
    echo ""

    # Full upgrade first. Installing packages against a newer package database
    # than the installed system (a partial upgrade) breaks programs with
    # "cannot open shared object file" errors.
    info "Updating system packages..."
    sudo pacman -Syu --noconfirm

    # Order matters: theme before hyprland (fonts), eww before security.
    # Match whole words, "power" must not trigger on other tags.
    has() { [[ " $selected " == *" $1 "* ]]; }
    has zsh         && install_zsh
    has nvim        && install_nvim
    has tmux        && install_tmux
    has kitty       && install_kitty
    has theme       && install_theme
    has hyprland    && install_hyprland
    has eww         && install_eww
    has native      && install_native
    has session     && install_session
    has power       && install_power
    has fingerprint && install_fingerprint
    has extras      && install_extras
    has fastfetch   && install_fastfetch
    has neomutt     && install_neomutt
    has security    && install_security
    has vlc         && install_vlc

    echo ""
    echo -e "${BOLD}${FG_CYAN}==========================================${RESET}"
    ok "All done. Reboot to land on the lock screen. Check the setup with: scripts/doctor.sh"
    echo -e "${BOLD}${FG_CYAN}==========================================${RESET}"
    echo ""
}

main "$@"
