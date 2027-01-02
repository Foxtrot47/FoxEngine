-- Race control: runs the races of a level with an AI track.
--
-- Place it on pole position (its position and yaw are grid slot 0). It runs the
-- session chosen in the menu (Session.launch; laps, field and level of the AI
-- drivers are the race_* settings), or practice in a level opened without one.
-- A race forms the grid with the
-- level's own CarSpawns (the player's car) and AI cars, holds every car on the
-- brakes until all have loaded and planned their racing lines, starts on the
-- lights, and hands every car's position to Game/RaceDirector.lua, which keeps
-- the order, gaps, flags and the classification.
--
-- Game/CarHud.lua shows the race while driving, Game/LoadingScreen.lua covers the
-- grid forming, UI/RaceScreens.lua has the results and UI/DebugPages.lua the race
-- control page of the pause menu.
--
-- Phases: "track" (level loading), "practice", "loading" (grid forming), "lights",
-- "racing", "results".
--
-- Extending: subclass it (fox.actor { base = RaceControl, ... }) and override
-- entries() for the field, driver_profile() for personalities, grid_slot() for
-- another grid layout, or on_race_start() to react to the green light.

local Cars = require("Game.Cars")
local Format = require("UI.Format")
local RaceDirector = require("Game.RaceDirector")
local RaceScreens = require("UI.RaceScreens")
local Session = require("Game.Session")
local Settings = require("Game.Settings")

local k_lights = 5
local k_loadTimeout = 240    -- s: start anyway when a car never gets ready
local k_stuckPeriod = 0.5    -- s between asking an AI driver whether it gave up
local k_recoverDelay = 8     -- s a retired car stays on the track
local k_cautionPace = 0.7    -- grip share of the AI drivers under caution

local RaceControl = fox.actor {
    components = {
        { name = "marker", type = "box", size = vec3(0.9, 0.05, 0.9), visible = false,
          collision = false, cast_shadows = false },
    },
    properties = {
        { name = "auto_start", type = "boolean", default = false,
          tooltip = "Start a race when the level was not opened from the menu (default: practice)." },
        { name = "laps", type = "integer", default = 0, min = 0, max = 200,
          tooltip = "Race distance (0 = the player's setting)." },
        { name = "vehicles", type = "string", default = "",
          tooltip = "Comma-separated vehicle.json paths of the AI field in grid order; empty = the cars of the player's class, repeated to fill the field." },
        { name = "max_cars", type = "integer", default = 0, min = 0, max = 40,
          tooltip = "AI cars (0 = the player's setting)." },
        { name = "slot_spacing", type = "number", default = 8, min = 5, max = 20,
          tooltip = "Metres along the track from one grid slot to the next." },
        { name = "column_gap", type = "number", default = 3.5, min = 2.5, max = 6,
          tooltip = "Metres between the two grid columns (the second column goes to the side with more room)." },
        { name = "start_delay", type = "number", default = 4, min = 0, max = 10,
          tooltip = "Seconds the five start lights take once every car is ready (0 = start at once)." },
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

-- Grid slot of the player's car for a race_start setting among `count` cars.
function RaceControl.start_slot(start, count)
    if start == "middle" then return count // 2 end
    if start == "back" then return math.max(count - 1, 0) end
    return 0
end

-- Overridable hooks ---------------------------------------------------------

-- The AI field in grid order: { vehicle = path, name = string }.
function RaceControl:entries()
    local paths = RaceControl.parse_list(self.vehicles)
    if #paths == 0 then
        local player = self:player_car() or Cars.chosen()
        local path = player and (player.vehicle or player.path)
        paths = Settings.values.race_field == "same" and { path } or Cars.rivals(path)
    end
    local count = self.max_cars > 0 and self.max_cars or Settings.values.race_opponents
    local list = {}
    for index = 1, #paths > 0 and count or 0 do
        local path = paths[(index - 1) % #paths + 1]
        list[index] = { vehicle = path, name = Format.vehicle_folder(path) }
    end
    return list
end

-- sector4.AIDriverOptions of the index-th AI car (1-based), merged over CarSpawn's
-- racecraft properties.
function RaceControl:driver_profile(index, _entry)
    local function r(channel) return RaceControl.random(self.seed, index, channel) end
    local level, spread = Settings.values.race_level, Settings.values.race_spread
    local aggression = Settings.values.race_aggression
    return {
        grip = math.max(0.5, level - spread * r(1)),
        braking = math.max(0.5, level - spread * 1.25 * r(2)),
        smoothness = 0.3 + 0.45 * r(3),
        consistency = 0.85 + 0.15 * r(4),
        aggression = math.min(1, aggression * (0.75 + 0.5 * r(5))),
        defence = 0.35 + 0.4 * r(6),
        seed = 1 + math.floor(r(7) * 1000000),
    }
end

-- World ground position and yaw (degrees) of a grid slot (0 = pole).
function RaceControl:grid_slot(slot)
    local back, offset = RaceControl.grid_offset(slot, self.slot_spacing, self.column_gap, self.grid_side)
    local length = sector4.track.length
    local s = (self.pole_s - back) % length
    local lateral = self.pole_lateral + offset
    local point = sector4.track.point(s, lateral)
    -- On a restart the cars of the last race still stand there.
    local hit = fox.physics.raycast(point + vec3(0, 3, 0), vec3(0, -1, 0), 8, true)
    return hit and hit.position or point, RaceControl.yaw_of(sector4.track.direction(s))
end

function RaceControl:spawn_entry(index, entry, slot)
    local position, yaw = self:grid_slot(slot)
    return fox.world.spawn(Session.CAR_SPAWN, {
        position = position,
        rotation = vec3(0, yaw, 0),
        name = string.format("AI %d %s", index, entry.name),
        properties = { vehicle = entry.vehicle, ai_driver = true, own_camera = false, line_assist = false },
    })
end

function RaceControl:on_race_start() end

-- Lifecycle -----------------------------------------------------------------

function RaceControl:on_start()
    self.phase = "track"
    self.timer = 0
    self.field = {}        -- the AI CarSpawns by entry (actor.race_entry); holes where one retired
    self.samples = {}      -- entrant -> sample for the director
    self.director = nil
end

function RaceControl:on_ui()
    return RaceScreens.results(self)
end

function RaceControl:on_destroy()
    self.director = nil
end

-- The level's own cars: every CarSpawn that is not part of the AI field.
function RaceControl:placed_cars()
    local list = {}
    for _, actor in ipairs(fox.world.actors(Session.CAR_SPAWN)) do
        if not actor.race_entry then list[#list + 1] = actor end
    end
    return list
end

-- The player's car: the placed one that had the camera when the level started. Asked
-- once, as Session.view moves the camera to other cars later.
function RaceControl:player_car()
    if not self.player then
        local placed = self:placed_cars()
        self.player = placed[1]
        for _, actor in ipairs(placed) do
            if actor.own_camera then self.player = actor end
        end
    end
    return self.player
end

local function view_player(self)
    local player = self:player_car()
    if player then Session.view(player) end
end

-- Sessions ------------------------------------------------------------------

function RaceControl:find_pole()
    local projected = sector4.track.project(self.transform.world_position)
    self.pole_s, self.pole_lateral = projected.s, projected.lateral
    local edges = sector4.track.edges(projected.s)
    self.grid_side = edges.legal_right - projected.lateral >= edges.legal_left + projected.lateral and 1 or -1
end

-- Removes the AI cars from entry `first` on.
local function drop_field(self, first)
    for index, actor in pairs(self.field) do
        if index >= first then
            actor:destroy()
            self.field[index] = nil
        end
    end
end

function RaceControl:start_practice()
    view_player(self)
    drop_field(self, 1)
    self.director, self.samples = nil, {}
    self.phase = "practice"
    for _, actor in ipairs(self:placed_cars()) do actor.held = false end
end

-- Forms the grid of a new race from the current settings. Cars that are already
-- there are put back on the grid, so a restart loads nothing. The camera returns to
-- the player's car.
function RaceControl:begin_race()
    view_player(self)
    self.restarts = (self.restarts or -1) + 1
    local placed, entries = self:placed_cars(), self:entries()
    drop_field(self, #entries + 1)

    local count = #placed + #entries
    local first = math.min(RaceControl.start_slot(Settings.values.race_start, count), #entries)
    local grid = {}
    for i, actor in ipairs(placed) do grid[first + i] = { actor = actor, player = actor == self:player_car() } end
    local slot = 1
    for index, entry in ipairs(entries) do
        while grid[slot] do slot = slot + 1 end
        local actor = self.field[index]
        if actor and actor.vehicle ~= entry.vehicle then
            actor:destroy()
            actor = nil
        end
        if actor then
            actor:place(self:grid_slot(slot - 1))
        else
            actor = self:spawn_entry(index, entry, slot - 1)
            actor.race_entry = index
            self.field[index] = actor
        end
        actor.ai_profile = self:driver_profile(index, entry)
        grid[slot] = { actor = actor, name = entry.name }
    end

    local values = Settings.values
    self.director = RaceDirector.new {
        length = sector4.track.length,
        laps = self.laps > 0 and self.laps or values.race_laps,
    }
    self.samples = {}
    for position, car in ipairs(grid) do
        local actor = car.actor
        actor.held = true
        if not car.name then actor:place(self:grid_slot(position - 1)) end
        local entrant = self.director:add {
            actor = actor, player = car.player, name = car.name or Format.vehicle_folder(actor.vehicle),
        }
        entrant.resets = actor.resets
        entrant.stuck_at = k_stuckPeriod * position / #grid -- spread the checks over the frames
        self.samples[entrant] = {}
    end
    self.phase, self.timer, self.results_closed = "loading", 0, false
    fox.log.info(string.format("Race control: %d cars, %d laps", #grid, self.director.laps))
end

-- Cars there is nothing left to wait for: loaded, the AI ones with their lines planned,
-- or failed.
function RaceControl:ready_count()
    local ready = 0
    for _, entrant in ipairs(self.director and self.director.entrants or {}) do
        local actor = entrant.actor
        local car = actor.car
        if actor:load_error() or car and car.ready and not actor.placement_due and
            (not actor.ai_driver or sector4.track.racing_lines(actor.vehicle) ~= "computing") then
            ready = ready + 1
        end
    end
    return ready
end

-- Takes AI cars that can never race off the grid: one whose files do not load, or one
-- without a racing line, which would stand on its brakes in everybody's way.
local function withdraw_failed(self)
    local entrants = self.director.entrants
    for i = #entrants, 1, -1 do
        local entrant = entrants[i]
        local actor = entrant.actor
        if actor.race_entry then
            local reason = actor:load_error()
            if not reason and sector4.track.racing_lines(actor.vehicle) == "failed" then reason = "no racing line" end
            if reason then
                fox.log.warn(string.format("Race control: %s does not start: %s", entrant.name, reason))
                self.director:remove(entrant)
                self.samples[entrant] = nil
                self.field[actor.race_entry] = nil
                actor:destroy()
            end
        end
    end
end

-- Model names and start numbers from the loaded cars. Repeated cars get free numbers.
function RaceControl:name_entrants()
    local taken, spare = {}, 2
    for _, entrant in ipairs(self.director.entrants) do
        local car = entrant.actor.car
        if car and car.ready then entrant.name, entrant.number = Format.car(car.name) end
        if not entrant.number or taken[entrant.number] then
            while taken[tostring(spare)] do spare = spare + 1 end
            entrant.number = tostring(spare)
        end
        taken[entrant.number] = true
    end
end

-- Start lights burning, 0..5.
function RaceControl:lights_on()
    if self.phase ~= "lights" then return 0 end
    return math.min(k_lights, math.floor(self.timer / math.max(self.start_delay, 1e-3) * k_lights) + 1)
end

function RaceControl:release()
    for _, entrant in ipairs(self.director.entrants) do
        entrant.actor.held = false
        if entrant.actor:load_error() then self.director:retire(entrant, "did not start") end
    end
    self.phase, self.timer = "racing", 0
    self.director:start(fox.time.time)
    self:on_race_start()
end

-- Race control actions (Game/PauseMenu.lua, UI/DebugPages.lua) -------------------

-- "green", "yellow" (full course: the AI drivers slow down and stop racing)
-- or "red" (every car stops).
function RaceControl:set_flag(flag)
    if self.phase ~= "racing" then return end
    self.director:set_control(flag)
    for _, entrant in ipairs(self.director.entrants) do
        if entrant.actor then entrant.actor.held = flag == "red" end
    end
end

-- The player's entry, or nil outside a race.
function RaceControl:player_entrant()
    for _, entrant in ipairs(self.director and self.director.entrants or {}) do
        if entrant.player then return entrant end
    end
    return nil
end

function RaceControl:retire(entrant)
    self.director:retire(entrant, "withdrawn")
end

-- Closes the results and gives the player the car back, also after retiring.
function RaceControl:close_results()
    self.results_closed = true
    local player = self:player_car()
    if player then player.held = false end
end

-- Frame -----------------------------------------------------------------------

local function sample_car(self, entrant, now)
    local sample = self.samples[entrant]
    local actor = entrant.actor
    local car = actor and actor.car
    if not car or not car.ready then return nil end
    if entrant.resets ~= actor.resets then
        -- Its new position is there from the next frame on.
        entrant.resets = actor.resets
        entrant.timer:teleport()
        return nil
    end
    local place = sector4.track.project(car.position)
    sample.s, sample.speed = place.s, car.speed
    if sector4.ai.is_driving(car) and now >= entrant.stuck_at then
        entrant.stuck_at = now + k_stuckPeriod
        sample.stuck = sector4.ai.state(car).status == "stuck"
    end
    return sample
end

-- Slows the AI drivers and stops them racing while race control has the field under
-- caution, and after they have finished. Sector flags only show on the HUD.
function RaceControl:apply_caution()
    local director = self.director
    for _, entrant in ipairs(director.entrants) do
        local slow = director.control ~= "green" or entrant.status == "finished"
        local actor = entrant.actor
        local car = actor and actor.car
        if car and car.ready and sector4.ai.is_driving(car) and (entrant.slowed or false) ~= slow then
            entrant.slowed = slow
            local options = actor:ai_options()
            if slow then
                options.aggression, options.defence = 0, 0
                options.grip = math.max(0.5, options.grip * k_cautionPace)
                options.braking = math.max(0.5, options.braking * k_cautionPace)
            end
            sector4.ai.set_driver(car, options)
        end
    end
end

-- Takes retired AI cars off the track once they have stood for a while.
local function recover_retired(self, now)
    for _, entrant in ipairs(self.director.entrants) do
        if entrant.status == "out" and entrant.actor then
            entrant.out_at = entrant.out_at or now
            entrant.actor.held = true
            if not entrant.player and not entrant.actor.own_camera and now - entrant.out_at > k_recoverDelay then
                if entrant.actor.race_entry then self.field[entrant.actor.race_entry] = nil end
                entrant.actor:destroy()
                entrant.actor = nil
            end
        end
    end
end

function RaceControl:on_update(dt)
    if self.phase == "track" then
        if sector4.track.available then
            self:find_pole()
            local launch = Session.launch
            if launch and launch.kind == "race" or not launch and self.auto_start then
                self:begin_race()
            else
                self:start_practice()
            end
        end
        return
    end
    if dt <= 0 or not self.director then return end
    self.timer = self.timer + dt
    -- Before the start: it times the first lap from where the cars stand.
    local now, current = fox.time.time, {}
    for _, entrant in ipairs(self.director.entrants) do current[entrant] = sample_car(self, entrant, now) end
    self.director:update(now, current)
    if self.phase == "loading" then
        withdraw_failed(self)
        if self:ready_count() == #self.director.entrants or self.timer > k_loadTimeout then
            self:name_entrants()
            self.phase, self.timer = "lights", 0
            -- The lights go out after a hold nobody can anticipate.
            self.lights_hold = self.start_delay > 0
                and 0.4 + 1.6 * RaceControl.random(self.seed + self.restarts, 1, 11) or 0
        end
    elseif self.phase == "lights" and self.timer >= self.start_delay + self.lights_hold then
        self:release()
    elseif self.phase == "racing" then
        self:apply_caution()
        recover_retired(self, now)
        if self.director.phase == "finished" then self.phase = "results" end
    end
end

-- The director's entry of a CarSpawn, or nil outside a race.
function RaceControl:entrant_of(actor)
    for _, entrant in ipairs(self.director and self.director.entrants or {}) do
        if entrant.actor == actor then return entrant end
    end
    return nil
end

return RaceControl
