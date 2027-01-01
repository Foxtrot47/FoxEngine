local LapTimer = require("Game.LapTimer")
local test = fox.test

-- Drives a 1000 m lap at a constant speed from s, one update per dt.
local function drive(timer, state, speed, seconds, dt, events)
    for _ = 1, math.floor(seconds / dt + 0.5) do
        state.time = state.time + dt
        state.s = (state.s + speed * dt) % 1000
        local event = timer:update(state.s, state.time, speed)
        if event and events then events[#events + 1] = event end
    end
end

test.case("times laps and sectors between frames", function()
    local timer, state, events = LapTimer.new(1000, 3), { s = 990, time = 5 }, {}
    timer:update(state.s, state.time, 0)
    test.expect_eq(timer.laps, -1)
    drive(timer, state, 50, 21, 0.07, events)
    test.expect_eq(events, { "start", "sector", "sector", "lap" })
    test.expect_eq(timer.laps, 1)
    test.expect_near(timer.last, 20, 1e-6)
    test.expect_near(timer.last_sectors[1], 20 / 3, 1e-6)
    test.expect_near(timer.best, 20, 1e-6)
end)

test.case("delta compares with the best lap at the same place", function()
    local timer, state = LapTimer.new(1000, 3), { s = 995, time = 0 }
    timer:update(state.s, state.time, 0)
    drive(timer, state, 50, 20.2, 0.05)
    test.expect_eq(timer:delta() ~= nil, true)
    drive(timer, state, 40, 10, 0.05)
    -- 400 m at 40 m/s took 10 s instead of 8.
    test.expect_near(timer:delta(), 2, 0.05)
end)

test.case("reversing over the line undoes the lap", function()
    local timer, state = LapTimer.new(1000, 3), { s = 995, time = 0 }
    timer:update(state.s, state.time, 0)
    drive(timer, state, 50, 20.4, 0.05)
    local laps = timer.laps
    timer:update(990, state.time + 1, 5)
    test.expect_eq(timer.laps, laps - 1)
    test.expect_eq(timer:current(), nil)
end)

test.case("a reset during a lap sets no lap time", function()
    local timer, state = LapTimer.new(1000, 3), { s = 995, time = 0 }
    timer:update(state.s, state.time, 0)
    drive(timer, state, 40, 5, 0.05)
    timer:teleport()
    state.s = 995 -- back on the grid, almost a lap further round
    drive(timer, state, 40, 25, 0.05)
    test.expect_eq(timer.best, nil)
    test.expect_eq(timer.laps, 0)
    drive(timer, state, 40, 1, 0.05)
    test.expect_near(timer.best, 25, 1e-6)
    drive(timer, state, 50, 20, 0.05)
    test.expect_near(timer.best, timer.last, 1e-6)
    test.expect(timer.best < 21, "the faster lap becomes the reference")
end)

test.case("a reset takes back the laps it would gain", function()
    local timer, state = LapTimer.new(1000, 3), { s = 995, time = 0 }
    timer:update(state.s, state.time, 0)
    drive(timer, state, 50, 50, 0.05)
    local laps, progress = timer.laps, timer:progress()
    timer:teleport()
    state.s = 990
    drive(timer, state, 50, 0.05, 0.05)
    test.expect_eq(timer.laps, laps - 1)
    test.expect(timer:progress() <= progress)
end)

test.case("progress ranks a car on the next lap ahead", function()
    local a, b = LapTimer.new(4000), LapTimer.new(4000)
    a:update(3990, 0, 0)
    a:update(10, 1, 0)
    b:update(3990, 0, 0)
    test.expect(a:progress() > b:progress())
end)
