# autologin.zsh: sourced from ~/.zprofile. On tty1, with no graphical session,
# start Hyprland. getty autologs in, Hyprland starts hyprlock first.
# Other ttys stay plain shells, so tty2 is always a way out.
if [[ -z $WAYLAND_DISPLAY && -z $DISPLAY && $(tty) == /dev/tty1 ]]; then
    if command -v start-hyprland >/dev/null 2>&1; then
        exec start-hyprland
    else
        exec Hyprland
    fi
fi
