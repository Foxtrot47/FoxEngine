local RaceDirector = require("Game.RaceDirector")
local test = fox.test

local LENGTH = 1000

-- A race between cars at constant speeds, started from a grid behind the line.
local function race(speeds, options)
    options = options or {}
    options.length = LENGTH
    local director = RaceDirector.new(options)
    local cars, samples = {}, {}
    for i, speed in ipairs(speeds) do
        local entrant = director:add { name = "Car " .. i, number = i, player = i == 1 }
        cars[i] = { entrant = entrant, s = LENGTH - 10 * i, speed = speed }
        samples[entrant] = { s = cars[i].s, speed = 0 }
    end
    director:update(0, samples)
    director:start(0)
    local clock = 0
    local function run(seconds)
        for _ = 1, math.floor(seconds / 0.05 + 0.5) do
            clock = clock + 0.05
            for _, car in ipairs(cars) do
                car.s = (car.s + car.speed * 0.05) % LENGTH
                local sample = samples[car.entrant]
                sample.s, sample.speed, sample.stuck = car.s, car.speed, car.stuck
            end
            director:update(clock, samples)
        end
    end
    return director, cars, run
end

local function names(director)
    local list = {}
    for i, entrant in ipairs(director.order) do list[i] = entrant.name end
    return list
end

test.case("the order follows overtakes and gaps are times", function()
    local director, cars, run = race({ 40, 50 })
    test.expect_eq(names(director), { "Car 1", "Car 2" })
    run(10)
    test.expect_eq(names(director), { "Car 2", "Car 1" })
    test.expect(cars[2].entrant.moved > 0)
    -- Car 1 passed its last mark this much later than car 2: 390 m at 40 against 400 at 50.
    test.expect_near(cars[1].entrant.gap, 390 / 40 - 400 / 50, 0.15)
    test.expect_eq(director:gap_text(cars[2].entrant, "gap"), "Leader")
end)

test.case("the race ends at the distance and lapped cars finish on their lap", function()
    local director, cars, run = race({ 50, 20 }, { laps = 3 })
    run(59)
    test.expect_eq(director:flag(), "green")
    run(3)
    test.expect_eq(director.winner, cars[1].entrant)
    test.expect_eq(director:flag(), "checkered")
    test.expect_eq(director.phase, "racing")
    run(50)
    test.expect_eq(director.phase, "finished")
    test.expect_eq(cars[2].entrant.status, "finished")
    test.expect_eq(cars[2].entrant.laps_down, 1)
    test.expect_near(cars[1].entrant.finished_at, 3010 / 50, 1e-6)
end)

test.case("a grid beyond the line races whole laps and lap 1 is no best lap", function()
    local director = RaceDirector.new { length = LENGTH, laps = 2 }
    local entrant = director:add { name = "Car", number = 1 }
    local sample = { s = 400, speed = 0 }
    director:update(0, { [entrant] = sample })
    director:start(0)
    local clock = 0
    while director.phase == "racing" and clock < 100 do
        clock = clock + 0.05
        sample.s, sample.speed = (sample.s + 2.5) % LENGTH, 50
        director:update(clock, { [entrant] = sample })
    end
    test.expect_near(entrant.finished_at, 1600 / 50, 0.06)
    test.expect_near(entrant.timer.best, 20, 1e-6)
    test.expect_eq(entrant.timer.laps, 2)
end)

test.case("ending the race waits for the leader, not a lapped car", function()
    local director, cars, run = race({ 50, 20 })
    run(95) -- the leader is on lap 5, the other about to end its second
    test.expect(cars[2].entrant.timer.laps < cars[1].entrant.timer.laps)
    director:finish_now()
    local laps = cars[2].entrant.timer.laps
    run(6)
    test.expect_eq(cars[2].entrant.timer.laps, laps + 1)
    test.expect_eq(cars[1].entrant.timer.laps, 5)
    test.expect_eq(director.winner, cars[1].entrant)
end)

test.case("cars crossing in one frame finish in the order they reached the line", function()
    local director = RaceDirector.new { length = LENGTH, laps = 1 }
    local behind, ahead = director:add { name = "A", number = 1 }, director:add { name = "B", number = 2 }
    local function at(time, a, b)
        director:update(time, { [behind] = { s = a, speed = 50 }, [ahead] = { s = b, speed = 50 } })
    end
    at(0, 980, 990)
    director:start(0)
    at(1, 10, 20)
    at(10, 500, 510)
    at(19, 990, 995)
    at(20, 30, 35)
    test.expect_eq(director.winner, ahead)
    test.expect_eq(names(director), { "B", "A" })
end)

test.case("a lapped car crossing just before the winner has another lap to go", function()
    local director = RaceDirector.new { length = LENGTH, laps = 2 }
    local leader, lapped = director:add { name = "A", number = 1 }, director:add { name = "B", number = 2 }
    local function at(time, a, b)
        director:update(time, { [leader] = { s = a, speed = 50 }, [lapped] = { s = b, speed = 25 } })
    end
    at(0, 990, 980)
    director:start(0)
    at(1, 20, 5)
    for quarter = 1, 3 do at(1 + 5 * quarter, 250 * quarter, 125 * quarter) end
    at(20, 980, 480)
    at(21, 30, 505)
    for quarter = 1, 3 do at(21 + 5 * quarter, 250 * quarter, 505 + 120 * quarter) end
    at(40, 960, 995)
    at(41, 10, 30) -- the lapped car reached the line first
    test.expect_eq(director.winner, leader)
    test.expect_eq(lapped.timer.laps, 1)
    test.expect_eq(lapped.status, "running")
end)

test.case("a car taken off the grid leaves the order", function()
    local director = RaceDirector.new { length = LENGTH, laps = 2 }
    local gone, stays = director:add { name = "A" }, director:add { name = "B" }
    director:remove(gone)
    test.expect_eq(names(director), { "B" })
    test.expect_eq(#director.entrants, 1)
    test.expect_eq(stays.position, 1)
end)

test.case("a race everyone retires from is over", function()
    local director, cars, run = race({ 50, 40 }, { laps = 3 })
    run(5)
    director:retire(cars[1].entrant, "withdrawn")
    run(0.1)
    test.expect_eq(director.phase, "racing")
    director:retire(cars[2].entrant, "withdrawn")
    run(0.1)
    test.expect_eq(director.phase, "finished")
    test.expect_eq(director.winner, nil)
end)

test.case("a car a lap down shows laps, never a negative interval", function()
    -- The lapped car takes the flag before the second car, which is a lap ahead of it.
    local director, cars, run = race({ 50, 45, 32 }, { laps = 3 })
    run(75)
    test.expect_eq(director.phase, "finished")
    test.expect_eq(names(director), { "Car 1", "Car 2", "Car 3" })
    local lapped = cars[3].entrant
    test.expect(lapped.interval < 0)
    test.expect_eq(director:gap_text(lapped, "interval"), "+1 LAP")
end)

test.case("a stopped car brings out a yellow in its sector until it moves", function()
    local director, cars, run = race({ 50, 50 }, { sector_yellows = true })
    run(20)
    cars[2].speed = 0
    run(2)
    test.expect_eq(director:flag(), "yellow")
    local sector = cars[2].s * 3 // LENGTH + 1
    test.expect(director.sector_flags[sector])
    cars[2].speed = 50
    run(4)
    test.expect_eq(director:flag(), "green")
end)

test.case("cars pulling away after a red flag are no hazard", function()
    local director, cars, run = race({ 50, 50 }, { sector_yellows = true })
    run(20)
    director:set_control("red")
    cars[1].speed, cars[2].speed = 0, 0
    run(10)
    director:set_control("green")
    run(5)
    test.expect_eq(director:flag(), "green")
    run(15)
    test.expect_eq(director:flag(), "yellow")
end)

test.case("sectors are flagged by hand only unless sector yellows are on", function()
    local director, cars, run = race({ 50, 50 })
    run(20)
    cars[2].speed = 0
    run(5)
    test.expect_eq(director:flag(), "green")
    director:set_sector_flag(2, true)
    run(5)
    test.expect_eq(director:flag(), "yellow")
    test.expect_eq(director.sector_flags, { [2] = true })
    director:set_sector_flag(2, false)
    test.expect_eq(director:flag(), "green")
end)

test.case("stuck cars retire behind everyone running", function()
    local director, cars, run = race({ 60, 40 }, { laps = 5 })
    run(20)
    cars[1].stuck = true
    run(0.1)
    test.expect_eq(cars[1].entrant.status, "out")
    test.expect_eq(names(director), { "Car 2", "Car 1" })
    test.expect_eq(director:gap_text(cars[1].entrant, "gap"), "OUT")
end)

test.case("a lapped car sees blue flags only while the leader is close behind", function()
    local director, cars, run = race({ 60, 20 })
    run(23)
    local seen = false
    for _ = 1, 60 do
        run(0.05)
        seen = seen or cars[2].entrant.blue
    end
    test.expect(seen, "expected a blue flag as the leader closes in")
    test.expect(not cars[1].entrant.blue)
end)

test.case("race control can stop, resume and end the race", function()
    local director, cars, run = race({ 50 }, { laps = 0 })
    run(5)
    director:set_control("red")
    test.expect_eq(director:flag(), "red")
    director:set_control("green")
    test.expect_eq(director:flag(), "green")
    director:finish_now()
    run(20)
    test.expect_eq(director.winner, cars[1].entrant)
end)
