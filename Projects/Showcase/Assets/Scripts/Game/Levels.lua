-- Titles of the project's levels for the menus.
--
-- Entries are keyed by scene name, not by path: a scene path in a script would
-- make `FoxProject publish` ship that scene. A scene missing here still appears,
-- titled after its file.

local Levels = {}

-- Path of the level a menu asked for, until it is loaded (Game/LoadingScreen.lua names it).
Levels.requested = nil

local CATALOG = {
    showcase = "PBR Showcase",
    actors = "Actors",
    shooting_range = "Shooting Range",
    suntemple = "Sun Temple",
    bistro = "Bistro",
    sponza = "Sponza",
    specgloss = "SpecGloss vs MetalRough",
}

local function scene_name(path) return path:match("([^/\\]+)%.json$") or path end

-- "my_new_map" -> "My New Map"
local function title_from_path(path)
    return (scene_name(path):gsub("_", " "):gsub("(%a)(%w*)", function(first, rest) return first:upper() .. rest end))
end

-- { path, id, title } of a scene path.
function Levels.get(path)
    local id = scene_name(path)
    return { path = path, id = id, title = CATALOG[id] or title_from_path(path) }
end

-- The levels of the scene paths, in their order.
function Levels.list(paths)
    local list = {}
    for i, path in ipairs(paths) do list[i] = Levels.get(path) end
    return list
end

return Levels
