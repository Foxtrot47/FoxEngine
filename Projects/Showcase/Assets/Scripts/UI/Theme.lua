-- The game's look: theme tokens and the style classes shared by its screens.
--
-- One flat, square, neutral style: dark translucent panels, white text, hairlines.
-- The widgets' own classes are defined in Engine/Scripts/fox/ui.lua and pick the
-- tokens up. Saving this file restyles a running game.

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

-- Highlight of the selected entry in lists.
local SELECTED = { "#ffffff70", "#ffffff18", angle = 0 }

ui.styles {
    -- HUD
    widget = { background = "$panel" },
    widget_title = { font = "semibold", font_size = 19 },
    label = { font_size = 17 },
    dim = { font_size = 17, color = "$text_dim" },
    number = { font = "semibold", font_size = 18, tabular = true },
    note = { font_size = 17, text_shadow = "#000000c0" },

    -- Menus
    page = { background = "$menu" },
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
}

return Theme
