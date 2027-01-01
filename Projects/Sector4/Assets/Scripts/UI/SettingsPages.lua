-- The settings pages, shared by the main menu and the pause menu. Each entry of
-- PAGES is { id, title, build = function() -> element, available? }.

require("UI.Theme")
local Format = require("UI.Format")
local Session = require("Game.Session")
local Settings = require("Game.Settings")

local ui = fox.ui
local values = Settings.values

local SettingsPages = {}

local function section(text) return ui.text { text, class = "section" } end

local function percent(value) return string.format("%.0f%%", value * 100) end

local function reset_button(text, on_click)
    return ui.row { margin = { 18, 14 }, ui.button { text = text, on_click = on_click } }
end

-- Gameplay ------------------------------------------------------------------------

local function gameplay()
    local actor = Session.actor()
    local function car() return Session.car() end
    local function no_car() return car() == nil end
    -- The car may go before a widget shows it is disabled.
    local function set(key) return function(value) if car() then car()[key] = value end end end
    return ui.col { section("Driver aids"),
        ui.toggle { label = "Racing line", bind = { actor, "line_assist" } },
        ui.toggle { label = "Steering assist", bind = { actor, "steering_assist" } },
        ui.toggle { label = "Automatic gearbox", disabled = no_car, value = function() return car() and car().automatic end,
            on_change = set("automatic") },
        ui.toggle { label = "Anti-lock brakes", disabled = no_car, value = function() return car() and car().abs end,
            on_change = set("abs") },
        ui.slider { label = "Traction control", min = 0, max = 10, step = 1, disabled = no_car, format = Format.aid_level,
            value = function() return car() and car().traction_control_level or 0 end,
            on_change = set("traction_control_level") },
    }
end

-- HUD, pedals and telemetry -----------------------------------------------------------

local function hud()
    return ui.col {
        ui.toggle { label = "Show the HUD", bind = { values, "hud" } },
        ui.slider { label = "Opacity", min = 0.2, max = 1, step = 0.05, format = percent, bind = { values, "hud_opacity" } },
        ui.select { label = "Speed", bind = { values, "units" },
            options = { { value = "kmh", label = "km/h" }, { value = "mph", label = "mph" } } },
        ui.select { label = "Gaps in the standings", bind = { values, "hud_gaps" },
            options = { { value = "interval", label = "To the car ahead" }, { value = "gap", label = "To the leader" } } },
        section("Widgets"),
        ui.toggle { label = "Standings", bind = { values, "hud_standings" } },
        ui.toggle { label = "Lap times", bind = { values, "hud_timing" } },
        ui.toggle { label = "Delta to the best lap", bind = { values, "hud_delta" } },
        ui.toggle { label = "Flags and messages", bind = { values, "hud_flags" } },
        ui.toggle { label = "Track map", bind = { values, "hud_map" } },
        ui.toggle { label = "MFD", bind = { values, "hud_mfd" } },
        ui.toggle { label = "Rev counter", bind = { values, "hud_gauge" } },
        reset_button("Reset", function() Settings.reset("hud") Settings.reset("units") end),
    }
end

local function pedals()
    return ui.col {
        ui.toggle { label = "Show the pedals", bind = { values, "pedals" } },
        ui.toggle { label = "Trace", bind = { values, "pedals_trace" } },
        ui.slider { label = "Trace length", min = 2, max = 15, step = 1, format = "%d s", bind = { values, "pedals_window" } },
        ui.toggle { label = "Steering", bind = { values, "pedals_steering" } },
        reset_button("Reset", function() Settings.reset("pedals") end),
    }
end

local function telemetry()
    return ui.col {
        ui.toggle { label = "Show telemetry", bind = { values, "telemetry" } },
        ui.slider { label = "Opacity", min = 0.2, max = 1, step = 0.05, format = percent, bind = { values, "telemetry_opacity" } },
        ui.slider { label = "Chart length", min = 4, max = 60, step = 2, format = "%d s", bind = { values, "telemetry_window" } },
        section("Parts"),
        ui.toggle { label = "Speed", bind = { values, "telemetry_speed" } },
        ui.toggle { label = "Engine speed", bind = { values, "telemetry_rpm" } },
        ui.toggle { label = "Gear", bind = { values, "telemetry_gear" } },
        ui.toggle { label = "Lap against the best lap", bind = { values, "telemetry_compare" } },
        ui.toggle { label = "Tires", bind = { values, "telemetry_tires" } },
        ui.toggle { label = "G-force", bind = { values, "telemetry_gforce" } },
        ui.toggle { label = "Aerodynamics", bind = { values, "telemetry_aero" } },
        reset_button("Reset", function() Settings.reset("telemetry") end),
    }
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
    local function apply() Settings.apply_display(Session.in_menu()) end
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
    { id = "gameplay", title = "Gameplay", build = gameplay, available = function() return Session.actor() ~= nil end },
    { id = "hud", title = "HUD", build = hud },
    { id = "pedals", title = "Pedals", build = pedals },
    { id = "telemetry", title = "Telemetry", build = telemetry },
    { id = "graphics", title = "Graphics", build = graphics },
    { id = "display", title = "Display and sound", build = display },
    { id = "credits", title = "Credits", build = credits },
}

return SettingsPages
