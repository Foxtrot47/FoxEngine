-- The settings pages of the pause menu. Each entry of PAGES is
-- { id, title, build = function() -> element }.

require("UI.Theme")
local Settings = require("Game.Settings")

local ui = fox.ui
local values = Settings.values

local SettingsPages = {}

local function percent(value) return string.format("%.0f%%", value * 100) end

local function reset_button(text, on_click)
    return ui.row { margin = { 18, 14 }, ui.button { text = text, on_click = on_click } }
end

-- Graphics and display ------------------------------------------------------------------

local AA_MODES = {
    { value = "off", label = "Off" }, { value = "fxaa", label = "FXAA" }, { value = "taa", label = "TAA" },
    { value = "fsr_native", label = "FSR native" }, { value = "fsr_quality", label = "FSR quality" },
    { value = "fsr_balanced", label = "FSR balanced" }, { value = "fsr_performance", label = "FSR performance" },
}

local function graphics()
    local g = Settings.graphics
    local function fsr() return g.aa_mode:sub(1, 4) == "fsr_" end
    local function traced() return g.ray_tracing end
    return ui.col {
        ui.select { label = "Anti-aliasing", options = AA_MODES, bind = { g, "aa_mode" } },
        ui.toggle { label = "FSR sharpening", bind = { g, "fsr_sharpening" }, visible = fsr },
        ui.slider { label = "Sharpness", bind = { g, "fsr_sharpness" }, step = 0.05,
            visible = function() return fsr() and g.fsr_sharpening end },
        ui.toggle { label = "Frame generation", bind = { g, "frame_generation" } },
        ui.toggle { label = "Ray tracing", bind = { g, "ray_tracing" } },
        ui.toggle { label = "Ray-traced ambient occlusion", bind = { g, "ray_traced_ambient_occlusion" }, visible = traced },
        ui.toggle { label = "Ray-traced reflections", bind = { g, "ray_traced_reflections" }, visible = traced },
        ui.toggle { label = "Ray-traced global illumination", bind = { g, "global_illumination" }, visible = traced },
        ui.toggle { label = "Ambient occlusion", bind = { g, "ambient_occlusion" } },
        ui.toggle { label = "Contact shadows", bind = { g, "contact_shadows" } },
        ui.toggle { label = "Volumetric fog", bind = { g, "volumetric_fog" } },
        ui.toggle { label = "Bloom", bind = { g, "bloom" } },
        ui.toggle { label = "Motion blur", bind = { g, "motion_blur" } },
        reset_button("Use the level's own settings", Settings.reset_graphics),
    }
end

local function display()
    local apply = Settings.apply_display
    return ui.col {
        ui.toggle { label = "Fullscreen", value = function() return fox.window.fullscreen end,
            on_change = function(value) fox.window.fullscreen = value end, disabled = fox.app.is_editor() },
        ui.slider { label = "Interface size", min = 0.7, max = 1.4, step = 0.05, format = percent,
            bind = { values, "ui_scale" }, on_change = apply },
        ui.toggle { label = "Frame rate", bind = { values, "show_fps" } },
        ui.slider { label = "Volume", min = 0, max = 1, step = 0.05, format = percent,
            bind = { values, "master_volume" }, on_change = apply },
    }
end

-- Credits ------------------------------------------------------------------------------

local CREDITS = {
    "Made using FMOD Studio by Firelight Technologies Pty Ltd.",
    "AMD FidelityFX Super Resolution",
    "NVIDIA Real-Time Denoisers",
    "Jolt Physics, SDL, FreeType, Lua, Slang",
    "HarmonyOS Sans Fonts are used in this software.",
    "Full notices: the Licenses folder of the game",
}

local function credits()
    local list = {}
    for i, line in ipairs(CREDITS) do list[i] = ui.text { line, margin = { 4, 14 }, text_wrap = true } end
    return ui.col(list)
end

SettingsPages.PAGES = {
    { id = "graphics", title = "Graphics", build = graphics },
    { id = "display", title = "Display and sound", build = display },
    { id = "credits", title = "Credits", build = credits },
}

return SettingsPages
