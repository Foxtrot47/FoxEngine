-- Pedals (bottom centre): the last seconds of throttle and brake, a bar for each,
-- and the steering wheel's position.

local Session = require("Game.Session")
local Settings = require("Game.Settings")
local Theme = require("UI.Theme")

local ui = fox.ui
local values = Settings.values

local Pedals = {}

local k_rate = 60    -- samples per second
local k_height = 76
local k_wheelTurn = 135 -- degrees shown at full lock

-- Feeds the trace; called every frame with the car's telemetry.
function Pedals.sample(hud, actor, dt)
    local state = hud.pedals
    if not state or state.actor ~= actor or state.window ~= values.pedals_window then
        local capacity = values.pedals_window * k_rate
        state = { actor = actor, window = values.pedals_window, due = 0,
                  throttle = ui.series(capacity), brake = ui.series(capacity) }
        hud.pedals = state
    end
    state.due = math.min(state.due + dt * k_rate, 8)
    while state.due >= 1 do
        state.due = state.due - 1
        state.throttle:push(hud.telemetry.throttle_input)
        state.brake:push(hud.telemetry.brake_input)
    end
end

local function bar(hud, field, color)
    return ui.canvas { width = 16, height = k_height, draw = function(c, w, h)
        local value = math.max(0, math.min(1, hud.telemetry[field] or 0))
        -- A cap that lights at full travel, the bar below it.
        c:rect(0, 0, w, 5, value >= 0.99 and color or "#ffffff30")
        c:rect(0, 7, w, h - 7, "#ffffff16")
        c:rect(0, h - (h - 7) * value, w, (h - 7) * value, color)
    end }
end

function Pedals.build(hud)
    return ui.row { class = "widget", anchor = "bottom", y = -20, padding = 10, gap = 8,
        visible = function() return values.pedals and hud.pedals ~= nil and Session.car() ~= nil end,
        ui.canvas { width = 230, height = k_height, visible = function() return values.pedals_trace end,
            draw = function(c, w, h)
                for i = 0, 4 do c:rect(0, math.floor((h - 1) * i / 4), w, 1, "#ffffff14") end
                c:series(hud.pedals.throttle, 0, 1, w, h - 2, 0, 1, Theme.colors.throttle, 2.5)
                c:series(hud.pedals.brake, 0, 1, w, h - 2, 0, 1, Theme.colors.brake, 2.5)
            end },
        bar(hud, "brake_input", Theme.colors.brake),
        bar(hud, "throttle_input", Theme.colors.throttle),
        ui.canvas { width = k_height, height = k_height, visible = function() return values.pedals_steering end,
            draw = function(c, w)
                local cx, angle = w / 2, (hud.telemetry.steer_input or 0) * k_wheelTurn
                c:arc(cx, cx, cx - 5, 8, 0, 360, "#ffffff1c")
                c:arc(cx, cx, cx - 5, 8, angle - 9, angle + 9, Theme.colors.steer)
            end },
    }
end

return Pedals
