-- Day/night cycle for whatever scene is loaded.
--
-- A session from the menu starts it at the time of day chosen there
-- (Session.launch.hour); elsewhere the day_night action (N) starts it, with a clock:
-- the sky switches to the procedural atmosphere (tone mapping, auto-exposure and
-- Purkinje stay as the project's `graphics.toneMapping` sets them), and the sun
-- follows its real path for `latitude` and `day_of_year` at a constant `time_scale`
-- times real time (4 = a 6 hour day), with the sky's ambient light at full strength.
-- Below the horizon the engine hands the light to the moon.
-- `time_scale` can be set in project.json:
--   "autoload": [{ "script": "Assets/Scripts/Game/DayNightCycle.lua", "properties": { "time_scale": 4 } }]
-- Pressing it again restores the scene's own sky, sun and exposure. The cycle
-- holds while the game is paused (it advances with scaled time).

require("UI.Theme")
local Layout = require("UI.Hud.Layout")
local Session = require("Game.Session")
local SolarPosition = require("Game.SolarPosition")

local DayNightCycle = fox.script {
    properties = {
        { name = "time_scale", type = "number", default = 4, min = 0.1, max = 10000, step = 0.1,
          tooltip = "Game clock speed relative to real time, constant all day (1 = real time, 4 = a 6 hour day)." },
        { name = "start_hour", type = "number", default = 8, min = 0, max = 24, step = 0.25,
          tooltip = "Solar time of day the cycle starts at (12 = noon)." },
        { name = "latitude", type = "number", default = 34, min = -89, max = 89, step = 0.5,
          tooltip = "Degrees north; sets how high the sun climbs and how long the night is." },
        { name = "day_of_year", type = "number", default = 81, min = 1, max = 365, step = 1,
          tooltip = "1..365; sets the sun's declination (81 = March equinox, 6am/6pm sunrise/sunset at any latitude; 172 = June solstice)." },
        { name = "north_azimuth", type = "number", default = 0, min = -180, max = 180, step = 1,
          tooltip = "Scene sun_azimuth that points north (0 = +Z is north, east is +X)." },
        { name = "show_clock", type = "boolean", default = true,
          tooltip = "Draw the time of day while a cycle started with day_night runs." },
    },
}

function DayNightCycle:on_start()
    self.running = self.running or false
end

function DayNightCycle:on_scene_loaded()
    -- A scene load re-applies the level's own lighting and exposure.
    self.running = false
    self.saved = nil
    local hour = Session.launch and Session.launch.hour
    if hour then self:start(hour) end
end

function DayNightCycle:on_disable()
    if self.running then
        self:stop()
    end
end

-- hour: solar time of day; nil starts at start_hour and shows the clock.
function DayNightCycle:start(hour)
    local lighting = fox.lighting
    self.saved = {
        sky_mode = lighting.sky_mode,
        sky_intensity = lighting.sky_intensity,
        sky_rotation = lighting.sky_rotation,
        sky_turbidity = lighting.sky_turbidity,
        sun_elevation = lighting.sun_elevation,
        sun_azimuth = lighting.sun_azimuth,
        ambient_intensity = lighting.ambient_intensity,
    }
    lighting.sky_mode = "procedural"
    -- The procedural sky is calibrated against the sun, so its sky and ambient light
    -- are used at full strength; a level's values are tuned for its own panorama.
    lighting.sky_intensity = 1
    lighting.sky_turbidity = 1
    lighting.ambient_intensity = 1
    self.hour, self.clock = hour or self.start_hour, hour == nil
    self.applied_elevation = nil
    self.running = true
    self:apply_sun()
end

function DayNightCycle:stop()
    local saved = self.saved
    if saved then
        local lighting = fox.lighting
        lighting.sky_mode = saved.sky_mode
        lighting.sky_intensity = saved.sky_intensity
        lighting.sky_rotation = saved.sky_rotation
        lighting.sky_turbidity = saved.sky_turbidity
        lighting.sun_elevation = saved.sun_elevation
        lighting.sun_azimuth = saved.sun_azimuth
        lighting.ambient_intensity = saved.ambient_intensity
    end
    self.saved = nil
    self.running = false
end

-- Sets the sun every frame; the engine's own sky/IBL rebuild is separately
-- gated (~0.25 deg) in SceneRuntime::UpdateEnvironmentLighting, so this stays
-- smooth without re-triggering that cost every frame.
function DayNightCycle:apply_sun()
    local declination = SolarPosition.declination(self.day_of_year)
    local elevation, azimuth = SolarPosition.sun(self.hour, self.latitude, declination)
    fox.lighting.sun_elevation = elevation
    fox.lighting.sun_azimuth = self.north_azimuth + azimuth
    self.applied_elevation = elevation
end

function DayNightCycle:on_update(dt)
    if fox.scene.is_loading() then
        return
    end
    if not Session.input_blocked() and fox.input.action_pressed("day_night") then
        if self.running then self:stop() else self:start() end
    end
    if self.running and dt > 0 then
        self.hour = (self.hour + dt * self.time_scale / 3600) % 24
        self:apply_sun()
    end
end

function DayNightCycle:on_ui()
    local ui = fox.ui
    return ui.row { class = "widget", anchor = "top_right", y = 20,
        x = function()
            local _, height = ui.screen_size()
            return Layout.clock(height)
        end, height = 34, padding = { 0, 12 }, gap = 8,
        update_rate = 4, visible = function() return self.running and self.clock and self.show_clock end,
        ui.text { font = "icons", font_size = 18, color = "$text_dim",
            text = function() return ui.icons[(self.applied_elevation or 0) > 0 and "sun" or "moon"] end },
        ui.text { class = "number", text = function() return SolarPosition.format_clock(self.hour or 0) end },
    }
end

return DayNightCycle
