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
    car.traction_control_level = 4
    test.expect_eq(CarSpawn.aids_label(car), "AUTO TC4 ABS")
    car.traction_control_active = true
    car.abs_active = true
    test.expect_eq(CarSpawn.aids_label(car), "AUTO [TC4] [ABS]")
    car.automatic = false
    car.traction_control = false
    car.abs = false
    test.expect_eq(CarSpawn.aids_label(car), "MAN")
    test.expect_eq(CarSpawn.aids_label(car, true), "MAN SA")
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

test.case("smooth_up follows a banked chassis without overshooting and stays unit length", function()
    local level = vec3(0, 1, 0)
    local banked = vec3(math.sin(math.rad(20)), math.cos(math.rad(20)), 0)
    local up = CarSpawn.smooth_up(level, banked, 1 / 60)
    test.expect(up.x > 0 and up.x < banked.x)
    test.expect_near(up:length(), 1, EPS)
    for _ = 1, 120 do
        up = CarSpawn.smooth_up(up, banked, 1 / 60)
    end
    test.expect_near(up.x, banked.x, 1e-3)
    test.expect_near(up.y, banked.y, 1e-3)
end)

test.case("pitch_view tilts forward and up together about the chassis right axis", function()
    local forward, up = CarSpawn.pitch_view(vec3(0, 0, 1), vec3(0, 1, 0), -5)
    test.expect_near(forward.y, -math.sin(math.rad(5)), EPS)
    test.expect_near(forward:length(), 1, EPS)
    test.expect_near(forward:dot(up), 0, EPS)
    test.expect_near(forward.x, 0, EPS)
    local same = CarSpawn.pitch_view(vec3(0, 0, 1), vec3(0, 1, 0), 0)
    test.expect_near(same.z, 1, EPS)
end)

test.case("slope_frame tilts a level view along the slope and keeps up perpendicular", function()
    local flat_forward, flat_up = CarSpawn.slope_frame(vec3(0, 0, 1), 0)
    test.expect_near(flat_forward.z, 1, EPS)
    test.expect_near(flat_up.y, 1, EPS)
    local forward, up = CarSpawn.slope_frame(vec3(1, 0, 0), -10)
    test.expect_near(forward.y, -math.sin(math.rad(10)), EPS)
    test.expect_near(forward:length(), 1, EPS)
    test.expect_near(up:length(), 1, EPS)
    test.expect_near(forward:dot(up), 0, EPS)
end)

test.case("format_lap carries seconds into minutes", function()
    test.expect_eq(CarSpawn.format_lap(78.2346), "1:18.235")
    test.expect_eq(CarSpawn.format_lap(59.9994), "0:59.999")
    test.expect_eq(CarSpawn.format_lap(125.5), "2:05.500")
end)

test.case("ai_label shows the lap being timed and the last and best laps", function()
    test.expect_eq(CarSpawn.ai_label({ status = "waiting", laps = 0, lap_time = 0, last_lap = 0, best_lap = 0 }),
                   "AI driver: waiting for racing lines")
    test.expect_eq(CarSpawn.ai_label({ status = "driving", laps = 0, lap_time = 0, last_lap = 0, best_lap = 0 }),
                   "AI driver: out lap")
    test.expect_eq(CarSpawn.ai_label({ status = "driving", laps = 2, lap_time = 12.5, last_lap = 79.1, best_lap = 78.6 }),
                   "AI driver: lap 3  0:12.500   last 1:19.100   best 1:18.600")
end)

test.case("ai_label shows a planned mistake and a recovery", function()
    test.expect_eq(CarSpawn.ai_label({ status = "driving", laps = 0, lap_time = 4, last_lap = 0, best_lap = 0,
                                       mistake = "spin", mistake_corner = 3 }),
                   "AI driver: lap 1  0:04.000   spin at T3")
    test.expect_eq(CarSpawn.ai_label({ status = "recovering", laps = 0, lap_time = 4, last_lap = 0, best_lap = 0,
                                       mistake_corner = 0 }),
                   "AI driver: lap 1  0:04.000   recovering")
end)

test.case("ai_label shows what traffic makes the driver do", function()
    test.expect_eq(CarSpawn.ai_label({ status = "driving", laps = 0, lap_time = 4, last_lap = 0, best_lap = 0,
                                       mistake_corner = 0, traffic = "following", gap = 12.4 }),
                   "AI driver: lap 1  0:04.000   following 12 m")
    test.expect_eq(CarSpawn.ai_label({ status = "recovering", laps = 0, lap_time = 4, last_lap = 0, best_lap = 0,
                                       mistake_corner = 0, traffic = "yielding" }),
                   "AI driver: lap 1  0:04.000   recovering, waiting for traffic")
end)
