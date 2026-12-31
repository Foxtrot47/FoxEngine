local TireState = require("UI.TireState")
local test = fox.test

test.case("usage is the combined force over the tire's peak", function()
    test.expect_near(TireState.usage({ longitudinal_force = 3000, lateral_force = -4000, available_force = 10000 }), 0.5)
    test.expect_eq(TireState.usage({ longitudinal_force = 0, lateral_force = 0, available_force = 0 }), 0)
end)

test.case("sliding tells locking from spinning on the ground only", function()
    test.expect_eq(TireState.sliding({ contact = true, slip_ratio = -0.5 }), "lock")
    test.expect_eq(TireState.sliding({ contact = true, slip_ratio = 0.5 }), "spin")
    test.expect_eq(TireState.sliding({ contact = true, slip_ratio = 0.05 }), nil)
    test.expect_eq(TireState.sliding({ contact = false, slip_ratio = 0.9 }), nil)
end)
