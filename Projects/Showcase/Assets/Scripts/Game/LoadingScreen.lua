-- Covers the screen while a level loads: its title and a progress bar.

require("UI.Theme")
local Levels = require("Game.Levels")

local ui = fox.ui

local LoadingScreen = fox.script {}

function LoadingScreen:on_scene_loaded()
    Levels.requested = nil
end

function LoadingScreen:on_ui()
    return ui.screen { layer = 150, modal = true, during_loading = true, background = "#0b0c0e",
        visible = fox.scene.is_loading,
        ui.text { class = "title", font_size = 40, anchor = "bottom_left", x = 40, y = -34,
            text = function() return Levels.requested and Levels.get(Levels.requested).title or "Loading" end },
        ui.box { anchor = "bottom_left", height = 6, background = "$text",
            width = function() return string.format("%.1f%%", fox.scene.load_progress() * 100) end },
    }
end

return LoadingScreen
