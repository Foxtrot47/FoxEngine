-- The Debug section of the pause menu: race control and the AI drivers. Entries of
-- PAGES are { id, title, build = function(state, close) -> element, available };
-- state is the menu's table for values that are not saved, close hides the menu.

require("UI.Theme")
local Format = require("UI.Format")
local RaceScreens = require("UI.RaceScreens")
local Session = require("Game.Session")
local Settings = require("Game.Settings")
local Theme = require("UI.Theme")

local ui = fox.ui
local values = Settings.values

local DebugPages = {}

local function section(text) return ui.text { text, class = "section" } end

local function percent(value) return string.format("%.0f%%", value * 100) end

ui.styles { flag_button = { checked = { border = { 2, "$text" }, background = "$control_hover" } } }

-- Race control ---------------------------------------------------------------------

local STATUS = { grid = "Grid", running = "Running", finished = "Finished", out = "Out" }

local function car_row(race, row)
    local entrant = row.item
    return ui.row { class = "table_row", height = 36,
        ui.text { class = "table_cell", width = 26, text_align = "right", text = function() return entrant.position end },
        ui.box { width = 4, height = 18, background = function() return Theme.maker_color(entrant.name) end },
        ui.text { class = "table_cell", width = 36, color = "$text_dim", text = function() return entrant.number or "" end },
        ui.text { class = "table_cell", grow = 1, ellipsis = true, text = function() return entrant.name end },
        ui.text { class = "table_cell", width = 72, font_size = 16, color = "$text_dim",
            text = function() return STATUS[entrant.status] end },
        ui.button { class = "small", text = "View", disabled = function() return entrant.actor == nil end,
            on_click = function() Session.view(entrant.actor) end },
        ui.button { class = "small danger", text = "Retire", disabled = function() return entrant.status ~= "running" end,
            on_click = function() race:retire(entrant) end },
    }
end

local function race_control(_, close)
    local race = Session.race()
    local function racing() return race.phase == "racing" end
    local function flag_button(props, label, color)
        props.grow, props.class, props.disabled = 1, "flag_button", function() return not racing() end
        props[1], props[2] = ui.box { width = 22, height = 14, background = color }, ui.text { label }
        return ui.button(props)
    end
    local function control_button(flag, label, color)
        return flag_button({ checked = function() return racing() and race.director.control == flag end,
                             on_click = function() race:set_flag(flag) end }, label, color)
    end
    local sectors = { gap = 6, padding = { 0, 14 } }
    for sector = 1, 3 do
        local function yellow() return race.director ~= nil and race.director.sector_flags[sector] == true end
        sectors[sector] = flag_button({ id = "sector_" .. sector, checked = yellow,
            on_click = function() race.director:set_sector_flag(sector, not yellow()) end },
            "Sector " .. sector, Theme.colors.yellow)
    end
    return ui.col {
        ui.row { padding = { 0, 14 }, margin = { 0, 0, 12, 0 }, justify = "between",
            ui.text { class = "heading", text = function()
                local director = race.director
                if race.phase == "practice" then return "Practice" end
                if not director then return "No race" end
                if race.phase == "results" then return "Race finished" end
                if race.phase ~= "racing" then return "Grid" end
                return director.laps > 0 and string.format("Lap %d of %d", director:lap(), director.laps)
                    or "Lap " .. director:lap()
            end },
            ui.text { class = "heading", tabular = true,
                text = function() return race.director and Format.duration(race.director.elapsed) or "" end },
        },
        ui.row { gap = 6, padding = { 0, 14 },
            ui.button { grow = 1, text = "Start race", visible = function() return race.director == nil end,
                on_click = function() race:begin_race() close() end },
            ui.button { grow = 1, text = "Finish on this lap",
                disabled = function() return not racing() or race.director.ending or race.director.winner ~= nil end,
                on_click = function() race.director:finish_now() end },
            ui.button { grow = 1, class = "danger", text = "Stop the race",
                disabled = function() return race.director == nil end,
                on_click = function() race:start_practice() close() end },
        },
        section("Flags"),
        ui.row { gap = 6, padding = { 0, 14 },
            control_button("green", "Green", Theme.colors.green),
            control_button("yellow", "Full course yellow", Theme.colors.yellow),
            control_button("red", "Red", Theme.colors.red),
        },
        section("Sector yellows"),
        ui.row(sectors),
        ui.col { visible = function() return race.director ~= nil end,
            section("Cars"),
            ui.each { gap = 1, padding = { 0, 14 }, items = function() return race.director and race.director.order or {} end,
                key = function(entrant) return entrant end, render = function(row) return car_row(race, row) end },
            section("Messages"),
            ui.each { padding = { 0, 14 },
                items = function() return race.director and race.director.messages or {} end,
                key = function(message) return message end,
                render = function(row)
                    return ui.row { gap = 14, height = 26,
                        ui.text { class = "table_cell", font_size = 16, width = 48, color = "$text_dim", text = Format.duration(row.item.time) },
                        ui.text { font_size = 16, text = row.item.text },
                    }
                end },
        },
        section("Next race"),
        RaceScreens.race_fields(),
        RaceScreens.ai_fields(),
    }
end

-- AI driver -------------------------------------------------------------------------

local RACECRAFT = {
    { "aggression", "Aggression" }, { "defence", "Defence" }, { "adherence", "Rule adherence" },
    { "divebomb", "Divebombs" }, { "late_block", "Late blocks" }, { "squeeze", "Squeezing" },
}

local MISTAKES = {
    { "early_brake", "Early brake" }, { "missed_apex", "Missed apex" }, { "hesitant_exit", "Hesitant exit" },
    { "late_brake", "Late brake" }, { "wide", "Run wide" }, { "over_trail_brake", "Trail brake" },
    { "lift_off", "Lift off" }, { "power_oversteer", "Power exit" }, { "off_line", "Kerb, grass" },
}

local function ai_driver(state)
    local actor = Session.actor()
    state.mistake_severity = state.mistake_severity or 0.5
    local page = {
        ui.toggle { label = "AI drives this car", bind = { actor, "ai_driver" },
            disabled = function() return not sector4.track.available end },
        ui.toggle { label = "Duel readout", bind = { values, "debug_duel" } },
    }
    local racecraft = { visible = function() return actor.ai_driver end }
    for i, setting in ipairs(RACECRAFT) do
        local key = setting[1]
        racecraft[i] = ui.slider { label = setting[2], min = 0, max = 1, step = 0.05, format = percent, bind = { actor, key },
            on_change = function(value)
                local car = Session.car()
                if car and sector4.ai.is_driving(car) then sector4.ai.set_driver(car, { [key] = value }) end
            end }
    end
    page[#page + 1] = ui.col(racecraft)

    local buttons = { wrap = true, gap = 6, padding = { 6, 14 }, align = "start" }
    for i, mistake in ipairs(MISTAKES) do
        buttons[i] = ui.button { class = "small", text = mistake[2], on_click = function()
            for _, spawn in ipairs(Session.cars()) do
                if spawn.car and spawn.car.ready and sector4.ai.is_driving(spawn.car) then
                    sector4.ai.mistake(spawn.car, mistake[1], state.mistake_severity)
                end
            end
        end }
    end
    page[#page + 1] = ui.col {
        visible = function()
            for _, spawn in ipairs(Session.cars()) do if spawn.ai_driver then return true end end
            return false
        end,
        section("Mistake of every AI driver at its next corner"),
        ui.slider { label = "Severity", min = 0.1, max = 1, step = 0.05, format = percent, bind = { state, "mistake_severity" } },
        ui.row(buttons),
    }
    return ui.col(page)
end

DebugPages.PAGES = {
    { id = "race", title = "Race control", build = race_control, available = function() return Session.race() ~= nil end },
    { id = "ai", title = "AI driver", build = ai_driver, available = function() return Session.actor() ~= nil end },
}

return DebugPages
