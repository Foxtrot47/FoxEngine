-- Apparent sun position for a time of day, latitude and solar declination.
-- Azimuth is a compass bearing (0 = north, 90 = east); elevation is degrees
-- above the horizon. Hour angle is solar time: 12 is local solar noon.

local SolarPosition = {}

--- Solar declination in degrees for a day of the year (1..365), Cooper (1969).
function SolarPosition.declination(day_of_year)
    return 23.44 * math.sin(math.rad(360 * (284 + day_of_year) / 365))
end

--- Returns elevation, azimuth (degrees) for solar `hour` (0..24).
function SolarPosition.sun(hour, latitude, declination)
    local h = math.rad(15 * (hour - 12))
    local phi = math.rad(latitude)
    local delta = math.rad(declination)
    local east = -math.cos(delta) * math.sin(h)
    local north = math.cos(phi) * math.sin(delta) - math.sin(phi) * math.cos(delta) * math.cos(h)
    local up = math.sin(phi) * math.sin(delta) + math.cos(phi) * math.cos(delta) * math.cos(h)
    local elevation = math.deg(math.asin(math.max(-1, math.min(1, up))))
    local azimuth = math.deg(math.atan(east, north)) % 360
    return elevation, azimuth
end

--- "HH:MM" for an hour value, wrapped to 0..24.
function SolarPosition.format_clock(hour)
    local minutes = math.floor((hour % 24) * 60 + 0.5) % (24 * 60)
    return string.format("%02d:%02d", minutes // 60, minutes % 60)
end

return SolarPosition
