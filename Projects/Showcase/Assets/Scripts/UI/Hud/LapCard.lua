-- Lap times of the car on camera (top right), and below them the lap under way
-- against the best lap: green while ahead, red while behind.

local Format = require("UI.Format")
local Session = require("Game.Session")
local Settings = require("Game.Settings")

local ui = fox.ui
local values = Settings.values

local LapCard = {}

local k_width = 236

-- Fill of a sector box: best of the session, own best, or slower.
function LapCard.time_color(time, best, overall)
    if not time then return "transparent" end
    if overall and time <= overall + 1e-6 then return "$best" end
    if best and time <= best + 1e-6 then return "$gain" end
    return "#c79a12"
end

local function line(label, text, color)
    return ui.row { class = "widget", width = k_width, height = 34, padding = { 0, 12 }, justify = "between",
        ui.text { class = "label", text = label },
        ui.text { class = "number", text = text, color = color },
    }
end

local function sector(hud, index)
    -- Best sector of the whole field in a race.
    local function overall()
        local race = Session.race()
        local best
        for _, entrant in ipairs(race and race.director and race.director.entrants or {}) do
            local time = entrant.timer.best_sectors[index]
            if time and (not best or time < best) then best = time end
        end
        return best
    end
    return ui.stack { grow = 1, height = 22, background = function()
            local timer = hud:lap_timer()
            if not timer then return "$panel" end
            local time = timer.sectors[index]
            if not time then
                -- The last lap's result stays until the sector is driven again.
                if timer.sector == index and timer.lap_start then return "#ffffff30" end
                return "$panel"
            end
            return LapCard.time_color(time, timer.best_sectors[index], overall())
        end,
        ui.text { "S" .. index, anchor = "center", font_size = 14 } }
end

local function delta_line(hud)
    local function delta()
        local timer = hud:lap_timer()
        return timer and timer:delta()
    end
    return ui.stack { class = "widget", width = k_width, height = 38, margin = { 4, 0, 0, 0 },
        visible = function() return values.hud_delta end,
        ui.box { width = 5, height = 38, background = function()
            local value = delta()
            return not value and "transparent" or value <= 0 and "$gain" or "$loss"
        end },
        ui.text { class = "number", font_size = 24, anchor = "center", text = function()
            local value = delta()
            return value and Format.delta(value) or "-"
        end },
    }
end

function LapCard.build(hud)
    local function timer_text(fn)
        return function()
            local timer = hud:lap_timer()
            return timer and fn(timer) or "-"
        end
    end
    local function time_or_dash(time) return time and Format.lap(time) or "-" end
    return ui.col { anchor = "top_right", x = -20, y = 20, width = k_width, update_rate = 30,
        visible = function() return hud:lap_timer() ~= nil and Session.car() ~= nil end,
        ui.col { gap = 1, visible = function() return values.hud_timing end,
            line("Lap", timer_text(function(timer)
                local race = Session.race()
                local laps = race and race.director and race.director.laps or 0
                local lap = math.max((timer.laps or 0) + 1, 1)
                return laps > 0 and string.format("%d/%d", math.min(lap, laps), laps) or lap
            end)),
            line("Last", timer_text(function(timer) return time_or_dash(timer.last) end),
                function()
                    local timer = hud:lap_timer()
                    return timer and timer.last and not timer.last_whole and "$text_dim" or "$text"
                end),
            line("Best", timer_text(function(timer) return time_or_dash(timer.best) end)),
            line("Current", timer_text(function(timer) return time_or_dash(timer:current()) end)),
            ui.row { gap = 1, sector(hud, 1), sector(hud, 2), sector(hud, 3) },
        },
        delta_line(hud),
    }
end

return LapCard
