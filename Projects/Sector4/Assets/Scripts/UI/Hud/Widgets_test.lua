local Gauge = require("UI.Hud.Gauge")
local LapCard = require("UI.Hud.LapCard")
local Mfd = require("UI.Hud.Mfd")
local Settings = require("Game.Settings")
local Standings = require("UI.Hud.Standings")
local test = fox.test

test.case("standings keep the leaders and the cars around the own one", function()
    test.expect_eq(Standings.window(4, 2, 6), { 1, 2, 3, 4 })
    test.expect_eq(Standings.window(20, 12, 8), { 1, 2, 3, 10, 11, 12, 13, 14 })
    test.expect_eq(Standings.window(20, 1, 8), { 1, 2, 3, 4, 5, 6, 7, 8 })
    test.expect_eq(Standings.window(20, 20, 8), { 1, 2, 3, 16, 17, 18, 19, 20 })
end)

test.case("sector colours rank session best over own best over slower", function()
    test.expect_eq(LapCard.time_color(nil), "transparent")
    test.expect_eq(LapCard.time_color(20, 20, 20), "$best")
    test.expect_eq(LapCard.time_color(20, 20, 19), "$gain")
    test.expect_eq(LapCard.time_color(21, 20, 19), "#c79a12")
end)

test.case("the rev ring warns before the shift point", function()
    test.expect_eq(Gauge.rev_color(0.5, 0.96), "$text")
    test.expect_eq(Gauge.rev_color(0.9, 0.96), "$warning")
    test.expect_eq(Gauge.rev_color(0.97, 0.96), "$loss")
end)

test.case("the MFD turns through its pages, then hides", function()
    local seen = {}
    for i = 1, #Mfd.PAGES do
        seen[i] = Mfd.page().id
        Mfd.turn()
    end
    test.expect_eq(seen, { "relative", "timing", "tires", "electronics" })
    test.expect(not Settings.values.hud_mfd)
    Mfd.turn()
    test.expect(Settings.values.hud_mfd)
    test.expect_eq(Mfd.page().id, "relative")
end)

test.case("the MFD changes the picked aid within its range, on the Electronics page only", function()
    local car = { traction_control_level = 9, abs = true }
    Settings.values.hud_mfd_page = "relative"
    Mfd.move(1)
    Mfd.adjust(car, 1)
    test.expect_eq(car.traction_control_level, 9)
    test.expect_eq(Mfd.page().id, "relative")
    Settings.values.hud_mfd_page = "electronics"
    for _ = 1, 3 do Mfd.adjust(car, 1) end
    test.expect_eq(car.traction_control_level, 10)
    for _ = 1, 12 do Mfd.adjust(car, -1) end
    test.expect_eq(Mfd.SETTINGS[1].text(car), "Off")
    Mfd.move(1)
    Mfd.adjust(car, -1)
    test.expect(not car.abs)
    Mfd.adjust(car, 1)
    test.expect(car.abs)
    Mfd.move(1)
    Mfd.adjust(car, 1)
    test.expect_eq(car.traction_control_level, 1, "past the last setting comes the first")
end)
