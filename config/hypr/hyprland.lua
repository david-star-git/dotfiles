-- =============================================================================
-- hyprland.lua : macglass rice for the ThinkPad T480 (Hyprland 0.56 and newer)
--
-- Layout of this file:
--   1. palette (generated)      4. look: gaps, borders, blur, shadows
--   2. helpers                  5. motion: Apple springs
--   3. monitor, env, input      6. rules, binds, autostart
--
-- Check it without logging out:
--   Hyprland --verify-config -c ~/.config/hypr/hyprland.lua
-- =============================================================================

local terminal = "kitty"
local mainMod  = "SUPER"

-- ---------------------------------------------------------------- 1. palette
-- Values come from config/theme/macglass/palette.toml. Do not edit by hand,
-- run config/theme/macglass/generate.py instead.
-- BEGIN PALETTE
local P = {
    bg            = "#1a1a1c",
    border_idle   = "rgba(ffffff17)",
    border_active = "rgba(ffffff42)",
    shadow        = 0x73000000,
    window_opacity         = 0.84,
    window_opacity_battery = 0.92,
    gaps_in   = 6,
    gaps_out  = 12,
    rounding  = 12,
    bar_height = 34,
}
-- END PALETTE

-- --------------------------------------------------------------- 2. helpers
-- Home directory, guarded in case the Lua environment has no os library.
local HOME = "~"
pcall(function() HOME = os.getenv("HOME") or "~" end)

-- Power state is written by scripts/power-mode.sh and read on every reload.
-- "battery" selects lighter effects, anything else selects full glass.
local function power_mode()
    local ok, mode = pcall(function()
        local f = io.open(HOME .. "/.cache/hypr/power-mode", "r")
        if not f then return "ac" end
        local line = f:read("*l")
        f:close()
        return line or "ac"
    end)
    return ok and mode or "ac"
end
local lean = (power_mode() == "battery")

-- Apple describes a spring by response (seconds) and damping ratio.
-- Hyprland wants mass, stiffness and dampening, so convert once here:
--   stiffness = (2 pi / response)^2      dampening = 2 * ratio * (2 pi / response)
local function spring(response, ratio)
    local w = 2 * math.pi / response
    return { type = "spring", mass = 1, stiffness = w * w, dampening = 2 * ratio * w }
end

local function script(name, args)
    return "~/.config/hypr/scripts/" .. name .. (args and (" " .. args) or "")
end

-- ------------------------------------------------- 3. monitor, env and input
hl.monitor({ output = "eDP-1", mode = "1920x1080@60", position = "0x0", scale = 1 })
hl.monitor({ output = "",      mode = "preferred",    position = "auto", scale = "auto" })

hl.env("XCURSOR_THEME", "WhiteSur-cursors")
hl.env("XCURSOR_SIZE", "24")
hl.env("QT_QPA_PLATFORM", "wayland;xcb")
hl.env("QT_QPA_PLATFORMTHEME", "qt6ct")
hl.env("QT_STYLE_OVERRIDE", "kvantum")
hl.env("MOZ_ENABLE_WAYLAND", "1")
hl.env("ELECTRON_OZONE_PLATFORM_HINT", "auto")
hl.env("XDG_CURRENT_DESKTOP", "Hyprland")
hl.env("XDG_SESSION_TYPE", "wayland")

hl.config({
    input = {
        kb_file       = HOME .. "/.config/hypr/keyboard.xkb",
        follow_mouse  = 1,
        sensitivity   = 0,
        repeat_rate   = 40,
        repeat_delay  = 250,
        touchpad = {
            natural_scroll       = true,   -- macOS style, set false for classic
            tap_to_click         = true,
            clickfinger_behavior = true,   -- two-finger click is right click
            disable_while_typing = true,
            scroll_factor        = 0.7,
        },
    },
})

-- TrackPoint: flat acceleration, hold the middle button to scroll.
-- If the name is different on your unit, find it with: hyprctl devices
hl.device({
    name          = "tpps/2-elan-trackpoint",
    accel_profile = "flat",
    sensitivity   = 0.25,
    scroll_method = "on_button_down",
    scroll_button = 274,
})

-- Three fingers swipe between workspaces, driven by the "flick" spring below.
hl.gesture({ fingers = 3, direction = "horizontal", action = "workspace" })

-- ------------------------------------------------------------------ 4. look
hl.config({
    general = {
        gaps_in     = P.gaps_in,
        gaps_out    = P.gaps_out,
        border_size = 1,
        col = {
            active_border   = P.border_active,
            inactive_border = P.border_idle,
        },
        layout        = "dwindle",
        allow_tearing = false,
    },
    decoration = {
        rounding       = P.rounding,
        rounding_power = 2,
        active_opacity   = 1.0,
        inactive_opacity = 1.0,
        shadow = {
            enabled      = true,
            range        = lean and 12 or 32,
            render_power = 3,
            color        = P.shadow,
        },
        blur = {
            enabled   = true,
            size      = lean and 4 or 8,
            passes    = lean and 1 or 2,
            vibrancy  = 0.17,
            noise     = 0.01,
            popups    = true,
        },
    },
    dwindle = {
        preserve_split = true,
    },
    misc = {
        force_default_wallpaper = 0,
        disable_hyprland_logo   = true,
        disable_splash_rendering = true,
        mouse_move_enables_dpms = true,
        key_press_enables_dpms  = true,
        allow_session_lock_restore = true,
    },
    ecosystem = {
        no_update_news = true,
    },
    animations = {
        enabled = true,
    },
})

-- ---------------------------------------------------------------- 5. motion
-- Apple's rule: no overshoot by default (ratio 1.0). Only motion that carries
-- a gesture (workspace swipes, window throws) gets a ratio of 0.8.
hl.curve("calm",  spring(0.40, 1.0))   -- windows open and close
hl.curve("pop",   spring(0.30, 1.0))   -- popovers, launcher, notifications
hl.curve("snap",  spring(0.25, 1.0))   -- fades and borders
hl.curve("flick", spring(0.35, 0.8))   -- workspace swipes
hl.curve("throw", spring(0.30, 0.8))   -- window drag release

-- speed is response x 10 x 1.5, so the spring has room to settle.
hl.animation({ leaf = "global",      enabled = true, speed = 3.8, spring = "snap" })
hl.animation({ leaf = "windowsIn",   enabled = true, speed = 6.0, spring = "calm",  style = "popin 92%" })
hl.animation({ leaf = "windowsOut",  enabled = true, speed = 6.0, spring = "calm",  style = "popin 92%" })
hl.animation({ leaf = "windowsMove", enabled = true, speed = 4.5, spring = "throw" })
hl.animation({ leaf = "layersIn",    enabled = true, speed = 4.5, spring = "pop",   style = "popin 94%" })
hl.animation({ leaf = "layersOut",   enabled = true, speed = 4.5, spring = "pop",   style = "popin 94%" })
hl.animation({ leaf = "fade",        enabled = true, speed = 3.8, spring = "snap" })
hl.animation({ leaf = "border",      enabled = true, speed = 3.8, spring = "snap" })
hl.animation({ leaf = "workspaces",  enabled = true, speed = 5.3, spring = "flick", style = "slide" })

-- --------------------------------------------------------- 6a. window rules
hl.window_rule({ name = "no-maximize-requests", match = { class = ".*" }, suppress_event = "maximize" })

hl.window_rule({
    name  = "xwayland-drag-fix",
    match = { class = "^$", title = "^$", xwayland = true, float = true, fullscreen = false, pin = false },
    no_focus = true,
})

hl.window_rule({
    name  = "float-utilities",
    match = { class = "^(org.pulseaudio.pavucontrol|nm-connection-editor|blueman-manager|org.kde.polkit-kde-authentication-agent-1|hyprpolkitagent|floating-term)$" },
    float = true,
    center = true,
})

hl.window_rule({
    name  = "picture-in-picture",
    match = { title = "^(Picture-in-Picture)$" },
    float = true,
    pin   = true,
    size  = "480 270",
})

-- ---------------------------------------------------------- 6b. layer rules
-- Real glass for shell surfaces: blur what is behind them, ignore the
-- transparent corners so rounded shapes stay clean.
for _, ns in ipairs({ "eww-bar", "eww-cc", "eww-calendar", "rofi", "notifications", "logout_dialog" }) do
    hl.layer_rule({
        name  = "glass-" .. ns,
        match = { namespace = "^" .. ns .. "$" },
        blur  = true,
        ignore_alpha = 0.2,
    })
end
-- Native Spotlight, Control Panel and Calendar (src/). Their windows cover the screen to
-- catch outside clicks, so only blur strongly tinted pixels (the glass card).
for _, ns in ipairs({ "macglass-spotlight", "macglass-cc", "macglass-calendar" }) do
    hl.layer_rule({
        name  = "glass-" .. ns,
        match = { namespace = "^" .. ns .. "$" },
        blur  = true,
        ignore_alpha = 0.5,
    })
end
hl.layer_rule({ name = "native-cc-motion",   match = { namespace = "^macglass-cc$" },        animation = "popin 92%" })
hl.layer_rule({ name = "native-cal-motion",  match = { namespace = "^macglass-calendar$" },  animation = "popin 92%" })
hl.layer_rule({ name = "native-spot-motion", match = { namespace = "^macglass-spotlight$" }, animation = "popin 94%" })
hl.layer_rule({ name = "popover-motion", match = { namespace = "^(eww-cc|eww-calendar)$" }, animation = "popin 92%" })
hl.layer_rule({ name = "launcher-motion", match = { namespace = "^rofi$" },                animation = "popin 94%" })
hl.layer_rule({ name = "island-motion",  match = { namespace = "^notifications$" },        animation = "slide top" })

-- ------------------------------------------------------------- 6c. keybinds
-- Apps
hl.bind(mainMod .. " + Return",         hl.dsp.exec_cmd(terminal))
hl.bind(mainMod .. " + SHIFT + Return", hl.dsp.exec_cmd(terminal .. " -e tmux new-session"))
hl.bind(mainMod .. " + B", hl.dsp.exec_cmd("librewolf"))
hl.bind(mainMod .. " + E", hl.dsp.exec_cmd(script("files.sh")))

-- Launchers: Spotlight search and the Launchpad grid
hl.bind(mainMod .. " + D",     hl.dsp.exec_cmd(script("spotlight.sh")))
hl.bind(mainMod .. " + space", hl.dsp.exec_cmd(script("spotlight.sh")))
hl.bind(mainMod .. " + A",     hl.dsp.exec_cmd(script("launchpad.sh")))
hl.bind(mainMod .. " + V",     hl.dsp.exec_cmd(script("spotlight.sh", "clipboard")))

-- Shell surfaces
hl.bind(mainMod .. " + period", hl.dsp.exec_cmd(script("control-center.sh")))
hl.bind(mainMod .. " + comma",  hl.dsp.exec_cmd("makoctl mode -t do-not-disturb"))
hl.bind(mainMod .. " + SHIFT + B", hl.dsp.exec_cmd("~/.config/eww/scripts/bar-restart.sh"))
hl.bind(mainMod .. " + N",      hl.dsp.exec_cmd("makoctl restore"))
hl.bind(mainMod .. " + SHIFT + W", hl.dsp.exec_cmd("~/.config/rofi/scripts/wallpaper.sh"))
hl.bind(mainMod .. " + Escape",    hl.dsp.exec_cmd("bash ~/.config/rofi/scripts/powermenu.sh"))
hl.bind(mainMod .. " + CTRL + Q",  hl.dsp.exec_cmd("hyprlock"))

-- Windows
hl.bind(mainMod .. " + Q",     hl.dsp.window.close())
hl.bind(mainMod .. " + F",     hl.dsp.window.fullscreen({ mode = "fullscreen", action = "toggle" }))
hl.bind(mainMod .. " + SHIFT + space", hl.dsp.window.float({ action = "toggle" }))

-- Focus: arrows plus j l k o-umlaut (left, down, up, right)
hl.bind(mainMod .. " + left",  hl.dsp.focus({ direction = "left" }))
hl.bind(mainMod .. " + right", hl.dsp.focus({ direction = "right" }))
hl.bind(mainMod .. " + up",    hl.dsp.focus({ direction = "up" }))
hl.bind(mainMod .. " + down",  hl.dsp.focus({ direction = "down" }))
hl.bind(mainMod .. " + J",         hl.dsp.focus({ direction = "left" }))
hl.bind(mainMod .. " + L",         hl.dsp.focus({ direction = "down" }))
hl.bind(mainMod .. " + K",         hl.dsp.focus({ direction = "up" }))
hl.bind(mainMod .. " + odiaeresis", hl.dsp.focus({ direction = "right" }))

-- Move windows
hl.bind(mainMod .. " + SHIFT + left",  hl.dsp.window.move({ direction = "left" }))
hl.bind(mainMod .. " + SHIFT + right", hl.dsp.window.move({ direction = "right" }))
hl.bind(mainMod .. " + SHIFT + up",    hl.dsp.window.move({ direction = "up" }))
hl.bind(mainMod .. " + SHIFT + down",  hl.dsp.window.move({ direction = "down" }))
hl.bind(mainMod .. " + SHIFT + J",         hl.dsp.window.move({ direction = "left" }))
hl.bind(mainMod .. " + SHIFT + L",         hl.dsp.window.move({ direction = "down" }))
hl.bind(mainMod .. " + SHIFT + K",         hl.dsp.window.move({ direction = "up" }))
hl.bind(mainMod .. " + SHIFT + odiaeresis", hl.dsp.window.move({ direction = "right" }))

-- Workspaces 1 to 10 (key 0 is workspace 10)
for i = 1, 10 do
    local key = i % 10
    hl.bind(mainMod .. " + " .. key,             hl.dsp.focus({ workspace = i }))
    hl.bind(mainMod .. " + SHIFT + " .. key,     hl.dsp.window.move({ workspace = i }))
end
hl.bind(mainMod .. " + mouse_down", hl.dsp.focus({ workspace = "e+1" }))
hl.bind(mainMod .. " + mouse_up",   hl.dsp.focus({ workspace = "e-1" }))

-- Resize mode, like i3: Super+R, then arrows or h j k l, Return or Escape leaves.
hl.define_submap("resize", function()
    hl.bind("right", hl.dsp.window.resize({ x =  20, y =   0 }), { repeating = true })
    hl.bind("left",  hl.dsp.window.resize({ x = -20, y =   0 }), { repeating = true })
    hl.bind("up",    hl.dsp.window.resize({ x =   0, y = -20 }), { repeating = true })
    hl.bind("down",  hl.dsp.window.resize({ x =   0, y =  20 }), { repeating = true })
    hl.bind("l",     hl.dsp.window.resize({ x =  20, y =   0 }), { repeating = true })
    hl.bind("h",     hl.dsp.window.resize({ x = -20, y =   0 }), { repeating = true })
    hl.bind("k",     hl.dsp.window.resize({ x =   0, y = -20 }), { repeating = true })
    hl.bind("j",     hl.dsp.window.resize({ x =   0, y =  20 }), { repeating = true })
    hl.bind("Return", hl.dsp.submap("reset"))
    hl.bind("Escape", hl.dsp.submap("reset"))
end)
hl.bind(mainMod .. " + R", hl.dsp.submap("resize"))

-- Mouse: Super + left drag moves, Super + right drag resizes
hl.bind(mainMod .. " + mouse:272", hl.dsp.window.drag(),   { mouse = true })
hl.bind(mainMod .. " + mouse:273", hl.dsp.window.resize(), { mouse = true })

-- Media keys. locked = works on the lockscreen, repeating = hold to repeat.
hl.bind("XF86AudioRaiseVolume", hl.dsp.exec_cmd(script("osd.sh", "volume up")),   { locked = true, repeating = true })
hl.bind("XF86AudioLowerVolume", hl.dsp.exec_cmd(script("osd.sh", "volume down")), { locked = true, repeating = true })
hl.bind("XF86AudioMute",        hl.dsp.exec_cmd(script("osd.sh", "volume mute")), { locked = true })
hl.bind("XF86AudioMicMute",     hl.dsp.exec_cmd(script("osd.sh", "mic mute")),    { locked = true })
hl.bind("XF86MonBrightnessUp",   hl.dsp.exec_cmd(script("osd.sh", "brightness up")),   { locked = true, repeating = true })
hl.bind("XF86MonBrightnessDown", hl.dsp.exec_cmd(script("osd.sh", "brightness down")), { locked = true, repeating = true })
hl.bind("XF86AudioPlay", hl.dsp.exec_cmd("playerctl play-pause"), { locked = true })
hl.bind("XF86AudioNext", hl.dsp.exec_cmd("playerctl next"),       { locked = true })
hl.bind("XF86AudioPrev", hl.dsp.exec_cmd("playerctl previous"),   { locked = true })
hl.bind("XF86ScreenSaver", hl.dsp.dpms({ action = "off" }))

-- Screenshots: Print = whole screen to file, Super+Shift+S = region to clipboard,
-- Super+Shift+T = region to text (OCR) on the clipboard.
hl.bind("Print", hl.dsp.exec_cmd("grim ~/Pictures/screenshot-$(date +%F-%H%M%S).png"))
hl.bind(mainMod .. " + SHIFT + S", hl.dsp.exec_cmd(
    'grim -g "$(slurp -b 00000088 -c $(~/.config/hypr/scripts/accent.sh --hex)ff -s 00000000 -w 0)" - | wl-copy --type image/png'))
hl.bind(mainMod .. " + SHIFT + T", hl.dsp.exec_cmd(
    'grim -g "$(slurp -b 00000088 -c $(~/.config/hypr/scripts/accent.sh --hex)ff -s 00000000)" - | tesseract stdin stdout -l eng | wl-copy'))

-- Session
hl.bind(mainMod .. " + SHIFT + R", hl.dsp.exec_cmd("hyprctl reload"))
hl.bind(mainMod .. " + SHIFT + Q", hl.dsp.exit())

-- ------------------------------------------------------------ 6d. autostart
-- One script starts everything, so the list lives in bash and is easy to read.
hl.on("hyprland.start", function()
    hl.exec_cmd(script("session-start.sh"))
end)
