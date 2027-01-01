-- The rules of a race: running order, gaps, flags and the classification. Knows
-- nothing about actors or the engine; RaceControl feeds it every car's position and
-- reads the result, and RaceDirector_test drives it with made-up cars.
--
-- Phases: "grid" (waiting for the start), "racing", "finished" (every car has
-- taken the flag or is out).

local LapTimer = require("Game.LapTimer")

local RaceDirector = {}
RaceDirector.__index = RaceDirector

local k_mark = 25             -- m between the marks gaps are timed at
local k_slow = 8              -- m/s: slower than this on the track is a hazard
local k_hazard_delay = 1.5    -- s before a slow car brings out the yellow
local k_clear_delay = 3       -- s without a hazard before a sector turns green
local k_start_grace = 15      -- s after a start or a red flag without hazards
local k_blue_gap = 1.2        -- s behind a lapped car
local k_messages = 60

-- options: length (m), laps, sectors, sector_yellows (slow cars bring out a yellow in
-- their sector; off by default, sectors are then flagged with set_sector_flag only).
function RaceDirector.new(options)
    return setmetatable({
        length = options.length,
        laps = options.laps or 0,             -- 0: no distance, the race runs until ended
        sectors = options.sectors or 3,
        sector_yellows = options.sector_yellows or false,
        phase = "grid", time = 0,
        entrants = {}, order = {}, messages = {},
        sector_flags = {},                    -- index -> true while yellow
        grace_until = k_start_grace,          -- self.elapsed from which hazards count
        control = "green",                    -- race control's own flag: green, yellow, red
        fastest = nil,                        -- { time, entrant, lap }
        ending = false,                       -- the next crossing of the line is the finish
    }, RaceDirector)
end

function RaceDirector:message(text, kind)
    table.insert(self.messages, 1, { time = self.elapsed or 0, text = text, kind = kind or "info" })
    self.messages[k_messages + 1] = nil
end

-- info: name, number, player (bool), actor (kept for the caller).
function RaceDirector:add(info)
    local entrant = {
        name = info.name, number = info.number, player = info.player, actor = info.actor,
        timer = LapTimer.new(self.length, self.sectors), status = "grid",
        grid = #self.entrants + 1, position = #self.entrants + 1,
        marks = {}, slow_for = 0,
    }
    self.entrants[#self.entrants + 1] = entrant
    self.order[#self.order + 1] = entrant
    return entrant
end

-- Before the start: a car that will not take part.
function RaceDirector:remove(entrant)
    for _, list in ipairs { self.entrants, self.order } do
        for i = #list, 1, -1 do
            if list[i] == entrant then table.remove(list, i) end
        end
    end
    for i, other in ipairs(self.order) do other.position = i end
end

function RaceDirector:start(time)
    self.phase, self.started, self.time, self.elapsed = "racing", time, time, 0
    for _, entrant in ipairs(self.entrants) do
        if entrant.status == "grid" then entrant.status = "running" end
        entrant.timer:start_from_grid(time)
    end
    self:message("Green flag", "green")
end

-- Lap the leader is on, 1-based and at most the distance.
function RaceDirector:lap()
    local leader = self.order[1]
    local lap = leader and math.max((leader.timer.laps or 0) + 1, 1) or 1
    return self.laps > 0 and math.min(lap, self.laps) or lap
end

local function label(entrant)
    return entrant.number and string.format("#%s %s", entrant.number, entrant.name) or entrant.name
end

function RaceDirector:retire(entrant, reason)
    if entrant.status ~= "running" and entrant.status ~= "grid" then return end
    entrant.status, entrant.reason = "out", reason
    entrant.out_progress = entrant.timer:progress()
    self:message(string.format("%s is out%s", label(entrant), reason and (": " .. reason) or ""), "warning")
end

-- Shows or clears the yellow of a sector (1-based). reason: optional, for the message.
function RaceDirector:set_sector_flag(sector, yellow, reason)
    if yellow == (self.sector_flags[sector] or false) then return end
    self.sector_flags[sector] = yellow or nil
    if yellow then
        self:message(string.format("Yellow flag in sector %d%s", sector, reason and (": " .. reason) or ""), "yellow")
    else
        self:message(string.format("Sector %d clear", sector), "green")
    end
end

-- "green", "yellow" (full course) or "red" (stopped).
function RaceDirector:set_control(flag)
    if flag == self.control or self.phase ~= "racing" then return end
    if self.control == "red" then self.grace_until = self.elapsed + k_start_grace end
    self.control = flag
    local texts = { green = "Track clear, green flag", yellow = "Full course yellow, no overtaking",
                    red = "Red flag, race stopped" }
    self:message(texts[flag], flag)
end

-- The leader's next crossing of the line ends the race.
function RaceDirector:finish_now()
    if self.phase == "racing" and not self.ending then
        self.ending = true
        self:message("Last lap: the race ends at the line", "info")
    end
end

-- What the drivers see: "red", "yellow", "checkered", "green" or "grid".
function RaceDirector:flag()
    if self.phase == "grid" then return "grid" end
    if self.winner then return "checkered" end
    if self.control ~= "green" then return self.control end
    return next(self.sector_flags) and "yellow" or "green"
end

local function hazards(self, dt)
    local slow = {}
    for _, entrant in ipairs(self.entrants) do
        local moving = entrant.status ~= "running" or not entrant.speed or entrant.speed > k_slow
        entrant.slow_for = moving and 0 or entrant.slow_for + dt
        if entrant.slow_for > k_hazard_delay and self.control ~= "red" and self.elapsed > self.grace_until then
            slow[entrant.timer.s * self.sectors // self.length + 1] = entrant
        end
    end
    self.clear_for = self.clear_for or {}
    for sector = 1, self.sectors do
        if slow[sector] then
            self.clear_for[sector] = 0
            self:set_sector_flag(sector, true, label(slow[sector]))
        elseif self.sector_flags[sector] then
            self.clear_for[sector] = self.clear_for[sector] + dt
            if self.clear_for[sector] > k_clear_delay then self:set_sector_flag(sector, false) end
        end
    end
end

-- Whether nobody still racing has completed more laps.
local function leads(self, entrant)
    for _, other in ipairs(self.entrants) do
        if other.status == "running" and (other.timer.laps or 0) > entrant.timer.laps then return false end
    end
    return true
end

-- timed: a lap time was set.
local function crossed_line(self, entrant, timed)
    local timer = entrant.timer
    if timed and timer.last_whole and (not self.fastest or timer.last < self.fastest.time) then
        self.fastest = { time = timer.last, entrant = entrant, lap = timer.laps }
        if timer.laps > 1 then
            self:message(string.format("Fastest lap: %s, %d:%06.3f", label(entrant), timer.last // 60, timer.last % 60),
                         "best")
        end
    end
    local over = self.winner or (self.laps > 0 and timer.laps >= self.laps) or self.ending and leads(self, entrant)
    if not over or entrant.status ~= "running" then return end
    entrant.status, entrant.finished_at, entrant.finish_laps = "finished", timer.crossed - self.started, timer.laps
    if not self.winner then
        self.winner = entrant
        self:message(string.format("Chequered flag: %s wins", label(entrant)), "checkered")
    end
end

-- Seconds between two cars at the same place on the road; nil while unknown.
local function gap_between(ahead, behind)
    local mark = behind.mark
    local passed = mark and ahead.marks[mark]
    return passed and math.max(behind.marks[mark] - passed, 0)
end

local function rank(self)
    local length = self.length
    local function key(entrant)
        if entrant.status == "finished" then
            return 2, entrant.finish_laps, -entrant.finished_at
        elseif entrant.status == "out" then
            return 0, entrant.out_progress, 0
        end
        return 1, entrant.timer:progress(), 0
    end
    table.sort(self.order, function(a, b)
        local a1, a2, a3 = key(a)
        local b1, b2, b3 = key(b)
        if a1 ~= b1 then return a1 > b1 end
        if a2 ~= b2 then return a2 > b2 end
        if a3 ~= b3 then return a3 > b3 end
        return a.grid < b.grid
    end)
    local leader, previous = self.order[1], nil
    for i, entrant in ipairs(self.order) do
        if entrant.position ~= i then
            entrant.moved, entrant.moved_at = entrant.position - i, self.time
            entrant.position = i
        end
        -- interval_laps: laps behind the car ahead at the flag.
        entrant.gap, entrant.interval, entrant.laps_down, entrant.interval_laps = nil, nil, 0, 0
        if entrant.status == "running" and i > 1 then
            entrant.laps_down = math.max(0, (leader.timer:progress() - entrant.timer:progress()) // length)
            entrant.gap = gap_between(leader, entrant)
            entrant.interval = gap_between(previous, entrant)
        elseif entrant.status == "finished" and i > 1 and leader.status == "finished" then
            entrant.laps_down = leader.finish_laps - entrant.finish_laps
            entrant.interval_laps = previous.finish_laps - entrant.finish_laps
            entrant.gap = entrant.finished_at - leader.finished_at
            entrant.interval = entrant.finished_at - previous.finished_at
        end
        previous = entrant
    end
end

local function blue_flags(self)
    for _, entrant in ipairs(self.entrants) do
        entrant.blue = false
        if entrant.status == "running" and entrant.speed then
            for _, other in ipairs(self.entrants) do
                if other ~= entrant and other.status == "running" and (other.speed or 0) > k_slow
                    and other.timer:progress() - entrant.timer:progress() > 0.5 * self.length then
                    local behind = (entrant.timer.s - other.timer.s) % self.length
                    if behind < other.speed * k_blue_gap then entrant.blue = true end
                end
            end
        end
    end
end

-- samples: entrant -> { s, speed, stuck }.
-- Call once per frame with the race clock (fox.time.time).
function RaceDirector:update(time, samples)
    local dt = math.max(time - self.time, 0)
    self.time = time
    if self.phase == "racing" then self.elapsed = time - self.started end
    local crossings = {}
    for _, entrant in ipairs(self.entrants) do
        local sample = samples[entrant]
        if sample then
            local timer = entrant.timer
            local before, laps = timer.s and timer:progress(), timer.laps
            local event = timer:update(sample.s, time, sample.speed)
            entrant.speed = sample.speed
            if self.phase == "racing" and before then
                if timer.laps > laps and timer.laps > 0 then
                    crossings[#crossings + 1] = { entrant = entrant, timed = event == "lap" }
                end
                for mark = before // k_mark + 1, timer:progress() // k_mark do
                    local index = math.tointeger(mark)
                    entrant.marks[index] = time
                    entrant.marks[index - math.tointeger(self.length // k_mark) - 2] = nil
                    entrant.mark = index
                end
                if sample.stuck then self:retire(entrant, "stopped on track") end
            end
        end
    end
    -- Once every car has moved, in the order they reached the line: a lapped car just
    -- ahead of the winner has another lap to go.
    table.sort(crossings, function(a, b)
        local p, q = a.entrant.timer.crossed, b.entrant.timer.crossed
        if p ~= q then return p < q end
        return a.entrant.grid < b.entrant.grid
    end)
    for _, crossing in ipairs(crossings) do crossed_line(self, crossing.entrant, crossing.timed) end
    rank(self)
    if self.phase ~= "racing" then return end
    if self.sector_yellows then hazards(self, dt) end
    blue_flags(self)
    local running = false
    for _, entrant in ipairs(self.entrants) do running = running or entrant.status == "running" end
    -- Cars still out two minutes after the winner are classified where they are.
    if running and self.winner and self.elapsed - self.winner.finished_at > 120 then
        for _, entrant in ipairs(self.entrants) do
            if entrant.status == "running" then self:retire(entrant, "not classified") end
        end
        running = false
    end
    -- Also without a winner, once every car is out.
    if not running then
        rank(self)
        self.phase = "finished"
        self:message("Race complete", "checkered")
    end
end

-- "+1.234", "+1 LAP", "OUT", ... for a timing column ("interval" or "gap").
function RaceDirector:gap_text(entrant, mode)
    if entrant.status == "out" then return "OUT" end
    if entrant.position == 1 then return mode == "interval" and "Interval" or "Leader" end
    local laps = mode == "interval" and entrant.interval_laps or mode ~= "interval" and entrant.laps_down or 0
    if laps >= 1 then return string.format("+%d LAP%s", laps, laps > 1 and "S" or "") end
    local gap = mode == "interval" and entrant.interval or mode ~= "interval" and entrant.gap or nil
    return gap and string.format("+%.3f", gap) or "-"
end

return RaceDirector
