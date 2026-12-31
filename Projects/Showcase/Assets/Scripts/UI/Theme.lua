-- The game's look: theme tokens and the style classes shared by its screens.
--
-- One flat, square, neutral style: dark translucent panels, white text, hairlines.
-- Colour always means something: purple best, green gain or go, red loss or stop,
-- yellow caution, blue lapped traffic. The widgets' own classes are defined in
-- Engine/Scripts/fox/ui.lua and pick the tokens up. Saving this file restyles a
-- running game.

local ui = fox.ui

local Theme = {}

Theme.colors = {
    throttle = "#35c04f", brake = "#e02b35", steer = "#eef0f3", speed = "#eef0f3", rpm = "#f2c230", gear = "#6aa9ff",
    best = "#b14ce8", gain = "#2fbf4f", loss = "#e02b35",
    -- The same three meanings as text and thin lines on dark panels, where the fills are too dim to read.
    best_text = "#d08cf5", loss_text = "#ff6b72", blue_text = "#6aa9ff",
    yellow = "#f2c230", blue = "#3f7fe0", red = "#e02b35", green = "#2fbf4f", white = "#eef0f3",
}

ui.theme {
    best = Theme.colors.best, gain = Theme.colors.gain, loss = Theme.colors.loss, blue = Theme.colors.blue,
    best_text = Theme.colors.best_text, loss_text = Theme.colors.loss_text, blue_text = Theme.colors.blue_text,
    menu = "#0d0e11ee",
}

-- Row highlight of the player's car and of the selected entry in lists.
-- The HUD's is opaque enough for a bright sky behind it.
local SELECTED = { "#ffffff70", "#ffffff18", angle = 0 }
local HUD_SELECTED = { "#7d8087f0", "#34373de0", angle = 0 }

ui.styles {
    -- HUD
    widget = { background = "$panel" },
    widget_title = { font = "semibold", font_size = 19 },
    label = { font_size = 17 },
    dim = { font_size = 17, color = "$text_dim" },
    number = { font = "semibold", font_size = 18, tabular = true },
    hud_row = { height = 30, padding = { 0, 10 }, gap = 8, background = "$panel",
                hover = { background = "#1c1e22e0" }, checked = { background = HUD_SELECTED } },
    -- The setting the MFD's cursor is on.
    hud_setting = { checked = { background = "$text", color = "$loss" } },
    note = { font_size = 17, text_shadow = "#000000c0" },

    -- Menus
    page = { background = "$menu" },
    menu_page = { background = "#0d0e11" }, -- the main menu, over the showroom
    preview = { border = { 0, "$text" }, hover = { border = { 2, "$text/0.6" } }, focus = { border = { 2, "$text" } } },
    card = { background = "#16181c", border = { 0, "$text" }, hover = { border = { 1, "$text/0.6" } },
             focus = { border = { 1, "$text" } }, checked = { border = { 3, "$text" } } },
    entry = {
        height = 44, padding = { 0, 24 }, gap = 14, font_size = 20, color = "#c9cdd4", border = { 0, "$text" },
        hover = { background = "$control", color = "$text" },
        focus = { background = "$control", border = { 1, "$text/0.7" }, color = "$text" },
        checked = { background = SELECTED, color = "$text" },
        disabled = { opacity = 0.35 },
    },
    section = { font = "semibold", font_size = 17, margin = { 18, 14, 6, 14 } },
    slider = { width = 230, min_width = 120, shrink = 1, height = 30, gap = 4 },
    stepper = { width = 230, height = 30, background = "$control" },
    small = { height = 28, padding = { 0, 10 }, font_size = 16, gap = 4 },
    table_head = { font_size = 15, color = "$text_dim" },
    table_cell = { font_size = 18, tabular = true },
    table_row = { height = 34, padding = { 0, 10 }, gap = 8, background = "$control/0.6", checked = { background = SELECTED } },
}

-- Maker colours of the stripes and map dots, by the first word of the car's name.
local MAKERS = {
    Porsche = "#e0b23a", Ferrari = "#e5261f", BMW = "#3d8bfd", Mercedes = "#17b9ae", McLaren = "#ff8a1f",
    Aston = "#0f8a6d", Chevrolet = "#ffd63d", Ford = "#2f6fe0", Lamborghini = "#c9e34b", Lexus = "#b8c1cc",
}

function Theme.maker_color(name)
    return MAKERS[name:match("^(%a+)") or ""] or "#c9d1db"
end

return Theme
