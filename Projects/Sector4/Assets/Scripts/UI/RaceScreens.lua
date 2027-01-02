-- The menus of a race: its settings and the results.

require("UI.Theme")
local Format = require("UI.Format")
local Session = require("Game.Session")
local Settings = require("Game.Settings")
local Theme = require("UI.Theme")

local ui = fox.ui
local values = Settings.values

local RaceScreens = {}

local function percent(value) return string.format("%.0f%%", value * 100) end

-- The race's settings, shared by the main menu and race control.
function RaceScreens.race_fields()
    return ui.col {
        ui.slider { label = "Laps", bind = { values, "race_laps" }, min = 1, max = 60, step = 1 },
        ui.slider { label = "Opponents", bind = { values, "race_opponents" }, min = 0, max = 29, step = 1 },
        ui.select { label = "Field", bind = { values, "race_field" },
            options = { { value = "class", label = "Own class" }, { value = "same", label = "Same car" } } },
        ui.select { label = "Grid position", bind = { values, "race_start" },
            options = { { value = "pole", label = "First" }, { value = "middle", label = "Middle" },
                        { value = "back", label = "Last" } } },
    }
end

function RaceScreens.ai_fields()
    return ui.col {
        ui.slider { label = "AI strength", bind = { values, "race_level" }, min = 0.7, max = 1, step = 0.01, format = percent },
        ui.slider { label = "AI spread", bind = { values, "race_spread" }, min = 0, max = 0.15, step = 0.01, format = percent },
        ui.slider { label = "AI aggression", bind = { values, "race_aggression" }, min = 0, max = 1, step = 0.05, format = percent },
    }
end

-- Results ---------------------------------------------------------------------

local COLUMNS = {
    { "", 36, "right" }, { "", 44 }, { "Car", 330 }, { "Laps", 56, "right" }, { "Time", 140, "right" },
    { "Best lap", 120, "right" },
}

local function cell(index, text, props)
    props = props or {}
    props.class, props.width, props.ellipsis = "table_cell", COLUMNS[index][2], true
    props.text_align, props.text = COLUMNS[index][3] or "left", text
    return ui.text(props)
end

local function result_row(race, row)
    local entrant = row.item
    local function finished_gap()
        if entrant.status == "out" then return entrant.reason or "Out" end
        if not entrant.finished_at then return "-" end
        if entrant.position == 1 then return Format.lap(entrant.finished_at) end
        return race.director:gap_text(entrant, "gap")
    end
    return ui.row { class = "table_row", padding = { 0, 16 }, gap = 14,
        checked = entrant.player == true,
        cell(1, function() return entrant.position end, { font = "semibold" }),
        cell(2, function() return entrant.number or "" end, { color = "$text_dim" }),
        ui.row { width = COLUMNS[3][2], gap = 10,
            ui.box { width = 4, height = 18, background = Theme.maker_color(entrant.name) },
            ui.text { class = "table_cell", ellipsis = true, grow = 1, text = entrant.name },
        },
        cell(4, function() return entrant.finish_laps or math.max(entrant.timer.laps or 0, 0) end),
        cell(5, finished_gap),
        cell(6, function() return entrant.timer.best and Format.lap(entrant.timer.best) or "-" end, { color = function()
            local fastest = race.director and race.director.fastest
            return fastest and fastest.entrant == entrant and "$best_text" or "$text"
        end }),
    }
end

function RaceScreens.results(race)
    local head = { height = 28, padding = { 0, 16 }, gap = 14 }
    for i, column in ipairs(COLUMNS) do
        head[i] = ui.text { column[1], class = "table_head", width = column[2], text_align = column[3] or "left" }
    end
    local function close() race:close_results() end
    return ui.screen { modal = true, layer = 50, background = "$backdrop", on_cancel = close,
        visible = function() return race.phase == "results" and not race.results_closed end,
        ui.col { class = "page", anchor = "center", width = 866, max_height = "88%", padding = { 26, 22 }, gap = 1,
            ui.row { justify = "between", margin = { 0, 16, 16, 16 },
                ui.text { "Results", class = "title" },
                ui.text { class = "dim", font_size = 18, text = function()
                    local director = race.director
                    if not director then return "" end
                    local laps = director.laps > 0 and ", " .. Format.count(director.laps, "lap") or "" -- 0: no distance
                    return sector4.track.name .. laps
                end },
            },
            ui.row(head),
            ui.scroll { ui.each { gap = 1,
                items = function() return race.director and race.director.order or {} end,
                key = function(entrant) return entrant end,
                render = function(row) return result_row(race, row) end } },
            ui.row { gap = 8, justify = "end", margin = { 18, 0, 0, 0 },
                ui.button { text = "Main menu", on_click = function() Session.open_menu() end },
                ui.button { text = "Keep driving", on_click = close },
                ui.button { class = "primary", text = "Race again", on_click = function() race:begin_race() end },
            },
        },
    }
end

return RaceScreens
