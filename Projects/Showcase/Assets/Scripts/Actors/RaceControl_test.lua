local RaceControl = require("Actors.RaceControl")

local test = fox.test
local EPS = 1e-6

test.case("parse_list splits on commas and trims", function()
    local list = RaceControl.parse_list(" Assets/A/vehicle.json, ,Assets/B/vehicle.json ")
    test.expect_eq(#list, 2)
    test.expect_eq(list[1], "Assets/A/vehicle.json")
    test.expect_eq(list[2], "Assets/B/vehicle.json")
    test.expect_eq(#RaceControl.parse_list(""), 0)
end)

test.case("grid_offset staggers two columns one slot spacing apart", function()
    local back, lateral = RaceControl.grid_offset(0, 8, 3.5, 1)
    test.expect_near(back, 0, EPS)
    test.expect_near(lateral, 0, EPS)
    back, lateral = RaceControl.grid_offset(1, 8, 3.5, -1)
    test.expect_near(back, 8, EPS)
    test.expect_near(lateral, -3.5, EPS)
    back, lateral = RaceControl.grid_offset(4, 8, 3.5, -1)
    test.expect_near(back, 32, EPS)
    test.expect_near(lateral, 0, EPS)
end)

test.case("yaw_of turns +Z toward +X", function()
    test.expect_near(RaceControl.yaw_of(vec3(0, 0, 1)), 0, EPS)
    test.expect_near(RaceControl.yaw_of(vec3(1, 0, 0)), 90, EPS)
end)

test.case("random is deterministic, in 0..1 and varies by slot", function()
    local a = RaceControl.random(1, 3, 1)
    test.expect_eq(a, RaceControl.random(1, 3, 1))
    test.expect(a >= 0 and a <= 1)
    test.expect(a ~= RaceControl.random(1, 4, 1))
end)

test.case("start_slot places the player in the field", function()
    test.expect_eq(RaceControl.start_slot("pole", 10), 0)
    test.expect_eq(RaceControl.start_slot("middle", 10), 5)
    test.expect_eq(RaceControl.start_slot("back", 10), 9)
end)
