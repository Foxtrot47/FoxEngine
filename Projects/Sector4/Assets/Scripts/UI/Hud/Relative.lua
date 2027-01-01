-- Cars around another on the road: who is ahead and behind, in seconds.

local Relative = {}

-- cars: list of { s = m along the lap, progress = m raced (or nil), speed = m/s, ... }.
-- Returns `slots` entries ordered from the car farthest ahead to the farthest
-- behind with cars[own] in the middle; places without a car are false. Each
-- entry is { car, gap = s (+ ahead, - behind), laps = +1 when a lap ahead }.
function Relative.around(cars, own, length, slots)
    local me = cars[own]
    local list = {}
    for i, car in ipairs(cars) do
        local distance = (car.s - me.s + length / 2) % length - length / 2
        local laps = 0
        if car.progress and me.progress and i ~= own then
            laps = math.floor((car.progress - me.progress - distance) / length + 0.5)
        end
        -- The time the car behind needs to where the car ahead is.
        local speed = math.max(distance >= 0 and me.speed or car.speed, 10)
        list[#list + 1] = { car = car, distance = i == own and 0 or distance, gap = distance / speed, laps = laps,
                            own = i == own }
    end
    table.sort(list, function(a, b)
        if a.distance ~= b.distance then return a.distance > b.distance end
        return a.own and not b.own
    end)
    local at = 1
    for i, entry in ipairs(list) do if entry.own then at = i end end
    local rows, half = {}, slots // 2
    for i = 1, slots do rows[i] = list[at - half + i - 1] or false end
    return rows
end

return Relative
