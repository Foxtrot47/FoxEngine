-- The rev counter (bottom right): a ring of engine speed around gear and speed,
-- with the driver aids beside them.

local Format = require("UI.Format")
local Session = require("Game.Session")
local Settings = require("Game.Settings")

local ui = fox.ui
local values = Settings.values

local Gauge = {}

local k_size = 296
local k_sweep = 140       -- degrees either side of the top
local k_shiftWindow = 0.1 -- share of the limiter below the shift point that is yellow

-- Ring colour at a share of the rev limit.
function Gauge.rev_color(ratio, shift, blink)
    if ratio >= shift then return blink and "$blue" or "$loss" end
    if ratio >= shift - k_shiftWindow then return "$warning" end
    return "$text"
end

local function dial(hud)
    return ui.canvas { width = k_size, height = k_size, draw = function(c, w)
        local car, t = Session.car(), hud.telemetry
        if not car or not t.rpm then return end
        local cx, r = w / 2, w / 2 - 12
        local limiter, shift = car.limiter_rpm, hud.shift_light
        local ratio = math.max(0, math.min(1, t.rpm / limiter))
        c:circle(cx, cx, w / 2, "$panel")
        c:arc(cx, cx, r, 14, -k_sweep, k_sweep, "#ffffff20")
        c:arc(cx, cx, r, 14, -k_sweep + 2 * k_sweep * shift, k_sweep, "$loss/0.5")
        local blink = ratio >= 0.985 and fox.time.real_time * 12 % 2 < 1
        c:arc(cx, cx, r, 14, -k_sweep, -k_sweep + 2 * k_sweep * ratio, Gauge.rev_color(ratio, shift, blink))
        -- One gap every 1000 rpm.
        for rpm = 1000, limiter - 1, 1000 do
            local angle = math.rad(-k_sweep + 2 * k_sweep * rpm / limiter)
            local dx, dy = math.sin(angle), -math.cos(angle)
            c:line(cx + dx * (r - 8), cx + dy * (r - 8), cx + dx * (r + 8), cx + dy * (r + 8), "#0a0b0d", 2)
        end
        c:text(cx, 112, Format.gear(t.gear or 0), "$text", { font = "bold", size = 116, align = "center", valign = "center" })
        local speed, unit = Format.speed(t.speed or 0, values.units)
        c:text(cx, 197, string.format("%.0f", speed), "$text",
               { font = "semibold", size = 40, align = "center", valign = "center", tabular = true })
        c:text(cx, 226, unit, "$text_dim", { size = 15, align = "center", valign = "center" })

        local function lamp(x, y, text, color) c:text(x, y, text, color,
            { font = "semibold", size = 15, align = "center", valign = "center" }) end
        lamp(54, 176, "TC " .. Format.aid_level(car.traction_control_level),
             t.tc_active and "$blue_text" or car.traction_control and "$text" or "#ffffff40")
        lamp(w - 54, 176, "ABS", t.abs_active and "$warning" or car.abs and "$text" or "#ffffff40")
        lamp(w - 54, 130, car.automatic and "AUTO" or "MAN", "$text_dim")
        c:text(54, 130, ui.icons.bulb, car.headlights and "$blue_text" or "#ffffff40",
               { font = "icons", size = 24, align = "center", valign = "center" })
        lamp(cx, 262, string.format("%.0f rpm", t.rpm), "$text_dim")
    end }
end

function Gauge.build(hud)
    return ui.box { anchor = "bottom_right", x = -20, y = -20,
        visible = function() return values.hud_gauge and Session.car() ~= nil end, dial(hud) }
end

return Gauge
