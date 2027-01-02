-- The main menu, shown by the menu scene. The session page previews the track and
-- the car side by side over the session's details; clicking a preview picks another.
-- Start loads everything in one go (Session.start, Game/LoadingScreen.lua).
--
-- The car stands in the scene behind the menu: Actors/Showroom.lua frames it in the
-- element MainMenu.CAR_VIEWS names, which stays see-through.

require("UI.Theme")
local Cars = require("Game.Cars")
local Levels = require("Game.Levels")
local RaceScreens = require("UI.RaceScreens")
local Session = require("Game.Session")
local Settings = require("Game.Settings")
local SolarPosition = require("Game.SolarPosition")
local SettingsPages = require("UI.SettingsPages")
local Theme = require("UI.Theme")

local ui = fox.ui
local values = Settings.values

local MainMenu = fox.script {}

-- Ids of the elements the car shows through; one is visible at a time.
MainMenu.CAR_VIEWS = { "car_preview", "car_stage" }

local SHOWROOM = "Assets/Scripts/Actors/Showroom.lua"

local TABS = { { id = "session", label = "Session" }, { id = "settings", label = "Settings" } }

function MainMenu:on_start()
    self.tab = self.tab or "session"
    self.settings_page = self.settings_page or "hud"
    self.circuits = Levels.list(fox.scene.list(), "circuit")
    self.cars = Cars.list()
end

function MainMenu:track() return Levels.find(self.circuits, values.session_track) end
function MainMenu:car() return Cars.chosen() end

-- "race" only where the level has a grid.
function MainMenu:kind()
    local track = self:track()
    return track and track.race and values.session_kind or "practice"
end

-- Picks the neighbour of the chosen track or car.
local function step(list, chosen, key, direction)
    for i, item in ipairs(list) do
        if item == chosen then
            values[key] = list[(i - 1 + direction) % #list + 1].path
            return
        end
    end
end

function MainMenu:start()
    local track, car = self:track(), self:car()
    if track and car then
        Session.start { path = track.path, kind = self:kind(), vehicle = car.path,
                        hour = values.session_hour }
    end
end

-- Previews ------------------------------------------------------------------------

local function heading(text)
    return ui.text { text, class = "widget_title", height = 46, padding = { 12, 20, 0, 20 } }
end

local function track_length(track)
    return track.length and string.format("%.2f km", track.length / 1000) or ""
end

-- The bar under a preview: name, facts and the arrows to its neighbours.
local function caption(name, facts, on_step)
    local function arrow(icon, direction)
        return ui.button { width = 44, padding = 0, on_click = function() on_step(direction) end, ui.icon { icon } }
    end
    return ui.row { class = "menu_page", height = 84, padding = { 0, 24 }, gap = 1,
        ui.col { grow = 1, shrink = 1,
            ui.text { class = "title", ellipsis = true, text = name },
            ui.text { class = "dim", text = facts } },
        arrow("chevron_left", -1), arrow("chevron_right", 1) }
end

local function track_preview(self)
    local function track() return self:track() end
    return ui.col { width = "50%", height = "100%",
        ui.stack { id = "track_preview", class = "preview", width = "100%", grow = 1, shrink = 1, min_height = 0,
            on_click = function() self.picking = "track" end,
            ui.box { width = "100%", height = "100%", image_fit = "cover", background = "#16181c",
                image = function() return track() and track().picture end },
        },
        caption(function() return track() and track().title or "" end, function()
            if not track() then return "" end
            local length = track_length(track())
            return track().place .. (length ~= "" and ", " .. length or "")
        end, function(direction) step(self.circuits, track(), "session_track", direction) end),
    }
end

local function car_facts(car)
    return car and string.format("%s, %.0f kW, %.0f kg", car.class.label, car.power / 1000, car.mass) or ""
end

-- "Loading" or "Not available" until the car stands in the showroom.
local function showroom_status()
    local room = fox.world.actors(SHOWROOM)[1]
    if room and room.failed then return "Not available" end
    return room and room.car and room.car.ready and "" or "Loading"
end

local function car_window(props)
    props.width, props.grow, props.shrink, props.min_height = "100%", 1, 1, 0
    props[1] = ui.text { anchor = "center", class = "dim", text_shadow = "#000000a0", text = showroom_status }
    return ui.stack(props)
end

local function car_caption(self)
    return caption(function() return self:car() and self:car().name or "" end,
        function() return car_facts(self:car()) end,
        function(direction) step(self.cars, self:car(), "session_vehicle", direction) end)
end

local function car_preview(self)
    return ui.col { width = "50%", height = "100%",
        car_window { id = "car_preview", class = "preview", on_click = function() self.picking = "car" end },
        car_caption(self),
    }
end

-- Session details ------------------------------------------------------------------

local function start_button(self)
    return ui.button { id = "start", class = "primary", text = "Start", width = "100%", height = 56, font_size = 22,
        disabled = function() return showroom_status() == "Not available" end,
        on_click = function() self:start() end }
end

local function load_error()
    return ui.text { text_wrap = true, color = "$loss_text", font_size = 16,
        visible = function() return fox.scene.load_error() ~= nil end,
        text = function() return fox.scene.load_error() or "" end }
end

local function details(self)
    local function kind_button(id, label)
        return ui.row { id = "kind_" .. id, class = "tab", grow = 1, justify = "center",
            checked = function() return self:kind() == id end,
            disabled = id == "race" and function() return not (self:track() and self:track().race) end or false,
            on_click = function() values.session_kind = id end, ui.text { label } }
    end
    local function racing() return self:kind() == "race" end
    return ui.row { class = "menu_page", height = 222, padding = { 20, 10 }, gap = 14, align = "start",
        ui.col { grow = 1, width = 0,
            ui.row { class = "tabs", height = 42, margin = { 0, 14 }, kind_button("practice", "Practice"), kind_button("race", "Race") },
            ui.slider { id = "time_of_day", label = "Time of day", bind = { values, "session_hour" }, min = 0, max = 23.75,
                step = 0.25, format = SolarPosition.format_clock } },
        ui.col { grow = 1, width = 0, ui.box { visible = racing, direction = "column", RaceScreens.race_fields() } },
        ui.col { grow = 1, width = 0, ui.box { visible = racing, direction = "column", RaceScreens.ai_fields() } },
        ui.col { width = 260, height = "100%", padding = { 0, 14, 0, 0 }, gap = 8,
            load_error(), ui.spacer(), start_button(self) },
    }
end

-- Pickers --------------------------------------------------------------------------

local function level_card(level, id, checked, on_click)
    return ui.col { id = id, class = "card", width = 560, checked = checked, on_click = on_click,
        ui.box { width = "100%", height = 315, image_fit = "cover", background = "#16181c", image = level.picture },
        ui.row { height = 56, padding = { 0, 16 }, justify = "between",
            ui.text { level.title, font = "semibold", font_size = 20 },
            ui.text { track_length(level), class = "dim" } } }
end

local function card_grid(levels, card)
    local cards = { wrap = true, gap = 20, padding = 24 }
    for i, level in ipairs(levels) do cards[i] = card(level) end
    return ui.scroll { class = "menu_page", width = "100%", ui.row(cards) }
end

local function track_picker(self)
    return card_grid(self.circuits, function(track)
        return level_card(track, "track_" .. track.id, function() return self:track() == track end, function()
            values.session_track = track.path
            self.picking = nil
        end)
    end)
end

local function car_picker(self)
    local list, class = {}, nil
    for i, car in ipairs(self.cars) do
        if car.class ~= class then
            class = car.class
            list[#list + 1] = heading(class.label)
        end
        list[#list + 1] = ui.row { id = "car_" .. i, class = "entry", height = 38, padding = { 0, 20 }, font_size = 18, gap = 10,
            checked = function() return self:car() == car end,
            on_click = function() values.session_vehicle = car.path end,
            ui.box { width = 4, height = 18, background = Theme.maker_color(car.name) },
            ui.text { car.name, grow = 1, ellipsis = true },
            ui.text { class = "dim", tabular = true, text = car.number or "" },
        }
    end
    return ui.row { width = "100%", height = "100%", align = "stretch",
        ui.col { class = "menu_page", width = 480, ui.scroll { ui.col(list) },
            ui.box { padding = 20, ui.button { id = "car_done", class = "primary", text = "Select", width = "100%", height = 48,
                on_click = function() self.picking = nil end } } },
        ui.col { grow = 1, shrink = 1, car_window { id = "car_stage" }, car_caption(self) },
    }
end

local function session(self)
    local function page(picking, ...)
        return ui.col { width = "100%", height = "100%", visible = function() return self.picking == picking end, ... }
    end
    return ui.stack { width = "100%", height = "100%",
        page(nil, ui.row { grow = 1, shrink = 1, min_height = 0, width = "100%", align = "stretch",
                 track_preview(self), car_preview(self) }, details(self)),
        page("track", track_picker(self)),
        page("car", car_picker(self)),
    }
end

-- Settings page --------------------------------------------------------------------

local function settings(self)
    local pages, list = {}, { class = "menu_page", width = 380, heading("Settings") }
    for _, page in ipairs(SettingsPages.PAGES) do
        if not page.available then
            pages[page.id] = page
            list[#list + 1] = ui.row { class = "entry", padding = { 0, 20 },
                checked = function() return self.settings_page == page.id end,
                on_click = function() self.settings_page = page.id end, ui.text { page.title } }
        end
    end
    return ui.row { class = "menu_page", width = "100%", height = "100%", align = "stretch", ui.col(list),
        ui.dynamic { width = 760, key = function() return self.settings_page end,
            render = function(id) return ui.scroll { padding = 16, height = "100%", pages[id].build() } end } }
end

function MainMenu:on_ui()
    local tabs = { class = "tabs", gap = 0 }
    for i, tab in ipairs(TABS) do
        tabs[i] = ui.row { id = "tab_" .. tab.id, class = "tab", height = 60, padding = { 0, 26 }, font_size = 20,
            checked = function() return self.tab == tab.id end,
            on_click = function() self.tab, self.picking = tab.id, nil end,
            ui.text { tab.label } }
    end
    local function page(id, content)
        return ui.box { width = "100%", height = "100%", visible = function() return self.tab == id end, content }
    end
    return ui.screen { modal = true, layer = 10, on_cancel = function() self.picking = nil end,
        visible = function() return Session.in_menu() end,
        ui.col { width = "100%", height = "100%",
            ui.row { class = "menu_page", height = 60, justify = "between", ui.row(tabs),
                ui.row { class = "tab", height = 60, padding = { 0, 26 }, font_size = 20, on_click = fox.app.quit,
                    ui.text { fox.app.is_editor() and "Stop playing" or "Quit" } } },
            ui.stack { grow = 1, shrink = 1, min_height = 0, width = "100%",
                page("session", session(self)), page("settings", settings(self)) },
        },
    }
end

return MainMenu
