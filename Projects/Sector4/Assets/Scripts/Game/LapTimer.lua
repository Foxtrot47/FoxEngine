-- Lap and sector timing of one car from its distance s along the track.
--
-- Line crossings are interpolated between the two samples around them, so times
-- do not depend on the frame rate. Every k_mark metres the timer notes the
-- elapsed time and speed; the best lap's notes give the live delta and the
-- telemetry comparison.

local LapTimer = {}
LapTimer.__index = LapTimer

local k_mark = 20 -- m between notes
LapTimer.MARK = k_mark

-- length: lap length in m. sectors: count (equal lengths), default 3.
function LapTimer.new(length, sectors)
    return setmetatable({
        length = length,
        sector_count = sectors or 3,
        laps = nil,          -- completed laps; -1 until the line is first crossed from the grid
        lap_start = nil,     -- time the current lap began; nil on an out lap
        last = nil, best = nil,
        sector = 1,
        sector_start = nil,
        sectors = {},        -- times of the lap under way
        last_sectors = {}, best_sectors = {},
        whole = true,        -- false on a lap that began past the line: it sets no best times
        times = {}, speeds = {},
        best_times = nil, best_speeds = nil,
    }, LapTimer)
end

local function interpolate(from_s, to_s, at_s, from_time, to_time)
    local span = to_s - from_s
    return span > 0 and from_time + (to_time - from_time) * (at_s - from_s) / span or to_time
end

function LapTimer:begin_lap(time)
    self.lap_start, self.sector_start = time, time
    self.sector, self.sectors, self.whole = 1, {}, true
    self.times, self.speeds = { [0] = 0 }, {}
end

-- A standing start. From a grid beyond the line this is lap 1, timed from the
-- start but too short to count as a best lap; from a grid before the line lap 1
-- starts at the line.
function LapTimer:start_from_grid(time)
    if self.laps ~= 0 then return end
    self:begin_lap(time)
    self.whole = false
    self.sector = math.tointeger(self.s * self.sector_count // self.length) + 1
end

-- Call when the car was put somewhere else (reset, placed on the grid): the lap
-- under way is no lap, and being further round the track is no progress.
function LapTimer:teleport()
    self.teleported = true
    self.lap_start, self.sector_start = nil, nil
end

function LapTimer:finish_sector(time)
    if not self.sector_start then return end
    local index = self.sector
    local elapsed = time - self.sector_start
    self.sectors[index] = elapsed
    if self.whole and (not self.best_sectors[index] or elapsed < self.best_sectors[index]) then
        self.best_sectors[index] = elapsed
    end
    self.sector_start = time
end

function LapTimer:finish_lap(time)
    local elapsed = time - self.lap_start
    self.last, self.last_sectors, self.last_whole = elapsed, self.sectors, self.whole
    if self.whole and (not self.best or elapsed < self.best) then
        self.best = elapsed
        self.best_times, self.best_speeds = self.times, self.speeds
    end
end

-- Feeds the car's position. Returns "lap" when it completed a timed lap,
-- "start" when it crossed the line to begin its first, "sector" at a sector end.
function LapTimer:update(s, time, speed)
    local previous_s, previous_time = self.s, self.time
    self.s, self.time = s, time
    if not previous_s or self.teleported and self.laps <= 0 then
        -- On the grid, just behind the line, the first crossing starts lap 1.
        self.laps, self.teleported = s > 0.5 * self.length and -1 or 0, false
        return nil
    elseif self.teleported then
        if s > previous_s then self.laps = self.laps - 1 end
        self.teleported = false
        return nil
    end
    local length = self.length
    if previous_s > 0.75 * length and s < 0.25 * length then
        local crossed = interpolate(previous_s, s + length, length, previous_time, time)
        self.laps = self.laps + 1
        local event = "start"
        if self.lap_start and self.sector == self.sector_count then
            self:finish_sector(crossed)
            self:finish_lap(crossed)
            event = "lap"
        end
        self.crossed = crossed
        self:begin_lap(crossed)
        return event
    elseif previous_s < 0.25 * length and s > 0.75 * length then
        self.laps = self.laps - 1 -- backwards over the line
        self.lap_start, self.sector_start = nil, nil
        return nil
    end
    if not self.lap_start or s <= previous_s then return nil end

    for mark = previous_s // k_mark + 1, s // k_mark do
        local index = math.tointeger(mark)
        self.times[index] = interpolate(previous_s, s, mark * k_mark, previous_time, time) - self.lap_start
        self.speeds[index] = speed
    end
    local sector_end = self.sector * length / self.sector_count
    if self.sector < self.sector_count and previous_s < sector_end and s >= sector_end then
        self:finish_sector(interpolate(previous_s, s, sector_end, previous_time, time))
        self.sector = self.sector + 1
        return "sector"
    end
    return nil
end

-- Seconds into the lap under way; nil on an out lap.
function LapTimer:current()
    return self.lap_start and self.time - self.lap_start
end

-- Seconds behind (+) or ahead (-) of the best lap at this point; nil without one.
function LapTimer:delta()
    if not self.lap_start or not self.best_times or not self.s then return nil end
    local index = math.tointeger(self.s // k_mark)
    local from, to = self.best_times[index], self.best_times[index + 1]
    if not from then return nil end
    local reference = to and from + (to - from) * (self.s / k_mark - index) or from
    return self:current() - reference
end

-- Metres since the start of the race distance: completed laps plus s.
function LapTimer:progress()
    return (self.laps or 0) * self.length + (self.s or 0)
end

return LapTimer
