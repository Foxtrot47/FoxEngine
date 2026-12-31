local Layout = require("UI.Hud.Layout")
local TrackMap = require("UI.TrackMap")
local test = fox.test

-- Views in points: 16:9 at interface size 1 and 1.4, 4:3, and a short window.
local VIEWS = { { 1920, 1080 }, { 1371, 771 }, { 1440, 1080 }, { 1280, 720 } }

test.case("the map never meets the rev counter", function()
    for _, view in ipairs(VIEWS) do
        local x, y = Layout.map(view[2])
        local beside = x + Layout.MAP_SIZE <= -20 - 236 + Layout.MAP_SIZE and x < -20
        test.expect(beside or y + Layout.MAP_SIZE <= view[2] - 316, view[1] .. "x" .. view[2])
    end
    test.expect_eq({ Layout.map(1080) }, { -20, 236 })
end)

test.case("telemetry clears the pedals and the duel readout", function()
    for _, view in ipairs(VIEWS) do
        local x, y = Layout.telemetry(view[1], true, true)
        test.expect(x >= 420, "right of the MFD")
        test.expect(x + Layout.TELEMETRY_WIDTH <= (view[1] - Layout.DUEL_WIDTH) / 2 or y <= -244, view[1] .. "x" .. view[2])
    end
    test.expect_eq({ Layout.telemetry(1920, true, true) }, { 428, -20 })
    test.expect_eq({ Layout.telemetry(1371, false, true) }, { 20, -20 })
end)

test.case("the sectors of the map share their ends and close the lap", function()
    local points = {}
    for i = 1, 10 do points[2 * i - 1], points[2 * i] = i, -i end
    local first, last = TrackMap.sector_part(points, 1), TrackMap.sector_part(points, 3)
    test.expect_eq({ first[1], first[2] }, { 1, -1 })
    test.expect_eq({ last[#last - 1], last[#last] }, { 1, -1 })
    local second = TrackMap.sector_part(points, 2)
    test.expect_eq(first[#first], second[2])
    test.expect_eq(second[#second], last[2])
end)
