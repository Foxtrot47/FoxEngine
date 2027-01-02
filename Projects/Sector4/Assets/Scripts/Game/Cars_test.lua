local Cars = require("Game.Cars")
local test = fox.test

test.case("every installed car has a known class", function()
    local listed = {}
    for _, car in ipairs(Cars.list()) do listed[car.path] = true end
    for _, path in ipairs(fox.vehicle.definitions()) do
        test.expect(listed[path], path .. " is not in Cars.list()")
    end
end)

test.case("rivals are of the same class, the own model last", function()
    local gt3, gte = Cars.CLASSES[2], Cars.CLASSES[3]
    local cars = { { path = "a", class = gt3 }, { path = "b", class = gt3 }, { path = "c", class = gt3 },
                   { path = "d", class = gte } }
    test.expect_eq(table.concat(Cars.rivals("b", cars), " "), "c a b")
    test.expect_eq(table.concat(Cars.rivals("a", cars), " "), "b c a")
    test.expect_eq(table.concat(Cars.rivals("d", cars), " "), "d")
    test.expect_eq(#Cars.rivals("missing", cars), 0)
end)
