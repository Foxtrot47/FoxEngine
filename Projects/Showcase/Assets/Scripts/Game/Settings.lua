-- The player's preferences, saved with fox.storage.
--
-- Settings.values reads and writes them as plain fields and suits the widgets'
-- bind: ui.toggle { bind = { Settings.values, "show_fps" } }. Reading or writing
-- a name that is not in DEFAULTS is an error.
--
-- Settings.graphics does the same for fox.graphics, whose project and level
-- defaults stay in charge until the player changes a value: only changed values
-- are saved, and they are applied again after every scene load.

local Settings = {}

Settings.DEFAULTS = { ui_scale = 1.0, show_fps = false, master_volume = 1.0 }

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

-- Interface size and volume.
function Settings.apply_display()
    fox.ui.scale = Settings.values.ui_scale
    fox.audio.master_volume = Settings.values.master_volume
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
