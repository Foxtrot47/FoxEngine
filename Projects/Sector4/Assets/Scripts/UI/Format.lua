-- Text for lap times, gaps and speeds.

local Format = {}

local function is_time(seconds)
    return seconds ~= nil and seconds >= 0 and seconds < math.huge -- NaN is neither
end

-- "m:ss.mmm"; "-:--.---" for no time.
function Format.lap(seconds)
    if not is_time(seconds) then return "-:--.---" end
    local milliseconds = math.floor(seconds * 1000 + 0.5)
    return string.format("%d:%02d.%03d", milliseconds // 60000, milliseconds // 1000 % 60, milliseconds % 1000)
end

-- "ss.mmm" (sector times).
function Format.sector(seconds)
    if not is_time(seconds) then return "--.---" end
    return string.format("%.3f", seconds)
end

-- "+1.234" / "-0.250"
function Format.delta(seconds, decimals)
    if not seconds then return "" end
    return string.format("%+." .. (decimals or 3) .. "f", seconds)
end

-- "h:mm:ss" / "m:ss" (race duration).
function Format.duration(seconds)
    local whole = is_time(seconds) and math.floor(seconds) or 0
    if whole >= 3600 then return string.format("%d:%02d:%02d", whole // 3600, whole // 60 % 60, whole % 60) end
    return string.format("%d:%02d", whole // 60, whole % 60)
end

-- "1 lap", "5 laps"
function Format.count(count, noun)
    return string.format("%d %s%s", count, noun, count == 1 and "" or "s")
end

-- Traction control level: "5", "Off".
function Format.aid_level(level)
    return level > 0 and string.format("%d", level) or "Off"
end

function Format.gear(gear)
    if gear < 0 then return "R" end
    if gear == 0 then return "N" end
    return tostring(gear)
end

-- m/s in the player's unit, and that unit's name.
function Format.speed(metres_per_second, units)
    local value = math.abs(metres_per_second)
    if units == "mph" then return value * 2.2369363, "mph" end
    return value * 3.6, "km/h"
end

-- "Porsche 911 GT3 R (992, 2026) - Manthey #92" -> "Porsche 911 GT3 R", "92"
function Format.car(name)
    local number = name:match("#(%w+)")
    local model = name:gsub("%s*%(.*$", ""):gsub("%s+%-%s+.*$", ""):gsub("%s*#.*$", "")
    return model ~= "" and model or name, number
end

-- "Assets/Vehicles/BMWM4GT3/vehicle.json" -> "BMWM4GT3"
function Format.vehicle_folder(path)
    return path:match("([^/\\]+)[/\\][^/\\]*$") or path
end

return Format
