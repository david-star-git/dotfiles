-- =============================================================================
-- after/plugin/colors.lua - colorscheme
--
-- Catppuccin Mocha with every color slot remapped onto the macglass palette
-- (lua/star/palette.lua, generated from config/theme/macglass/palette.toml),
-- so nvim matches kitty, tmux and the desktop. Backgrounds are cleared so the
-- terminal's glass shows through.
-- =============================================================================

local ok, palette = pcall(require, "star.palette")
local overrides = ok and palette.catppuccin or {}

require("catppuccin").setup({
    flavour = "mocha",
    transparent_background = true,
    color_overrides = { mocha = overrides },
    integrations = {
        treesitter = true,
        telescope = { enabled = true },
        nvimtree = true,
        trouble = true,
        lsp_trouble = true,
        mason = true,
        notify = true,
        cmp = true,
        gitsigns = true,
    },
})

function ColorMyPencils(color)
    color = color or "catppuccin"
    vim.cmd.colorscheme(color)

    vim.api.nvim_set_hl(0, "Normal", { bg = "none" })
    vim.api.nvim_set_hl(0, "NormalFloat", { bg = "none" })
end

ColorMyPencils()
