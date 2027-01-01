local Levels = require("Game.Levels")
local test = fox.test

test.case("levels are listed by kind and unknown scenes stay reachable", function()
    local paths = { "Assets/Scenes/monza.json", "Assets/Scenes/imola.json", "Assets/Scenes/my_new_map.json",
                    "Assets/Scenes/menu.json" }
    local function titles(kind)
        local list = {}
        for i, level in ipairs(Levels.list(paths, kind)) do list[i] = level.title end
        return list
    end
    test.expect_eq(titles("circuit"), { "Monza", "Imola", "My New Map" })
    test.expect_eq(titles("menu"), { "Menu" })
end)

test.case("every project level is known, with a length, picture and map for every circuit", function()
    for _, path in ipairs(fox.scene.list()) do
        local level = Levels.get(path)
        test.expect(level.known, path .. " is missing from Game/Levels.lua")
        test.expect(level.kind ~= "circuit" or level.length and level.picture and level.map, path .. " lacks a length, picture or map")
    end
    test.expect(Levels.menu(), "the project has no menu scene")
end)
