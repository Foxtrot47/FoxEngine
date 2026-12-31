local CarSpawn = require("Actors.CarSpawn")

local test = fox.test
local EPS = 1e-6

test.case("approach moves towards the target without overshooting", function()
    test.expect_near(CarSpawn.approach(0, 1, 0.25), 0.25, EPS)
    test.expect_near(CarSpawn.approach(0.9, 1, 0.25), 1, EPS)
    test.expect_near(CarSpawn.approach(0, -1, 0.25), -0.25, EPS)
    test.expect_near(CarSpawn.approach(-0.9, -1, 0.25), -1, EPS)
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
