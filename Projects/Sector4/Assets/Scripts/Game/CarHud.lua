-- The driving HUD of the car on camera. Places the widgets of UI/Hud/ and feeds
-- them: its telemetry, lap timer and the field. Which widgets show is up to the
-- player (Game/Settings.lua, Pause > HUD).
--
--   Standings               Lights, flags                Lap card, delta
--                                                        Track map
--   MFD (relative, ...)  Telemetry   Pedals             Rev counter
--
-- In a race the lap timer is the race director's; otherwise this script times
-- the car on camera itself. Telemetry is Game/Telemetry.lua.

require("UI.Theme")
local Duel = require("UI.Hud.Duel")
local Flags = require("UI.Hud.Flags")
local Format = require("UI.Format")
local Gauge = require("UI.Hud.Gauge")
local LapCard = require("UI.Hud.LapCard")
local LapTimer = require("Game.LapTimer")
local Layout = require("UI.Hud.Layout")
local Mfd = require("UI.Hud.Mfd")
local Pedals = require("UI.Hud.Pedals")
local Session = require("Game.Session")
local Settings = require("Game.Settings")
local Standings = require("UI.Hud.Standings")
local Theme = require("UI.Theme")
local TrackMap = require("UI.TrackMap")

local ui = fox.ui
local values = Settings.values

local CarHud = fox.script {
    properties = {
        { name = "shift_light", type = "number", default = 0.965, min = 0.5, max = 1, step = 0.005,
          tooltip = "Share of the rev limit at which the rev counter asks for the next gear." },
    },
}

function CarHud:on_start()
    self.telemetry = {}
    self.session_time = 0
    self.practice = {}
end

function CarHud:on_scene_loaded()
    self.timer, self.timed_actor = nil, nil
    self.session_time, self.practice, self.practice_order = 0, {}, nil
    self.telemetry, self.pedals = {}, nil
end

-- The lap timer of the car on camera, or nil without a track.
function CarHud:lap_timer()
    local race, actor = Session.race(), Session.actor()
    if race and race.director then
        local entrant = race:entrant_of(actor)
        return entrant and entrant.timer
    end
    return self.timer
end

-- The cars in order: the race director's entrants, or every ready car as
-- { actor, name, number, position }.
function CarHud:field()
    local race = Session.race()
    if race and race.director then return race.director.order end
    if self.field_frame == fox.time.frame then return self.practice_order end
    self.field_frame, self.practice_order = fox.time.frame, {}
    for _, actor in ipairs(Session.cars()) do
        local car = actor.car
        if car and car.ready then
            local entry = self.practice[actor]
            if not entry or entry.full_name ~= car.name then
                local name, number = Format.car(car.name)
                entry = { actor = actor, full_name = car.name, name = name, number = number }
                self.practice[actor] = entry
            end
            self.practice_order[#self.practice_order + 1] = entry
            entry.position = #self.practice_order
        end
    end
    return self.practice_order
end

function CarHud:on_update(dt)
    if dt > 0 and values.hud and Session.car() and not Session.input_blocked() then Mfd.handle_input() end
end

function CarHud:on_late_update(dt)
    self.session_time = self.session_time + dt
    local car, actor = Session.car(), Session.actor()
    if not car then return end
    car:telemetry(self.telemetry)
    if dt <= 0 then return end
    Pedals.sample(self, actor, dt)
    if not sector4.track.available then return end
    local race = Session.race()
    if race and race.director then
        self.timer, self.timed_actor = nil, nil
        return
    end
    if self.timed_actor ~= actor then
        self.timer, self.timed_actor, self.timed_resets = LapTimer.new(sector4.track.length), actor, actor.resets
    elseif self.timed_resets ~= actor.resets then
        self.timed_resets = actor.resets
        self.timer:teleport()
        return -- its new position is there from the next frame on
    end
    self.timer:update(sector4.track.project(car.position).s, fox.time.time, car.speed)
end

local function map_cars()
    local list, current = {}, Session.actor()
    for _, actor in ipairs(Session.cars()) do
        local car = actor.car
        if car and car.ready then
            list[#list + 1] = { position = car.position, own = actor == current, color = Theme.maker_color(car.name) }
        end
    end
    return list
end

local function map()
    local function place()
        local _, height = ui.screen_size()
        return Layout.map(height)
    end
    return ui.stack { anchor = "top_right",
        x = function() return (place()) end, y = function() return select(2, place()) end,
        visible = function() return values.hud_map and sector4.track.available and #Session.cars() > 0 end,
        TrackMap.build { size = Layout.MAP_SIZE, cars = map_cars, sector_flags = function()
            local race = Session.race()
            return race and race.director and race.director.sector_flags
        end },
    }
end

function CarHud:on_ui()
    return ui.screen { layer = 1, opacity = function() return values.hud_opacity end,
        visible = function() return values.hud and Session.hud_ready() end,
        Standings.build(self), LapCard.build(self), map(), Flags.build(),
        Mfd.build(self), Pedals.build(self), Gauge.build(self), Duel.build(),
    }
end

return CarHud
