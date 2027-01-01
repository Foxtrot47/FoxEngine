local SolarPosition = require("Game.SolarPosition")

local test = fox.test
local EPS = 1e-6

test.case("noon sun is due south at 90 - latitude + declination", function()
    local elevation, azimuth = SolarPosition.sun(12, 45, 10)
    test.expect_near(elevation, 55, EPS)
    test.expect_near(azimuth, 180, EPS)
end)

test.case("morning sun is in the east, evening sun in the west", function()
    local _, morning = SolarPosition.sun(8, 45, 0)
    local _, evening = SolarPosition.sun(16, 45, 0)
    test.expect(morning > 90 and morning < 180, "morning azimuth " .. morning)
    test.expect(evening > 180 and evening < 270, "evening azimuth " .. evening)
end)

test.case("equinox sun rises at 06:00 due east and is lowest at midnight", function()
    local rise_elevation, rise_azimuth = SolarPosition.sun(6, 34, 0)
    test.expect_near(rise_elevation, 0, EPS)
    test.expect_near(rise_azimuth, 90, EPS)
    local midnight = SolarPosition.sun(0, 34, 0)
    test.expect_near(midnight, -56, EPS)
end)

test.case("declination peaks near the June solstice", function()
    test.expect(SolarPosition.declination(172) > 23.3, "solstice declination")
    test.expect(math.abs(SolarPosition.declination(81)) < 1.0, "equinox declination")
end)

test.case("format_clock wraps and rounds to minutes", function()
    test.expect_eq(SolarPosition.format_clock(6.5), "06:30")
    test.expect_eq(SolarPosition.format_clock(25.25), "01:15")
    test.expect_eq(SolarPosition.format_clock(23.9999), "00:00")
end)
