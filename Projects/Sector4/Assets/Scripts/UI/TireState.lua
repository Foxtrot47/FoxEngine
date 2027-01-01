-- How hard a tire works, from one wheel of fox.Vehicle:telemetry().

local TireState = {}

-- Share of the tire's peak force in use, 0..1+.
function TireState.usage(wheel)
    if wheel.available_force <= 1 then return 0 end
    return math.sqrt(wheel.longitudinal_force ^ 2 + wheel.lateral_force ^ 2) / wheel.available_force
end

-- "lock", "spin" or nil from a wheel's slip ratio.
function TireState.sliding(wheel)
    if not wheel.contact then return nil end
    if wheel.slip_ratio < -0.2 then return "lock" end
    if wheel.slip_ratio > 0.2 then return "spin" end
    return nil
end

-- White while there is grip to spare, green near the peak, yellow over it, red
-- when locked or spinning.
function TireState.color(wheel)
    if TireState.sliding(wheel) then return "$loss" end
    local usage = TireState.usage(wheel)
    if usage > 0.97 then return "$warning" end
    if usage > 0.75 then return "$gain" end
    return "#c9cdd4"
end

return TireState
