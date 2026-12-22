-- Race control: forms a starting grid of AI cars behind its placement, holds
-- every car on the brakes until the field has loaded and planned its racing
-- lines, starts the race on the lights and keeps the running order.
--
-- Place it on pole position (its position and yaw are grid slot 0) on a level
-- with an AI track. CarSpawns placed in the level (the player's car) are held
-- and started with the field; the AI cars are CarSpawns spawned behind it,
-- staggered two-wide, so Tab, the HUD and the pause menu work on them too.
--
-- Extending: subclass it (fox.actor { base = RaceControl, ... }) and override
-- entries() for the field, driver_profile() for personalities, grid_slot() for
-- another grid layout, or on_race_start() to react to the green light.

local k_carSpawn = "Assets/Scripts/Actors/CarSpawn.lua"
local k_lights = 5
local k_loadTimeout = 240   -- s: start anyway when a car never gets ready
local k_goShown = 2         -- s the "GO" banner stays up

local RaceControl = fox.actor {
    components = {
        { name = "marker", type = "box", size = vec3(0.9, 0.05, 0.9), visible = false,
          collision = false, cast_shadows = false },
    },
    properties = {
        { name = "vehicles", type = "string", default = "",
          tooltip = "Comma-separated vehicle.json paths of the AI field in grid order; empty = every definition in Assets/Vehicles." },
        { name = "max_cars", type = "integer", default = 0, min = 0, max = 40,
          tooltip = "AI cars at most (0 = every entry)." },
        { name = "first_slot", type = "integer", default = 1, min = 0, max = 40,
          tooltip = "Grid slot of the first AI car (slot 0 is this placement: pole, usually the player's CarSpawn)." },
        { name = "slot_spacing", type = "number", default = 8, min = 5, max = 20,
          tooltip = "Metres along the track from one grid slot to the next." },
        { name = "column_gap", type = "number", default = 3.5, min = 2.5, max = 6,
          tooltip = "Metres between the two grid columns (the second column goes to the side with more room)." },
        { name = "start_delay", type = "number", default = 3, min = 0, max = 10,
          tooltip = "Seconds the start lights take once every car is ready (0 = start at once)." },
        { name = "pace_spread", type = "number", default = 0.04, min = 0, max = 0.2,
          tooltip = "AI grip and braking shares fall between 1 - spread and 1." },
        { name = "seed", type = "integer", default = 1,
          tooltip = "Seed of the AI personalities (same field every run for a given seed)." },
    },
}

-- Pure helpers (covered by RaceControl_test.lua) ----------------------------

-- "a.json, b.json" -> { "a.json", "b.json" }
function RaceControl.parse_list(text)
    local list = {}
    for item in string.gmatch(text or "", "[^,]+") do
        item = item:match("^%s*(.-)%s*$")
        if item ~= "" then list[#list + 1] = item end
    end
    return list
end

-- "Assets/Vehicles/BMWM4GT3/vehicle.json" -> "BMWM4GT3"
function RaceControl.vehicle_name(path)
    return path:match("([^/\\]+)[/\\][^/\\]*$") or path
end

-- Grid slot -> metres behind pole and lateral offset from pole's column.
-- side is +1 when the second column is to the right of pole, -1 left.
function RaceControl.grid_offset(slot, spacing, gap, side)
    return slot * spacing, (slot % 2) * side * gap
end

-- Heading in degrees of a direction (yaw turns +Z toward +X).
function RaceControl.yaw_of(direction)
    return math.deg(math.atan(direction.x, direction.z))
end

-- Deterministic 0..1 values for slot index and seed.
function RaceControl.random(seed, index, channel)
    local h = (seed * 73856093 ~ index * 19349663 ~ channel * 83492791) & 0x7fffffff
    for _ = 1, 3 do
        h = (h * 1103515245 + 12345) & 0x7fffffff
    end
    return h / 0x7fffffff
end

-- Race progress in metres: completed laps plus s, so the leader is the largest.
-- laps is -1 until a car has crossed the line for the first time from the grid.
function RaceControl.progress(laps, s, length)
    return laps * length + s
end

-- New lap count when s moved from previous_s to s (crossing the line either way).
function RaceControl.count_laps(laps, previous_s, s, length)
    if previous_s > 0.75 * length and s < 0.25 * length then
        return laps + 1
    elseif previous_s < 0.25 * length and s > 0.75 * length then
        return laps - 1
    end
    return laps
end

-- Overridable hooks ---------------------------------------------------------

-- The AI field in grid order: { vehicle = path, name = string }.
function RaceControl:entries()
    local paths = RaceControl.parse_list(self.vehicles)
    if #paths == 0 then
        paths = fox.vehicle.definitions()
    end
    local list = {}
    for _, path in ipairs(paths) do
        if self.max_cars > 0 and #list >= self.max_cars then break end
        list[#list + 1] = { vehicle = path, name = RaceControl.vehicle_name(path) }
    end
    return list
end

-- fox.AIDriverOptions of the index-th AI car (1-based), merged over CarSpawn's
-- racecraft properties.
function RaceControl:driver_profile(index, _entry)
    local function r(channel) return RaceControl.random(self.seed, index, channel) end
    return {
        grip = 1 - self.pace_spread * r(1),
        braking = math.max(0.5, 1 - self.pace_spread * 1.25 * r(2)),
        smoothness = 0.3 + 0.45 * r(3),
        consistency = 0.85 + 0.15 * r(4),
        aggression = 0.4 + 0.35 * r(5),
        defence = 0.35 + 0.4 * r(6),
        seed = 1 + math.floor(r(7) * 1000000),
    }
end

-- World ground position and yaw (degrees) of a grid slot (0 = pole).
function RaceControl:grid_slot(slot)
    local back, offset = RaceControl.grid_offset(slot, self.slot_spacing, self.column_gap, self.grid_side)
    local length = fox.track.length
    local s = (self.pole_s - back) % length
    local lateral = self.pole_lateral + offset
    local point = fox.track.point(s, lateral)
    local hit = fox.physics.raycast(point + vec3(0, 3, 0), vec3(0, -1, 0), 8)
    return hit and hit.position or point, RaceControl.yaw_of(fox.track.direction(s))
end

function RaceControl:spawn_entry(index, entry, slot)
    local position, yaw = self:grid_slot(slot)
    local actor = fox.world.spawn(k_carSpawn, {
        position = position,
        rotation = vec3(0, yaw, 0),
        name = string.format("P%d %s", slot + 1, entry.name),
        properties = { vehicle = entry.vehicle, ai_driver = true, own_camera = false, line_assist = false },
    })
    actor.ai_profile = self:driver_profile(index, entry)
    return actor
end

function RaceControl:on_race_start() end

-- Lifecycle -----------------------------------------------------------------

function RaceControl:on_start()
    self.phase = "track"
    self.timer = 0
    self.entrants = {}
end

-- Every CarSpawn in the scene (placed and spawned) takes part.
function RaceControl:form_grid()
    local pole = self.transform.world_position
    local projected = fox.track.project(pole)
    self.pole_s = projected.s
    self.pole_lateral = projected.lateral
    local edges = fox.track.edges(projected.s)
    local room_right = edges.legal_right - projected.lateral
    local room_left = edges.legal_left + projected.lateral
    self.grid_side = room_right >= room_left and 1 or -1

    for _, actor in ipairs(fox.world.actors(k_carSpawn)) do
        actor.held = true
        self.entrants[#self.entrants + 1] = { actor = actor }
    end
    for index, entry in ipairs(self:entries()) do
        local actor = self:spawn_entry(index, entry, self.first_slot + index - 1)
        actor.held = true
        self.entrants[#self.entrants + 1] = { actor = actor }
    end
    fox.log.info(string.format("Race control: %d cars on the grid", #self.entrants))
end

-- Cars ready, and the AI ones with their lines planned (or failed).
function RaceControl:ready_count()
    local ready = 0
    for _, entrant in ipairs(self.entrants) do
        local actor = entrant.actor
        local car = actor.car
        if car and car.ready and (not actor.ai_driver or fox.track.racing_lines(actor.vehicle) ~= "computing") then
            ready = ready + 1
        end
    end
    return ready
end

function RaceControl:release()
    for _, entrant in ipairs(self.entrants) do
        entrant.actor.held = false
    end
    self.phase = "racing"
    self.timer = 0
    self:on_race_start()
end

function RaceControl:on_update(dt)
    if self.phase == "track" then
        if fox.track.available then
            self:form_grid()
            self.phase = "loading"
        end
        return
    end
    if dt <= 0 then return end
    self.timer = self.timer + dt
    if self.phase == "loading" then
        if self:ready_count() == #self.entrants or self.timer > k_loadTimeout then
            self.phase = "lights"
            self.timer = 0
        end
    elseif self.phase == "lights" then
        if self.timer >= self.start_delay then
            self:release()
        end
    end
    self:update_order()
end

-- Running order -------------------------------------------------------------

function RaceControl:update_order()
    local length = fox.track.length
    for _, entrant in ipairs(self.entrants) do
        local car = entrant.actor.car
        if car and car.ready then
            local s = fox.track.project(car.position).s
            if entrant.s == nil then
                entrant.laps = s > 0.5 * length and -1 or 0
            else
                entrant.laps = RaceControl.count_laps(entrant.laps, entrant.s, s, length)
            end
            entrant.s = s
        end
    end
end

-- Entrants leader first: { name, laps (completed), progress, actor }.
function RaceControl:standings()
    local length = fox.track.available and fox.track.length or 1
    local order = {}
    for _, entrant in ipairs(self.entrants or {}) do
        if entrant.s then
            order[#order + 1] = {
                name = entrant.actor.entity and entrant.actor.entity.name or "?",
                laps = math.max(entrant.laps, 0),
                progress = RaceControl.progress(entrant.laps, entrant.s, length),
                actor = entrant.actor,
            }
        end
    end
    table.sort(order, function(a, b) return a.progress > b.progress end)
    return order
end

-- HUD -----------------------------------------------------------------------

function RaceControl:draw_lights(width)
    local lit = math.min(k_lights, math.floor(self.timer / math.max(self.start_delay, 1e-3) * k_lights) + 1)
    local spacing = 44
    local x0 = width * 0.5 - (k_lights - 1) * spacing * 0.5
    for i = 1, k_lights do
        local on = i <= lit
        fox.ui.draw_circle(x0 + (i - 1) * spacing, 70, 16,
                           on and fox.ui.rgba(1, 0.08, 0.05, 1) or fox.ui.rgba(0.15, 0.15, 0.15, 0.85), true)
    end
end

function RaceControl:on_gui()
    if not self.entrants or #self.entrants == 0 then return end
    local width = fox.ui.screen_size()
    if self.phase == "loading" then
        fox.ui.draw_text(width * 0.5 - 140, 60,
                         string.format("Forming grid: %d / %d cars ready", self:ready_count(), #self.entrants),
                         fox.ui.rgba(1, 1, 1, 0.9))
    elseif self.phase == "lights" then
        self:draw_lights(width)
    elseif self.phase == "racing" and self.timer < k_goShown then
        fox.ui.draw_text(width * 0.5 - 14, 60, "GO", fox.ui.rgba(0.3, 1, 0.3, 1))
    end

    local order = self:standings()
    if #order == 0 then return end
    local x = width - 260
    local lap = order[1].laps + 1
    fox.ui.draw_rect(x - 10, 14, 250, 32 + 20 * #order, fox.ui.rgba(0, 0, 0, 0.45), true, 4)
    fox.ui.draw_text(x, 20, self.phase == "racing" and string.format("Lap %d", lap) or "Grid",
                     fox.ui.rgba(1, 1, 1, 0.95))
    for i, row in ipairs(order) do
        local own = row.actor.own_camera
        fox.ui.draw_text(x, 22 + 20 * i, string.format("%2d  %s", i, row.name),
                         own and fox.ui.rgba(1, 0.85, 0.3, 1) or fox.ui.rgba(1, 1, 1, 0.85))
    end
end

return RaceControl
