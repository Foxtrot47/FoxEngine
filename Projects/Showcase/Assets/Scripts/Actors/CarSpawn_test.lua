local CarSpawn = require("Actors.CarSpawn")

local test = fox.test
local EPS = 1e-6

test.case("approach moves towards the target without overshooting", function()
    test.expect_near(CarSpawn.approach(0, 1, 0.25), 0.25, EPS)
    test.expect_near(CarSpawn.approach(0.9, 1, 0.25), 1, EPS)
    test.expect_near(CarSpawn.approach(0, -1, 0.25), -0.25, EPS)
    test.expect_near(CarSpawn.approach(-0.9, -1, 0.25), -1, EPS)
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

test.case("the pad keeps steering while its stick is centred, until a key is pressed", function()
    test.expect(not CarSpawn.steers_with_pad(false, 0, 0))
    test.expect(CarSpawn.steers_with_pad(false, 0.1, 0))
    test.expect(CarSpawn.steers_with_pad(true, 0, 0))
    test.expect(not CarSpawn.steers_with_pad(true, 0, 1))
    test.expect(CarSpawn.steers_with_pad(false, -0.8, 1))
end)

test.case("steering is assisted on keys and pad, not on a wheel", function()
    test.expect(CarSpawn.assists_steering(true, { connected = false, is_wheel = false }))
    test.expect(CarSpawn.assists_steering(true, { connected = true, is_wheel = false }))
    test.expect(not CarSpawn.assists_steering(true, { connected = true, is_wheel = true }))
    test.expect(not CarSpawn.assists_steering(false, { connected = true, is_wheel = false }))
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
    test.expect_eq(CarSpawn.ai_label({ status = "driving", lap_time = 0, last_lap = 0, traffic = "alongside",
                                       move = "inside", move_corner = 2, brake_offset = 2.1 }),
                   "AI driver: out lap   alongside   inside T2 (+2 m)")
    test.expect_eq(CarSpawn.ai_label({ status = "driving", laps = 0, lap_time = 4, last_lap = 0, best_lap = 0,
                                       mistake_corner = 0, traffic = "following", gap = 12.4 }),
                   "AI driver: lap 1  0:04.000   following 12 m")
    test.expect_eq(CarSpawn.ai_label({ status = "recovering", laps = 0, lap_time = 4, last_lap = 0, best_lap = 0,
                                       mistake_corner = 0, traffic = "yielding" }),
                   "AI driver: lap 1  0:04.000   recovering, waiting for traffic")
end)

test.case("duel_info returns nil in clear air and describes active duels", function()
    test.expect(CarSpawn.duel_info({ status = "driving", move = "none", side_by_side = 0, traffic = "clear" }) == nil)

    local atk = CarSpawn.duel_info({
        status = "driving", move = "inside", move_corner = 3, side_by_side = 2, lane_index = 1,
        line = "lane2_1", pass_lead = 2.4, lateral = 1.5, lane = 2.1, target_speed = 40,
    }, { speed = 42 })
    test.expect_eq(atk.role, "attack")
    test.expect_eq(atk.title, "DUEL: ATTACKING (2-WIDE)")
    test.expect_eq(atk.now, "Now: 2-wide Right lane (lane2_1)")
    test.expect_eq(atk.plan, "Plan: Overtake INSIDE at T3 (exit lead +2.4 m)")

    local def = CarSpawn.duel_info({
        status = "driving", move = "cover", move_corner = 7, side_by_side = 0,
        line = "cover7", traffic = "clear",
    })
    test.expect_eq(def.role, "defend")
    test.expect_eq(def.title, "DUEL: DEFENDING")
    test.expect_eq(def.plan, "Plan: Defend INSIDE at T7 (cover7)")
end)
