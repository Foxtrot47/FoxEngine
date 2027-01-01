-- Debug readout of an AI driver's duel (above the pedals): what it is doing, what it
-- plans and its targets. Shows while an AI drives the car on camera and races
-- another (Pause > Debug > AI driver).

local Format = require("UI.Format")
local Layout = require("UI.Hud.Layout")
local Session = require("Game.Session")
local Settings = require("Game.Settings")

local ui = fox.ui
local values = Settings.values

local Duel = {}

local function lane_slot_name(count, index)
    if not index then return "?" end
    if count == 2 then
        return index == 0 and "Left" or "Right"
    end
    if index == 0 then return "Left" end
    if index == 1 then return "Middle" end
    return "Right"
end

-- { title, now, plan, detail } of a car racing another, or nil in clear air.
-- ai: sector4.AIDriverState. units: the player's speed unit.
function Duel.describe(ai, car, units)
    if not ai or ai.status ~= "driving" then return nil end
    local move = ai.move or "none"
    local sbs = ai.side_by_side or 0
    local traffic = ai.traffic or "clear"
    local active = sbs >= 2 or move ~= "none" or traffic == "alongside" or traffic == "passing"
    if not active then return nil end

    local corner = (ai.move_corner and ai.move_corner > 0) and ("T" .. tostring(ai.move_corner)) or "next corner"
    local line = ai.line or "optimal"

    -- Header
    local title = "DUEL: FOLLOWING"
    if move == "inside" or move == "outside" or move == "cutback" or move == "divebomb" or move == "attack" then
        title = sbs >= 2 and string.format("DUEL: ATTACKING (%d-WIDE)", sbs) or "DUEL: ATTACKING"
    elseif move == "cover" or move == "late_block" or move == "concede" then
        title = sbs >= 2 and string.format("DUEL: DEFENDING (%d-WIDE)", sbs) or "DUEL: DEFENDING"
    elseif sbs >= 2 then
        title = string.format("DUEL: SIDE-BY-SIDE (%d-WIDE)", sbs)
    elseif traffic == "passing" then
        title = "TRAFFIC: PASSING"
    end

    -- What it is currently doing
    local now_text
    if sbs >= 2 then
        now_text = string.format("Now: %d-wide %s lane (%s)", sbs, lane_slot_name(sbs, ai.lane_index), line)
    elseif traffic == "alongside" then
        now_text = string.format("Now: Alongside rival (%s)", line)
    elseif traffic == "passing" then
        now_text = string.format("Now: Going round slower car (%s)", line)
    elseif traffic == "following" and ai.gap then
        now_text = string.format("Now: Following %.1f m behind (%s)", ai.gap, line)
    else
        now_text = string.format("Now: On %s", line)
    end
    if ai.squeezing then
        now_text = now_text .. "  [SQUEEZING]"
    end

    -- What it is going to do
    local lead = ai.pass_lead or 0
    local lead_str = math.abs(lead) >= 0.1 and string.format(" (exit lead %+.1f m)", lead) or ""
    local plan_text
    if move == "inside" then
        plan_text = string.format("Plan: Overtake INSIDE at %s%s", corner, lead_str)
    elseif move == "outside" then
        plan_text = string.format("Plan: Overtake OUTSIDE at %s%s", corner, lead_str)
    elseif move == "cutback" then
        plan_text = string.format("Plan: Switchback CUTBACK at %s%s", corner, lead_str)
    elseif move == "divebomb" then
        plan_text = string.format("Plan: DIVEBOMB inside at %s%s", corner, lead_str)
    elseif move == "attack" then
        plan_text = string.format("Plan: Looking for opening at %s (chance %.0f%%)", corner, (ai.chance or 0) * 100)
    elseif move == "cover" then
        plan_text = string.format("Plan: Defend INSIDE at %s (%s)", corner, line)
    elseif move == "late_block" then
        plan_text = string.format("Plan: LATE BLOCK at %s", corner)
    elseif move == "concede" then
        plan_text = string.format("Plan: Concede inside, hold outside at %s", corner)
    elseif move == "follow" then
        plan_text = string.format("Plan: Hold station into %s (no clean pass)", corner)
    elseif sbs >= 2 then
        plan_text = "Plan: Hold side-by-side lane through corner"
    else
        plan_text = "Plan: Clear obstacle and rejoin optimal"
    end

    -- Live lateral / speed targets
    local lat_str = (ai.lateral and ai.lane)
        and string.format("Lat: %+.1f -> %+.1f m", ai.lateral, ai.lane)
        or string.format("Line: %s", line)
    local spd_str = ""
    if ai.target_speed then
        local target, unit = Format.speed(ai.target_speed, units)
        spd_str = car and car.speed
            and string.format("Spd: %.0f / %.0f %s", Format.speed(car.speed, units), target, unit)
            or string.format("Tgt: %.0f %s", target, unit)
    end
    local brake_str = (ai.brake_offset and math.abs(ai.brake_offset) >= 0.4)
        and string.format("  Brake %+.1fm", ai.brake_offset) or ""
    local detail_text = lat_str .. (spd_str ~= "" and ("   " .. spd_str) or "") .. brake_str

    return {
        title = title,
        now = now_text,
        plan = plan_text,
        detail = detail_text,
    }
end

function Duel.build()
    local frame, info
    local function current()
        if frame ~= fox.time.frame then
            local car = Session.car()
            local ai = values.debug_duel and car and sector4.ai.state(car)
            frame, info = fox.time.frame, ai and Duel.describe(ai, car, values.units) or nil
        end
        return info
    end
    local function line(field, props)
        props.text = function() return current() and current()[field] or "" end
        return ui.text(props)
    end
    return ui.col { class = "widget", anchor = "bottom", y = -124, width = Layout.DUEL_WIDTH,
        padding = { 8, 12 }, gap = 2, update_rate = 15,
        visible = function() return current() ~= nil end,
        line("title", { class = "label", font = "semibold" }), line("now", { font_size = 16 }),
        line("plan", { font_size = 16 }), line("detail", { font_size = 16, color = "$text_dim", tabular = true }),
    }
end

return Duel
