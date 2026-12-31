-- Where the HUD widgets go that would meet others in a small view: a short or narrow
-- window, or a large interface size. Sizes are points; width and height are the view's.

local Layout = {}

Layout.MAP_SIZE = 240
Layout.TELEMETRY_WIDTH = 320
Layout.DUEL_WIDTH = 416 -- the widest widget of the bottom centre (UI/Hud/Pedals.lua below it)

local k_edge = 20
local k_gap = 8
local k_lapCardBottom = 228 -- UI/Hud/LapCard.lua
local k_lapCardWidth = 236
local k_gaugeHeight = 296   -- UI/Hud/Gauge.lua
local k_mfdWidth = 400      -- UI/Hud/Mfd.lua
local k_centreHeight = 224  -- pedals and the duel readout above them

-- The map fits between the lap card and the rev counter.
local function tall(height)
    return k_lapCardBottom + 2 * k_gap + Layout.MAP_SIZE <= height - k_edge - k_gaugeHeight
end

-- Offset of the track map from the top right corner: below the lap card, or beside it.
function Layout.map(height)
    if tall(height) then return -k_edge, k_lapCardBottom + k_gap end
    return -k_edge - k_lapCardWidth - k_gap, k_edge
end

-- Offset of the clock (Game/DayNightCycle.lua) from the right edge: left of whatever is up there.
function Layout.clock(height)
    return -k_edge - k_lapCardWidth - (tall(height) and 0 or k_gap + Layout.MAP_SIZE) - k_gap
end

-- Offset of the telemetry from the bottom left corner: beside the MFD, raised over the
-- pedals when the view is too narrow for both side by side.
function Layout.telemetry(width, hud, mfd)
    local x = hud and mfd and k_edge + k_mfdWidth + k_gap or k_edge
    local narrow = x + Layout.TELEMETRY_WIDTH + k_gap // 2 > (width - Layout.DUEL_WIDTH) / 2
    return x, -k_edge - (hud and narrow and k_centreHeight or 0)
end

return Layout
