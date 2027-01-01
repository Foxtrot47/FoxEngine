local Relative = require("UI.Hud.Relative")
local test = fox.test

local function numbers(rows)
    local list = {}
    for i, row in ipairs(rows) do list[i] = row and row.car.number or 0 end
    return list
end

test.case("the own car is in the middle, across the line too", function()
    local cars = { { number = 1, s = 950, speed = 50 }, { number = 2, s = 20, speed = 50 }, { number = 3, s = 900, speed = 50 } }
    local rows = Relative.around(cars, 1, 1000, 5)
    test.expect_eq(numbers(rows), { 0, 2, 1, 3, 0 })
    test.expect_near(rows[2].gap, 1.4)
    test.expect_near(rows[4].gap, -1)
end)

test.case("cars a lap ahead or behind are told apart", function()
    local cars = { { number = 1, s = 500, progress = 1500, speed = 50 }, { number = 2, s = 450, progress = 2450, speed = 50 },
                   { number = 3, s = 550, progress = 550, speed = 50 }, { number = 4, s = 600, progress = 1600, speed = 50 } }
    local laps = {}
    for _, row in ipairs(Relative.around(cars, 1, 1000, 7)) do if row then laps[row.car.number] = row.laps end end
    test.expect_eq(laps, { 0, 1, -1, 0 })
end)
