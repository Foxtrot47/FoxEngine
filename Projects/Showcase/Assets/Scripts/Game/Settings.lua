-- The player's preferences, saved with fox.storage.
--
-- Settings.values reads and writes them as plain fields and suits the widgets'
-- bind: ui.toggle { bind = { Settings.values, "hud_map" } }. Reading or writing
-- a name that is not in DEFAULTS is an error.
--
-- Settings.graphics does the same for fox.graphics, whose project and level
-- defaults stay in charge until the player changes a value: only changed values
-- are saved, and they are applied again after every scene load.

local Settings = {}

Settings.DEFAULTS = {
    -- Display and sound
    ui_scale = 1.0, show_fps = false, units = "kmh", master_volume = 1.0,
    -- HUD widgets
    hud = true, hud_opacity = 1.0, hud_standings = true, hud_timing = true, hud_delta = true, hud_flags = true,
    hud_mfd = true, hud_mfd_page = "relative", hud_map = true, hud_gauge = true, hud_gaps = "interval",
    -- Pedals widget
    pedals = true, pedals_trace = true, pedals_steering = true, pedals_window = 5,
    -- Telemetry
    telemetry = false, telemetry_opacity = 1.0, telemetry_window = 12, telemetry_speed = true, telemetry_rpm = true,
    telemetry_gear = false, telemetry_compare = true, telemetry_tires = true, telemetry_gforce = true,
    telemetry_aero = false,
    -- Debug readouts
    debug_duel = true,
    -- The session chosen in the menu
    session_track = "", session_vehicle = "", session_kind = "race", session_hour = 14.0,
    race_laps = 5, race_opponents = 9, race_level = 0.9, race_spread = 0.04, race_aggression = 0.55,
    race_field = "mixed", race_start = "pole",
}

local cache

local function stored()
    if not cache then cache = fox.storage.get("settings", {}) end
    return cache
end

local function check(key)
    if Settings.DEFAULTS[key] == nil then
        error(string.format("unknown setting '%s' (declare it in Game/Settings.lua)", tostring(key)), 3)
    end
end

Settings.values = setmetatable({}, {
    __index = function(_, key)
        check(key)
        local value = stored()[key]
        if type(value) ~= type(Settings.DEFAULTS[key]) then return Settings.DEFAULTS[key] end
        return value
    end,
    __newindex = function(_, key, value)
        check(key)
        stored()[key] = value
        fox.storage.set("settings", cache)
    end,
})

function Settings.reset(prefix)
    for key in pairs(Settings.DEFAULTS) do
        if key:sub(1, #prefix) == prefix then stored()[key] = nil end
    end
    fox.storage.set("settings", cache)
end

-- Interface size and volume. The menu scene is silent: its car idles.
function Settings.apply_display(silent)
    fox.ui.scale = Settings.values.ui_scale
    fox.audio.master_volume = silent and 0 or Settings.values.master_volume
end

-- Graphics -------------------------------------------------------------------

local GRAPHICS = { "aa_mode", "fsr_sharpening", "fsr_sharpness", "bloom", "motion_blur", "ambient_occlusion",
                   "contact_shadows", "volumetric_fog", "frame_generation", "ray_tracing",
                   "ray_traced_ambient_occlusion", "ray_traced_reflections", "global_illumination" }

Settings.graphics = setmetatable({}, {
    __index = function(_, key) return fox.graphics[key] end,
    __newindex = function(_, key, value)
        fox.graphics[key] = value
        local chosen = fox.storage.get("graphics", {})
        chosen[key] = value
        fox.storage.set("graphics", chosen)
    end,
})

-- After a scene load: remembers the level's own values, then applies the player's.
-- They are kept on the module, where a hot reload of this file leaves them.
function Settings.apply_graphics()
    local chosen, defaults = fox.storage.get("graphics", {}), {}
    for _, key in ipairs(GRAPHICS) do
        defaults[key] = fox.graphics[key]
        if type(chosen[key]) == type(defaults[key]) then fox.graphics[key] = chosen[key] end
    end
    Settings.level_graphics = defaults
end

function Settings.reset_graphics()
    fox.storage.set("graphics", nil)
    for key, value in pairs(Settings.level_graphics or {}) do fox.graphics[key] = value end
end

return Settings
