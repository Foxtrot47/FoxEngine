local Flags = require("UI.Hud.Flags")
local test = fox.test

local function draw(flag, phase)
    local lines = {}
    for line = 0, 8 do
        local dots = {}
        for column = 0, 15 do dots[#dots + 1] = Flags.lit(flag, column, line, phase or 0) and "#" or "." end
        lines[#lines + 1] = table.concat(dots)
    end
    return lines
end

test.case("a waved yellow swaps the halves of the panel", function()
    test.expect_eq(draw("yellow", 0)[1], "########........")
    test.expect_eq(draw("yellow", 1)[1], "........########")
end)

test.case("a full course yellow spells FCY inside a border", function()
    test.expect_eq(draw("full_yellow"), {
        "################",
        "#..............#",
        "#.###.###.#.#..#",
        "#.#...#...#.#..#",
        "#.##..#....#...#",
        "#.#...#....#...#",
        "#.#...###..#...#",
        "#..............#",
        "################",
    })
end)

test.case("the start lights come on one by one and all go out together", function()
    test.expect_eq(draw("lights", 2)[1], "................")
    test.expect_eq(draw("lights", 0)[5], "................")
    test.expect_eq(draw("lights", 2)[5], ".##.##..........")
    test.expect_eq(draw("lights", 5)[5], ".##.##.##.##.##.")
end)
