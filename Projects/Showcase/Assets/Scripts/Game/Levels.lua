-- What the game knows about its levels: names, kinds and pictures for the menus.
--
-- Entries are keyed by scene name, not by path: a scene path in a script would
-- make `FoxProject publish` ship that scene. A scene missing here still appears,
-- titled after its file. Pictures are listed so publish ships them.

local Levels = {}

-- kind: "circuit" or "menu".
-- race: the level has race control and a grid. place, length (m), map: of a circuit;
-- its picture and map (the loading screen's) come from Tools/track_pictures.py.
local CATALOG = {
    menu = { title = "Menu", kind = "menu" },
    delhi = { title = "Delhi", kind = "circuit", race = true, place = "India", length = 5099,
        picture = "Assets/UI/Levels/delhi.jpg", map = "Assets/UI/Levels/delhi_map.jpg" },
    hockenheim = { title = "Hockenheim", kind = "circuit", race = true, place = "Germany", length = 4561,
        picture = "Assets/UI/Levels/hockenheim.jpg", map = "Assets/UI/Levels/hockenheim_map.jpg" },
    imola = { title = "Imola", kind = "circuit", race = true, place = "Italy", length = 4899,
        picture = "Assets/UI/Levels/imola.jpg", map = "Assets/UI/Levels/imola_map.jpg" },
    istanbulpark = { title = "Istanbul Park", kind = "circuit", race = true, place = "Turkey", length = 5262,
        picture = "Assets/UI/Levels/istanbulpark.jpg", map = "Assets/UI/Levels/istanbulpark_map.jpg" },
    monza = { title = "Monza", kind = "circuit", race = true, place = "Italy", length = 5793,
        picture = "Assets/UI/Levels/monza.jpg", map = "Assets/UI/Levels/monza_map.jpg" },
    roadamerica = { title = "Road America", kind = "circuit", race = true, place = "Wisconsin, USA", length = 6440,
        picture = "Assets/UI/Levels/roadamerica.jpg", map = "Assets/UI/Levels/roadamerica_map.jpg" },
    zandvoort_plus = { title = "Zandvoort+", kind = "circuit", race = true, place = "Netherlands", length = 4203,
        picture = "Assets/UI/Levels/zandvoort_plus.jpg", map = "Assets/UI/Levels/zandvoort_plus_map.jpg" },
}

local function scene_name(path) return path:match("([^/\\]+)%.json$") or path end

-- "my_new_map" -> "My New Map"
local function title_from_path(path)
    return (scene_name(path):gsub("_", " "):gsub("(%a)(%w*)", function(first, rest) return first:upper() .. rest end))
end

-- { path, id, title, kind, race, place, length, picture, map } of a scene path.
function Levels.get(path)
    local id = scene_name(path)
    local known = CATALOG[id]
    return {
        path = path, id = id, known = known ~= nil,
        title = known and known.title or title_from_path(path), kind = known and known.kind or "circuit",
        race = known ~= nil and known.race == true, place = known and known.place or "",
        length = known and known.length, picture = known and known.picture, map = known and known.map,
    }
end

-- The levels of a kind among the scene paths, in their order.
function Levels.list(paths, kind)
    local list = {}
    for _, path in ipairs(paths) do
        local level = Levels.get(path)
        if level.kind == kind then list[#list + 1] = level end
    end
    return list
end

-- The entry of a list with that path, or the first one.
function Levels.find(list, path)
    for _, entry in ipairs(list) do
        if entry.path == path then return entry end
    end
    return list[1]
end

-- Path of the menu scene, or nil when the project has none.
function Levels.menu()
    local menu = Levels.list(fox.scene.list(), "menu")[1]
    return menu and menu.path
end

return Levels
