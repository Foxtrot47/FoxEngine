-- The project's cars by racing class, and the one chosen in the menu.

local Format = require("UI.Format")
local Levels = require("Game.Levels")
local Settings = require("Game.Settings")

local Cars = {}

-- The values of "game"/"class" in a vehicle.json, in the order menus show them.
Cars.CLASSES = {
    { id = "hypercar", label = "Hypercar" }, -- LMDh and LMH
    { id = "gt3", label = "GT3" },
    { id = "gte", label = "GTE" },
    { id = "formula_e", label = "Formula E" },
}

local rank = {}
for i, class in ipairs(Cars.CLASSES) do rank[class.id] = i end

local list

-- Every car that can be raced, by class and path:
-- { path, name, number, class (of CLASSES), power (W), mass (kg), version }.
function Cars.list()
    if list then return list end
    list = {}
    for _, path in ipairs(fox.vehicle.definitions()) do
        local ok, info = pcall(fox.vehicle.info, path)
        local class = ok and Cars.CLASSES[rank[info.game.class]]
        if class then
            local name, number = Format.car(info.name)
            list[#list + 1] = { path = path, name = name, number = number, class = class, power = info.power,
                                mass = info.mass, version = info.name:match("%b()") }
        elseif ok then
            fox.log.warn(string.format("%s: unknown \"game\"/\"class\" %s", path, tostring(info.game.class)))
        else
            fox.log.warn(tostring(info))
        end
    end
    table.sort(list, function(a, b)
        if a.class ~= b.class then return rank[a.class.id] < rank[b.class.id] end
        return a.path < b.path
    end)
    -- Cars of the same name show their version: "Peugeot 9X8 (2024)".
    local count = {}
    for _, car in ipairs(list) do count[car.name] = (count[car.name] or 0) + 1 end
    for _, car in ipairs(list) do
        if count[car.name] > 1 and car.version then car.name = car.name .. " " .. car.version end
    end
    return list
end

-- The car of the next session: the saved choice, or the first car when that is gone.
function Cars.chosen()
    return Levels.find(Cars.list(), Settings.values.session_vehicle)
end

-- Paths of the cars that race against one, all of its class. Its own model comes last:
-- a field smaller than the class does without it. Empty for a car that is not in the list.
function Cars.rivals(path, cars)
    cars = cars or Cars.list()
    local car = nil
    for _, candidate in ipairs(cars) do
        if candidate.path == path then car = candidate end
    end
    local after, before = {}, {}
    local passed = false
    for _, other in ipairs(cars) do
        if car and other.class == car.class and other ~= car then
            local part = passed and after or before
            part[#part + 1] = other.path
        end
        passed = passed or other == car
    end
    table.move(before, 1, #before, #after + 1, after)
    if car then after[#after + 1] = path end
    return after
end

return Cars
