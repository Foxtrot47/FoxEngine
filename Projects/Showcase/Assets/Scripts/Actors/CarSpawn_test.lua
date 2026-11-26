local CarSpawn = require("Actors.CarSpawn")

local test = fox.test
local EPS = 1e-6

test.case("approach moves towards the target without overshooting", function()
    test.expect_near(CarSpawn.approach(0, 1, 0.25), 0.25, EPS)
    test.expect_near(CarSpawn.approach(0.9, 1, 0.25), 1, EPS)
    test.expect_near(CarSpawn.approach(0, -1, 0.25), -0.25, EPS)
    test.expect_near(CarSpawn.approach(-0.9, -1, 0.25), -1, EPS)
end)

test.case("rotate_y turns +Z towards +X", function()
    local right = CarSpawn.rotate_y(vec3(0, 0, 1), 90)
    test.expect_near(right.x, 1, EPS)
    test.expect_near(right.z, 0, EPS)
    local back = CarSpawn.rotate_y(vec3(0, 0, 1), 180)
    test.expect_near(back.z, -1, EPS)
end)

test.case("rotate_y keeps the heading on the ground plane", function()
    local turned = CarSpawn.rotate_y(vec3(1, 0, 0), 37)
    test.expect_near(turned.y, 0, EPS)
    test.expect_near(turned:length(), 1, EPS)
end)

test.case("gear_label names reverse, neutral and forward gears", function()
    test.expect_eq(CarSpawn.gear_label(-1), "R")
    test.expect_eq(CarSpawn.gear_label(0), "N")
    test.expect_eq(CarSpawn.gear_label(4), "4")
end)

test.case("aids_label shows the gearbox and active aids", function()
    local car = { automatic = true, traction_control = true, traction_control_active = false,
                  abs = true, abs_active = false }
    test.expect_eq(CarSpawn.aids_label(car), "AUTO TC ABS")
    car.traction_control_active = true
    car.abs_active = true
    test.expect_eq(CarSpawn.aids_label(car), "AUTO [TC] [ABS]")
    car.automatic = false
    car.traction_control = false
    car.abs = false
    test.expect_eq(CarSpawn.aids_label(car), "MAN")
end)

test.case("wants_reverse only at a standstill while braking", function()
    test.expect(CarSpawn.wants_reverse(1, true, 0, 0.5))
    test.expect(not CarSpawn.wants_reverse(-1, true, 0, 0.5))
    test.expect(not CarSpawn.wants_reverse(1, false, 0, 0.5))
    test.expect(not CarSpawn.wants_reverse(1, true, 0.5, 0.5))
end)

test.case("wants_forward only while reversed and throttling", function()
    test.expect(CarSpawn.wants_forward(-1, true, 0.5, 0))
    test.expect(not CarSpawn.wants_forward(1, true, 0.5, 0))
    test.expect(not CarSpawn.wants_forward(-1, false, 0.5, 0))
end)

test.case("next_camera_mode wraps and skips unusable modes", function()
    local all = function() return true end
    test.expect_eq(CarSpawn.next_camera_mode(1, 5, all), 2)
    test.expect_eq(CarSpawn.next_camera_mode(5, 5, all), 1)
    local no_mounts = function(index) return index ~= 2 and index ~= 3 end
    test.expect_eq(CarSpawn.next_camera_mode(1, 5, no_mounts), 4)
    test.expect_eq(CarSpawn.next_camera_mode(5, 5, no_mounts), 1)
    test.expect_eq(CarSpawn.next_camera_mode(3, 5, function() return false end), 3)
end)

test.case("trackside_spot stands ahead of the car on its right", function()
    local spec = { ahead = 90, side = 12 }
    local spot = CarSpawn.trackside_spot(vec3(10, 2, 20), vec3(0, 0, 1), spec)
    test.expect_near(spot.x, 22, EPS)
    test.expect_near(spot.y, 2, EPS)
    test.expect_near(spot.z, 110, EPS)
    local east = CarSpawn.trackside_spot(vec3(0, 0, 0), vec3(1, 0, 0), spec)
    test.expect_near(east.x, 90, EPS)
    test.expect_near(east.z, -12, EPS)
end)

test.case("trackside_expired once the car is past or far away", function()
    local spec = { pass = 45, max = 260 }
    local car, forward = vec3(0, 0, 0), vec3(0, 0, 1)
    test.expect(not CarSpawn.trackside_expired(vec3(10, 0, 90), car, forward, spec))
    test.expect(not CarSpawn.trackside_expired(vec3(10, 0, -44), car, forward, spec))
    test.expect(CarSpawn.trackside_expired(vec3(10, 0, -46), car, forward, spec))
    test.expect(CarSpawn.trackside_expired(vec3(0, 0, 261), car, forward, spec))
end)
