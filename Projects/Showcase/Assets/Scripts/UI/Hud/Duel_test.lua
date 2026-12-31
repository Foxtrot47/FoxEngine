local Duel = require("UI.Hud.Duel")
local test = fox.test

test.case("describes a duel, and nothing in clear air", function()
    test.expect(Duel.describe({ status = "driving", move = "none", side_by_side = 0, traffic = "clear" }) == nil)

    local atk = Duel.describe({
        status = "driving", move = "inside", move_corner = 3, side_by_side = 2, lane_index = 1,
        line = "lane2_1", pass_lead = 2.4, lateral = 1.5, lane = 2.1, target_speed = 40,
    }, { speed = 42 })
    test.expect_eq(atk.title, "DUEL: ATTACKING (2-WIDE)")
    test.expect_eq(atk.now, "Now: 2-wide Right lane (lane2_1)")
    test.expect_eq(atk.plan, "Plan: Overtake INSIDE at T3 (exit lead +2.4 m)")
    test.expect_eq(atk.detail, "Lat: +1.5 -> +2.1 m   Spd: 151 / 144 km/h")
    local mph = Duel.describe({ status = "driving", move = "inside", target_speed = 40, line = "x" }, { speed = 42 }, "mph")
    test.expect_eq(mph.detail, "Line: x   Spd: 94 / 89 mph")

    local def = Duel.describe({
        status = "driving", move = "cover", move_corner = 7, side_by_side = 0,
        line = "cover7", traffic = "clear",
    })
    test.expect_eq(def.title, "DUEL: DEFENDING")
    test.expect_eq(def.plan, "Plan: Defend INSIDE at T7 (cover7)")
end)
