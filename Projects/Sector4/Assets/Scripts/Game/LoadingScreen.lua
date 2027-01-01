-- One loading screen from the moment a level is asked for until it can be driven:
-- it stays up while the level loads, the cars of the grid load and the AI drivers
-- plan their lines (Actors/RaceControl.lua), so a race starts complete. Silent
-- while it shows. Session.covered tells the other screens to wait.

require("UI.Theme")
local Format = require("UI.Format")
local LapPaths = require("UI.LapPaths")
local Levels = require("Game.Levels")
local Session = require("Game.Session")
local Settings = require("Game.Settings")

local ui = fox.ui
local values = Settings.values

local LoadingScreen = fox.script {}

local k_carTimeout = 60      -- s: show the level even if its car never gets ready
local k_levelShare = 0.6     -- of the bar, when a grid loads after the level
local k_restartDelay = 0.25  -- s a grid may form without the screen (a restart keeps its cars)

function LoadingScreen:on_start()
    self.loading, self.shown, self.ready_at = false, false, nil
end

function LoadingScreen:on_scene_loaded()
    self.loading, self.ready_at = false, fox.time.real_time
end

local function forming_grid(self)
    local race = Session.race()
    if not race or not sector4.track.available then return nil end
    if race.phase == "track" then return race end
    return race.phase == "loading" and (self.shown or race.timer > k_restartDelay) and race or nil
end

-- Called every frame, while levels load too.
function LoadingScreen:update_state()
    if fox.scene.is_loading() then
        self.loading = true
    elseif self.loading and fox.scene.load_error() then
        self.loading = false
    end
    local waiting = self.loading
    if not waiting then
        waiting = forming_grid(self) ~= nil
        local actor = Session.actor()
        if actor and not Session.car() and not actor:load_error() and self.ready_at and
            fox.time.real_time - self.ready_at < k_carTimeout then
            waiting = true
        end
    end
    self.shown, Session.covered = waiting, waiting
    -- The first time too, and when a level replaced the menu without this screen.
    local silent = waiting or Session.in_menu()
    if silent ~= self.silent then
        self.silent = silent
        Settings.apply_display(silent)
    end
    return waiting
end

-- Share of the work done, and what is being loaded.
function LoadingScreen:progress()
    local launch = Session.launch
    local level_share = launch and launch.kind == "race" and k_levelShare or 0.95
    if self.loading then
        if not fox.scene.is_loading() then return level_share, "Level" end
        return level_share * fox.scene.load_progress(), "Level"
    end
    local race = Session.race()
    if race and race.director then
        local ready, total = race:ready_count(), #race.director.entrants
        return level_share + (1 - level_share) * ready / math.max(total, 1), string.format("Cars, %d of %d", ready, total)
    end
    return level_share, "Car"
end

-- Lights racing round the lap on the circuit's map: a pack at full speed in single file.
-- Tails fade into the map's yellow ribbon.
local k_lapSeconds = 3.2
local k_tail = 0.16       -- of the lap
local k_width = 0.7       -- of the ribbon
local k_peak = 0.7        -- how far the head goes from the ribbon's yellow to its own colour
local k_steps = 80        -- pieces of a tail
local k_mapWidth, k_mapHeight = 1920, 1080
local RIBBON = { 255, 204, 5 }

-- In running order. gap: laps behind the leader; it closes and opens by `swing` laps, once
-- in `period` seconds, never enough to pass.
local RACERS = {
    { color = { 255, 64, 0 }, gap = 0, swing = 0, period = 1 },
    { color = { 225, 0, 20 }, gap = 0.24, swing = 0.014, period = 4.1 },
    { color = { 255, 90, 0 }, gap = 0.51, swing = 0.016, period = 5.7 },
    { color = { 235, 20, 10 }, gap = 0.74, swing = 0.014, period = 3.7 },
}
for _, racer in ipairs(RACERS) do
    racer.tail = {}
    for i = 1, k_steps do
        local heat, mixed = k_peak * (i / k_steps) ^ 1.4, {}
        for k = 1, 3 do mixed[k] = math.floor(RIBBON[k] + (racer.color[k] - RIBBON[k]) * heat + 0.5) end
        racer.tail[i] = string.format("#%02x%02x%02x", mixed[1], mixed[2], mixed[3])
    end
    racer.glow = string.format("#%02x%02x%02x10", racer.color[1], racer.color[2], racer.color[3])
end

local function draw_race(c, w, h, path)
    local scale = math.max(w / k_mapWidth, h / k_mapHeight) -- as image_fit "cover"
    local left, top = (w - k_mapWidth * scale) / 2, (h - k_mapHeight * scale) / 2
    local count = #path // 3
    -- Position on the ribbon and its width there.
    local function at(lap)
        local place = lap % 1 * count
        local i = math.floor(place)
        local a, b, t = i % count * 3, (i + 1) % count * 3, place - i
        local function mix(k) return path[a + k] + (path[b + k] - path[a + k]) * t end
        return left + mix(1) * scale, top + mix(2) * scale, mix(3) * scale
    end
    local now = fox.time.real_time
    for _, racer in ipairs(RACERS) do -- the leader first, so its tail does not hide the next one
        local head = now / k_lapSeconds - racer.gap + racer.swing * math.sin(now * 2 * math.pi / racer.period)
        local hx, hy, width = at(head)
        for i = 4, 1, -1 do c:circle(hx, hy, width * (0.3 + 0.5 * i), racer.glow) end
        local x, y = at(head - k_tail)
        for i = 1, k_steps do
            local nx, ny, nw = at(head - k_tail * (1 - i / k_steps))
            c:line(x, y, nx, ny, racer.tail[i], nw * k_width)
            x, y = nx, ny
        end
    end
end

local function session_line(launch)
    if not launch then return "" end
    if launch.kind == "race" then
        return string.format("Race, %s, %s", Format.count(values.race_laps, "lap"),
                             Format.count(values.race_opponents + 1, "car"))
    end
    return "Practice"
end

function LoadingScreen:on_ui()
    local bar = 0 -- never moves back between the stages
    local function level() return Session.launch and Levels.get(Session.launch.path) or nil end
    local function lap_path() return level() and level().map and LapPaths[level().id] end
    local function picture() return level() and (level().map or level().picture) or nil end
    return ui.screen { layer = 150, modal = true, during_loading = true, background = "#0b0c0e",
        visible = function()
            local shown = self:update_state()
            if not shown then bar = 0 end
            return shown
        end,
        ui.box { width = "100%", height = "100%", image_fit = "cover",
            visible = function() return picture() ~= nil end, image = picture,
            image_tint = function() return level() and level().map and "#ffffff" or "#6a6d73" end },
        ui.canvas { width = "100%", height = "100%", visible = function() return lap_path() ~= nil end,
            draw = function(c, w, h) draw_race(c, w, h, lap_path()) end },
        ui.row { anchor = "bottom", width = "100%", y = -34, padding = { 0, 40 }, align = "end", justify = "between",
            ui.col { gap = 2,
                ui.text { class = "title", font_size = 40, text = function() return level() and level().title or "Loading" end },
                ui.text { class = "dim", font_size = 20, text = function() return session_line(Session.launch) end },
            },
            ui.text { class = "dim", font_size = 18, tabular = true, text = function()
                local _, text = self:progress()
                return text
            end },
        },
        ui.box { anchor = "bottom_left", height = 6, background = "$text", width = function()
            bar = math.max(bar, (self:progress()))
            return string.format("%.1f%%", bar * 100)
        end },
    }
end

return LoadingScreen
