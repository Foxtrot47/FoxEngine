local Format = require("UI.Format")
local test = fox.test

test.case("lap carries milliseconds into seconds and minutes", function()
    test.expect_eq(Format.lap(78.2346), "1:18.235")
    test.expect_eq(Format.lap(59.9996), "1:00.000")
    test.expect_eq(Format.lap(125.5), "2:05.500")
    test.expect_eq(Format.lap(0), "0:00.000")
end)

test.case("no time and impossible times show dashes", function()
    for _, seconds in ipairs({ -1, math.huge, -math.huge, 0 / 0 }) do
        test.expect_eq(Format.lap(seconds), "-:--.---")
        test.expect_eq(Format.sector(seconds), "--.---")
        test.expect_eq(Format.duration(seconds), "0:00")
    end
    test.expect_eq(Format.lap(nil), "-:--.---")
end)

test.case("counts and aid levels read as words", function()
    test.expect_eq(Format.count(1, "lap"), "1 lap")
    test.expect_eq(Format.count(5, "lap"), "5 laps")
    test.expect_eq(Format.aid_level(0), "Off")
    test.expect_eq(Format.aid_level(5), "5")
end)

test.case("delta always shows its sign", function()
    test.expect_eq(Format.delta(0.25), "+0.250")
    test.expect_eq(Format.delta(-1.5, 1), "-1.5")
end)

test.case("duration adds hours only when needed", function()
    test.expect_eq(Format.duration(75.9), "1:15")
    test.expect_eq(Format.duration(3725), "1:02:05")
end)

test.case("gear names reverse, neutral and forward gears", function()
    test.expect_eq(Format.gear(-1), "R")
    test.expect_eq(Format.gear(0), "N")
    test.expect_eq(Format.gear(4), "4")
end)

test.case("speed converts to the player's unit", function()
    test.expect_near(Format.speed(-10, "kmh"), 36, 1e-6)
    test.expect_near(Format.speed(10, "mph"), 22.369363, 1e-6)
end)

test.case("car splits model and number off a livery name", function()
    test.expect_eq({ Format.car("Porsche 911 GT3 R (992, 2026) - The Bend Manthey #92") }, { "Porsche 911 GT3 R", "92" })
    test.expect_eq({ Format.car("BMWM4GT3") }, { "BMWM4GT3" })
end)
