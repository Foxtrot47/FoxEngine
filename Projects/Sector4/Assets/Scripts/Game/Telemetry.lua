-- Telemetry of the car on camera, for studying a lap: speed, engine speed and
-- gear over time, speed over the lap against the best lap, tires, g-force and
-- aerodynamics. Separate from the pedals, which are a HUD widget of their own
-- (UI/Hud/Pedals.lua). The telemetry action (T) shows it; Pause > Telemetry
-- picks the parts, the time window and the opacity.

require("UI.Theme")
local Format = require("UI.Format")
local LapTimer = require("Game.LapTimer")
local Layout = require("UI.Hud.Layout")
local Session = require("Game.Session")
local Settings = require("Game.Settings")
local Theme = require("UI.Theme")
local TireState = require("UI.TireState")

local ui = fox.ui
local values = Settings.values

local Telemetry = fox.script {
    properties = {
        { name = "sample_rate", type = "integer", default = 60, min = 10, max = 120,
          tooltip = "Samples per second of the charts." },
    },
}

local k_gravity = 9.81
local k_trail = 90          -- samples of the g-force trail

-- Charts over time. top: end of the scale when fixed; nil: the highest value seen.
local CHANNELS = {
    { key = "speed", setting = "telemetry_speed", height = 64, label = "Speed", color = Theme.colors.speed,
      read = function(t) return math.abs(t.speed) * 3.6 end,
      show = function(t) return string.format("%.0f %s", Format.speed(t.speed, values.units)) end },
    { key = "rpm", setting = "telemetry_rpm", height = 48, label = "Engine", color = Theme.colors.rpm,
      read = function(t) return t.rpm end, show = function(t) return string.format("%.0f rpm", t.rpm) end },
    { key = "gear", setting = "telemetry_gear", height = 40, label = "Gear", color = Theme.colors.gear, top = 8,
      read = function(t) return math.max(t.gear, 0) end, show = function(t) return Format.gear(t.gear) end },
}

function Telemetry:on_start()
    self.data = {}
    self.due = 0
end

function Telemetry:reset(actor)
    self.actor, self.due = actor, 0
    self.window = values.telemetry_window
    self.series, self.peaks = {}, {}
    for _, channel in ipairs(CHANNELS) do
        self.series[channel.key] = ui.series(self.window * self.sample_rate)
        self.peaks[channel.key] = 0
    end
    self.g_lateral, self.g_longitudinal = ui.series(k_trail), ui.series(k_trail)
end

function Telemetry:on_scene_loaded()
    self.actor, self.series, self.data = nil, nil, {}
end

function Telemetry:on_update()
    if not Session.input_blocked() and fox.input.action_pressed("telemetry") then
        values.telemetry = not values.telemetry
    end
end

function Telemetry:on_late_update(dt)
    local car = Session.car()
    if not car or dt <= 0 then return end
    if self.actor ~= Session.actor() or self.window ~= values.telemetry_window then self:reset(Session.actor()) end
    local data = car:telemetry(self.data)
    self.due = self.due + dt * self.sample_rate
    while self.due >= 1 do
        self.due = self.due - 1
        for _, channel in ipairs(CHANNELS) do
            local value = channel.read(data)
            self.series[channel.key]:push(value)
            self.peaks[channel.key] = math.max(self.peaks[channel.key], value)
        end
        self.g_lateral:push(data.accel_lateral / k_gravity)
        self.g_longitudinal:push(data.accel_longitudinal / k_gravity)
    end
end

-- Parts -----------------------------------------------------------------------------

local function heading(label, props)
    props.class, props.font_size = "number", 16
    return ui.row { justify = "between", ui.text { label, font_size = 15, color = "$text_dim" }, ui.text(props) }
end

local function chart(self, channel)
    return ui.col { gap = 2, visible = function() return values[channel.setting] end,
        heading(channel.label, { text = function() return self.data.speed and channel.show(self.data) or "" end }),
        ui.canvas { height = channel.height, draw = function(c, w, h)
            c:rect(0, 0, w, h, "#ffffff0c")
            -- One line every two seconds, moving with the samples.
            local second = w / self.window
            local phase = fox.time.time % 2
            for i = 0, self.window, 2 do
                local x = w - (i + phase) * second
                if x > 0 then c:rect(x, 0, 1, h, "#ffffff14") end
            end
            c:series(self.series[channel.key], 0, 2, w, h - 4, 0,
                     channel.top or math.max(self.peaks[channel.key] * 1.06, 1), channel.color, 2)
        end },
    }
end

-- Speed over distance: this lap against the best one.
local function compare(self)
    local function lap_timer()
        local hud = self:get_script("Assets/Scripts/Game/CarHud.lua")
        return hud and hud:lap_timer()
    end
    local function trace(speeds, marks, w, h)
        local points = {}
        for index = 0, marks do
            local speed = speeds[index]
            if speed then
                points[#points + 1] = index / marks * w
                points[#points + 1] = h - math.min(speed / 90, 1) * (h - 4) - 2 -- 0 to 90 m/s
            end
        end
        return points
    end
    return ui.col { gap = 2, visible = function() return values.telemetry_compare and sector4.track.available end,
        heading("Lap against best", { color = "$best_text", text = function()
            local timer = lap_timer()
            return timer and timer.best and Format.lap(timer.best) or "-"
        end }),
        ui.canvas { height = 72, redraw = 10, draw = function(c, w, h)
            c:rect(0, 0, w, h, "#ffffff0c")
            local timer = lap_timer()
            if not timer then return end
            local marks = timer.length // LapTimer.MARK
            for sector = 1, timer.sector_count - 1 do c:rect(w * sector / timer.sector_count, 0, 1, h, "#ffffff30") end
            if timer.best_speeds then c:polyline(trace(timer.best_speeds, marks, w, h), "$best", 1.5) end
            c:polyline(trace(timer.speeds, marks, w, h), "$text", 2)
        end },
    }
end

local WHEELS = { "FL", "FR", "RL", "RR" }

local function tires(self)
    return ui.canvas { grow = 1, height = 140, redraw = 30, visible = function() return values.telemetry_tires end,
        draw = function(c, w, h)
            local cell_w, cell_h = (w - 1) / 2, (h - 1) / 2
            for i, wheel in ipairs(self.data.wheels or {}) do
                local x, y = (i - 1) % 2 * (cell_w + 1), (i - 1) // 2 * (cell_h + 1)
                c:rect(x, y, cell_w, cell_h, "#ffffff0c")
                c:rect(x, y, 3, cell_h, TireState.color(wheel))
                c:text(x + 10, y + 7, WHEELS[i], "$text_dim", { size = 14 })
                c:text(x + 10, y + cell_h - 8, string.format("%.0f%%", math.min(TireState.usage(wheel), 1.5) * 100), "$text",
                       { font = "semibold", size = 19, valign = "bottom" })
            end
        end }
end

local function g_force(self)
    return ui.canvas { width = 140, height = 140, redraw = 30, visible = function() return values.telemetry_gforce end,
        draw = function(c, w, h)
            local cx, cy, scale = w / 2, h / 2, w / 2 / 3
            c:circle(cx, cy, w / 2, "#ffffff0c")
            for g = 1, 3 do c:arc(cx, cy, g * scale - 0.5, 1, 0, 360, "#ffffff28") end
            c:rect(cx - 0.5, 0, 1, h, "#ffffff1c")
            c:rect(0, cy - 0.5, w, 1, "#ffffff1c")
            local lateral, longitudinal = self.g_lateral, self.g_longitudinal
            for i = 1, lateral.count, 3 do
                c:circle(cx - lateral:get(i) * scale, cy + longitudinal:get(i) * scale, 1.5,
                         ui.rgba(1, 1, 1, 0.4 * i / lateral.count))
            end
            if lateral.last then
                c:circle(cx - lateral.last * scale, cy + longitudinal.last * scale, 5, "$loss")
                c:text(w, h, string.format("%.1f g", math.sqrt(lateral.last ^ 2 + longitudinal.last ^ 2)), "$text",
                       { font = "semibold", size = 15, align = "right", valign = "bottom", tabular = true })
            end
        end }
end

local function aero(self)
    local function row(label, text)
        return heading(label, { font = "default", text = function() return self.data.speed and text(self.data) or "" end })
    end
    return ui.col { gap = 2, update_rate = 10, visible = function() return values.telemetry_aero end,
        row("Downforce front, rear", function(t) return string.format("%.0f, %.0f N", t.downforce_front, t.downforce_rear) end),
        row("Drag", function(t) return string.format("%.0f N", t.drag) end),
        row("Ride height front, rear", function(t)
            return string.format("%.0f, %.0f mm", t.ride_height_front * 1000, t.ride_height_rear * 1000)
        end),
    }
end

function Telemetry:on_ui()
    local parts = { gap = 8 }
    for i, channel in ipairs(CHANNELS) do parts[i] = chart(self, channel) end
    parts[#parts + 1] = compare(self)
    parts[#parts + 1] = ui.row { gap = 10, tires(self), g_force(self) }
    parts[#parts + 1] = aero(self)
    -- Beside the MFD (UI/Hud/Mfd.lua), or in its place when that is hidden.
    local function place()
        local width = ui.screen_size()
        return Layout.telemetry(width, values.hud, values.hud_mfd)
    end
    return ui.col { class = "widget", layer = 2, anchor = "bottom_left", width = Layout.TELEMETRY_WIDTH, padding = 12,
        x = function() return (place()) end, y = function() return select(2, place()) end,
        visible = function()
            return values.telemetry and self.series ~= nil and Session.car() ~= nil and Session.hud_ready()
        end,
        opacity = function() return values.telemetry_opacity end,
        ui.col(parts),
    }
end

return Telemetry
