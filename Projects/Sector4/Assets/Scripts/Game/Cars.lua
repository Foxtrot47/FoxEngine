-- The project's cars, and the one chosen in the menu.

local Format = require("UI.Format")
local Levels = require("Game.Levels")
local Settings = require("Game.Settings")

local Cars = {}

local list

-- Every car that can be described: { path, name, number, power (W), mass (kg), version }.
function Cars.list()
    if list then return list end
    list = {}
    for _, path in ipairs(fox.vehicle.definitions()) do
        local ok, info = pcall(fox.vehicle.info, path)
        if ok then
            local name, number = Format.car(info.name)
            list[#list + 1] = { path = path, name = name, number = number, power = info.power, mass = info.mass,
                                version = info.name:match("%b()") }
        else
            fox.log.warn(tostring(info))
        end
    end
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

return Cars
