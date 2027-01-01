-- A map of the level's AI track with every car on it.

local Theme = require("UI.Theme")

local ui = fox.ui

local TrackMap = {}

local k_points = 260
local k_sectors = 3

-- The outline (x, y pairs of a closed lap) from the start of a sector to the start of the next.
function TrackMap.sector_part(points, sector)
    local count, part = #points // 2, {}
    for i = (sector - 1) * count // k_sectors, sector * count // k_sectors do
        local at = i % count * 2
        part[#part + 1], part[#part + 2] = points[at + 1], points[at + 2]
    end
    return part
end

-- Outline of the lap scaled into size x size points, north (+Z) up, and the
-- function mapping a world position into it.
local function outline(size, margin)
    local length = sector4.track.length
    local world, min_x, max_x, min_z, max_z = {}, math.huge, -math.huge, math.huge, -math.huge
    for i = 1, k_points do
        local p = sector4.track.point((i - 1) / k_points * length)
        world[i] = p
        min_x, max_x = math.min(min_x, p.x), math.max(max_x, p.x)
        min_z, max_z = math.min(min_z, p.z), math.max(max_z, p.z)
    end
    local scale = (size - 2 * margin) / math.max(max_x - min_x, max_z - min_z, 1)
    local offset_x = (size - (max_x - min_x) * scale) / 2
    local offset_y = (size - (max_z - min_z) * scale) / 2
    local function map(p) return offset_x + (p.x - min_x) * scale, offset_y + (max_z - p.z) * scale end
    local points = {}
    for _, p in ipairs(world) do
        local x, y = map(p)
        points[#points + 1], points[#points + 2] = x, y
    end
    return points, map
end

-- props: size (points), cars = function() returning { { position = Vec3, color = , label =, own = bool }, ... },
-- sector_flags = function() returning { [sector] = true } or nil (drawn yellow).
function TrackMap.build(props)
    local size = props.size or 230
    return ui.dynamic {
        width = size, height = size,
        key = function() return sector4.track.available and fox.scene.path() or nil end,
        render = function(path)
            if not path then return nil end
            local points, map = outline(size, 16)
            local start_x, start_y = map(sector4.track.point(0))
            local side = sector4.track.right(0)
            local shown_flags = 0
            local function flags_key()
                local flags, key = props.sector_flags and props.sector_flags() or {}, 0
                for sector = 1, k_sectors do key = key * 2 + (flags[sector] and 1 or 0) end
                return key
            end
            return ui.stack {
                ui.canvas { width = size, height = size, redraw = "manual",
                    on_update = function(el)
                        local key = flags_key()
                        if key ~= shown_flags then
                            shown_flags = key
                            el:invalidate()
                        end
                    end,
                    draw = function(c)
                        c:polyline(points, "#000000a0", 8, true)
                        c:polyline(points, "$text", 3.5, true)
                        local flags = props.sector_flags and props.sector_flags() or {}
                        for sector = 1, k_sectors do
                            if flags[sector] then c:polyline(TrackMap.sector_part(points, sector), Theme.colors.yellow, 5) end
                        end
                        c:line(start_x - side.x * 8, start_y + side.z * 8, start_x + side.x * 8, start_y - side.z * 8,
                               Theme.colors.red, 3)
                    end },
                ui.canvas { width = size, height = size, redraw = 30, draw = function(c)
                    local own
                    for _, car in ipairs(props.cars()) do
                        local x, y = map(car.position)
                        if car.own then
                            own = { x, y }
                        else
                            c:circle(x, y, 5.5, "#000000c0")
                            c:circle(x, y, 4, car.color or Theme.colors.white)
                        end
                    end
                    if own then
                        c:circle(own[1], own[2], 9, "#000000d0")
                        c:circle(own[1], own[2], 7, Theme.colors.white)
                        c:circle(own[1], own[2], 4, Theme.colors.red)
                    end
                end },
            }
        end,
    }
end

return TrackMap
