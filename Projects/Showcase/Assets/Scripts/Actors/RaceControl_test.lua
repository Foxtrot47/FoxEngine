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

test.case("vehicle_name is the definition's folder", function()
    test.expect_eq(RaceControl.vehicle_name("Assets/Vehicles/BMWM4GT3/vehicle.json"), "BMWM4GT3")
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

test.case("count_laps counts line crossings both ways", function()
    test.expect_eq(RaceControl.count_laps(-1, 4000, 10, 4100), 0)
    test.expect_eq(RaceControl.count_laps(0, 10, 4090, 4100), -1)
    test.expect_eq(RaceControl.count_laps(2, 2000, 2100, 4100), 2)
end)

test.case("progress ranks a car on the next lap ahead", function()
    test.expect(RaceControl.progress(1, 50, 4000) > RaceControl.progress(0, 3990, 4000))
    test.expect(RaceControl.progress(0, 10, 4000) > RaceControl.progress(-1, 3990, 4000))
end)
