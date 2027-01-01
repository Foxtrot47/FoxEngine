-- Standings (top left): the running order with gaps in a race, the cars on track
-- otherwise. Clicking a row puts that car on camera.

local Format = require("UI.Format")
local Session = require("Game.Session")
local Settings = require("Game.Settings")
local Theme = require("UI.Theme")

local ui = fox.ui
local values = Settings.values

local Standings = {}

local k_leaders = 3 -- rows always shown when the field does not fit

-- The rows to show of an order that is longer than `limit`: the leaders, and
-- the cars around position `own`. Returns indices.
function Standings.window(count, own, limit)
    local list = {}
    if count <= limit then
        for i = 1, count do list[i] = i end
        return list
    end
    local rest = limit - k_leaders
    local first = math.max(k_leaders + 1, math.min(own - rest // 2, count - rest + 1))
    for i = 1, k_leaders do list[i] = i end
    for i = first, first + rest - 1 do list[#list + 1] = i end
    return list
end

local function rows(hud)
    local order = hud:field()
    local own, actor = 1, Session.actor()
    for i, entrant in ipairs(order) do
        if entrant.actor == actor then own = i end
    end
    local _, height = ui.screen_size()
    local list = {}
    for i, index in ipairs(Standings.window(#order, own, math.max(6, (height - 400) // 31))) do list[i] = order[index] end
    return list
end

local function title(hud)
    local race = Session.race()
    local director = race and race.director
    if not director then return "Practice" end
    if race.phase == "results" then return "Results" end
    return director.phase == "grid" and "Grid" or "Race"
end

local function progress(hud)
    local race = Session.race()
    local director = race and race.director
    if not director then return Format.duration(hud.session_time) end
    if director.laps == 0 then return Format.duration(director.elapsed) end
    return string.format("%d/%d", director:lap(), director.laps)
end

local function row(hud, entry)
    local entrant = entry.item
    local function director()
        local race = Session.race()
        return race and race.director
    end
    local function recent()
        local d = director()
        return d and entrant.moved and d.time - entrant.moved_at < 4
    end
    return ui.row { gap = 1,
        ui.row { class = "hud_row", width = 400, focusable = false,
            checked = function() return entrant.actor ~= nil and entrant.actor == Session.actor() end,
            on_click = function() if entrant.actor then Session.view(entrant.actor) end end,
            opacity = function() return entrant.status == "out" and 0.6 or 1 end,
            ui.text { class = "number", width = 24, text_align = "right", text = function() return entrant.position end },
            ui.box { width = 4, height = 18, background = Theme.maker_color(entrant.name) },
            ui.text { class = "number", font = "default", width = 34, color = "$text_dim",
                text = function() return entrant.number or "" end },
            ui.text { class = "label", grow = 1, ellipsis = true, text = function() return entrant.name end },
            ui.text { width = 14, font = "icons", font_size = 20, visible = recent,
                color = function() return entrant.moved and entrant.moved > 0 and "$gain" or "$loss" end,
                text = function()
                    return ui.icons[entrant.moved and entrant.moved > 0 and "arrow_drop_up" or "arrow_drop_down"]
                end },
            ui.text { class = "number", font = "default", text_align = "right", text = function()
                local d = director()
                if d then return d:gap_text(entrant, values.hud_gaps) end
                local timer = entrant.actor == Session.actor() and hud:lap_timer()
                return timer and timer.best and Format.lap(timer.best) or "-"
            end },
        },
        -- Holds the fastest lap of the race.
        ui.row { width = 30, height = 30, justify = "center", background = "$best",
            visible = function()
                local d = director()
                return d ~= nil and d.fastest ~= nil and d.fastest.entrant == entrant
            end,
            ui.icon { "timer", font_size = 22, color = "white" } },
    }
end

function Standings.build(hud)
    return ui.col { anchor = "top_left", x = 20, y = 20, gap = 1, update_rate = 10, align = "start",
        visible = function() return values.hud_standings and #hud:field() > 0 end,
        ui.row { class = "widget", width = 400, height = 44, padding = { 0, 12 }, justify = "between",
            ui.text { class = "widget_title", font_size = 21, text = function() return title(hud) end },
            ui.text { class = "widget_title", font_size = 21, tabular = true, text = function() return progress(hud) end },
        },
        ui.each { gap = 1, items = function() return rows(hud) end,
            key = function(entrant) return entrant end, render = function(entry) return row(hud, entry) end },
    }
end

return Standings
