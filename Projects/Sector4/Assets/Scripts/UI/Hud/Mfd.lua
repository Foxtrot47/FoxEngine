-- The multi-function display (bottom left): pages of the car on camera, turned
-- with the mfd_page action. Relative: the cars around it on the road. Electronics:
-- the driver aids, picked with mfd_up/mfd_down and changed with mfd_left/mfd_right.

local Format = require("UI.Format")
local Relative = require("UI.Hud.Relative")
local Session = require("Game.Session")
local Settings = require("Game.Settings")
local Theme = require("UI.Theme")
local TireState = require("UI.TireState")

local ui = fox.ui
local values = Settings.values

local Mfd = {}

local k_width = 400
local k_rows = 7

Mfd.PAGES = {
    { id = "relative", title = "Relative", icon = "list" },
    { id = "timing", title = "Timing", icon = "timer" },
    { id = "tires", title = "Tires", icon = "gauge" },
    { id = "electronics", title = "Electronics", icon = "bolt" },
}

-- What the Electronics page changes. adjust: step is -1 or 1.
Mfd.SETTINGS = {
    { title = "Traction control",
      text = function(car) return Format.aid_level(car.traction_control_level) end,
      adjust = function(car, step)
          car.traction_control_level = math.max(0, math.min(10, car.traction_control_level + step))
      end },
    { title = "ABS",
      text = function(car) return car.abs and "On" or "Off" end,
      adjust = function(car, step) car.abs = step > 0 end },
}

local cursor = 1 -- index into SETTINGS

function Mfd.page()
    for i, page in ipairs(Mfd.PAGES) do
        if page.id == values.hud_mfd_page then return page, i end
    end
    return Mfd.PAGES[1], 1
end

-- The next page; past the last one it is hidden, then starts over.
function Mfd.turn()
    if not values.hud_mfd then
        values.hud_mfd, values.hud_mfd_page = true, Mfd.PAGES[1].id
        return
    end
    local _, index = Mfd.page()
    if index == #Mfd.PAGES then
        values.hud_mfd = false
    else
        values.hud_mfd_page = Mfd.PAGES[index + 1].id
    end
end

-- Whether the Electronics page is up; the other pages have nothing to pick.
local function adjustable()
    return values.hud_mfd and Mfd.page().id == "electronics"
end

-- Moves the cursor, from the last setting on to the first.
function Mfd.move(step)
    if adjustable() then cursor = (cursor - 1 + step) % #Mfd.SETTINGS + 1 end
end

function Mfd.adjust(car, step)
    if adjustable() then Mfd.SETTINGS[cursor].adjust(car, step) end
end

function Mfd.handle_input()
    local pressed = fox.input.action_pressed
    if pressed("mfd_page") then Mfd.turn() end
    if pressed("mfd_up") then Mfd.move(-1) end
    if pressed("mfd_down") then Mfd.move(1) end
    if pressed("mfd_left") then Mfd.adjust(Session.car(), -1) end
    if pressed("mfd_right") then Mfd.adjust(Session.car(), 1) end
end

-- Pages -----------------------------------------------------------------------------

local function relative_rows(hud)
    local cars, own, actor = {}, nil, Session.actor()
    local race = Session.race()
    for _, entrant in ipairs(hud:field()) do
        local car = entrant.actor and entrant.actor.car
        if car and car.ready then
            cars[#cars + 1] = { entrant = entrant, s = sector4.track.project(car.position).s, speed = math.abs(car.speed),
                                progress = race and race.director and entrant.timer:progress() or nil }
            if entrant.actor == actor then own = #cars end
        end
    end
    if not own then return {} end
    local rows = {}
    for i, row in ipairs(Relative.around(cars, own, sector4.track.length, k_rows)) do rows[i] = row or { slot = i } end
    return rows
end

local pages = {}

function pages.relative(hud)
    return ui.each { gap = 1, items = function() return sector4.track.available and relative_rows(hud) or {} end,
        key = function(row) return row.car and row.car.entrant or row.slot end,
        render = function(row)
            if not row.item.car then return ui.box { class = "hud_row" } end
            local entrant = row.item.car.entrant
            local function color()
                local laps = row.item.laps or 0
                return laps > 0 and "$loss_text" or laps < 0 and "$blue_text" or "$text"
            end
            return ui.row { class = "hud_row", checked = function() return row.item.own end,
                ui.text { class = "number", width = 24, text_align = "right", text = function() return entrant.position end },
                ui.box { width = 4, height = 18, background = Theme.maker_color(entrant.name) },
                ui.text { class = "number", font = "default", width = 34, color = "$text_dim",
                    text = function() return entrant.number or "" end },
                ui.text { class = "label", grow = 1, ellipsis = true, color = color, text = function() return entrant.name end },
                ui.text { class = "number", font = "default", color = color, text = function()
                    if row.item.own then return "" end
                    return string.format("%+.1f", row.item.gap or 0)
                end },
            }
        end }
end

function pages.timing(hud)
    local function cell(text, width) return ui.text { class = "number", font = "default", width = width, text_align = "right", text = text } end
    local function row(label, last, best, current)
        return ui.row { class = "hud_row", ui.text { label, class = "label", grow = 1 },
            cell(current, 92), cell(last, 92), cell(best, 92) }
    end
    local function from(read)
        return function()
            local timer = hud:lap_timer()
            return timer and read(timer) or "-"
        end
    end
    local function lap(time) return time and Format.lap(time) or "-" end
    local function split(time) return time and Format.sector(time) or "-" end
    local list = { gap = 1,
        ui.row { class = "hud_row", color = "$text_dim", ui.text { "", grow = 1 }, cell("Current", 92), cell("Last", 92), cell("Best", 92) } }
    for index = 1, 3 do
        list[#list + 1] = row("Sector " .. index,
            from(function(timer) return split(timer.last_sectors[index]) end),
            from(function(timer) return split(timer.best_sectors[index]) end),
            from(function(timer) return split(timer.sectors[index]) end))
    end
    list[#list + 1] = row("Lap", from(function(timer) return lap(timer.last) end), from(function(timer) return lap(timer.best) end),
        from(function(timer) return lap(timer:current()) end))
    list[#list + 1] = row("Sum of best sectors", "", from(function(timer)
        local b = timer.best_sectors
        return b[1] and b[2] and b[3] and Format.lap(b[1] + b[2] + b[3]) or "-"
    end), "")
    return ui.col(list)
end

function pages.tires(hud)
    local names = { "Front left", "Front right", "Rear left", "Rear right" }
    local list = { gap = 1, ui.row { class = "hud_row", color = "$text_dim",
        ui.text { "", grow = 1 }, ui.text { "Load", class = "label", width = 80, text_align = "right" },
        ui.text { "Grip", class = "label", width = 64, text_align = "right" }, ui.text { "Slip", class = "label", width = 64, text_align = "right" } } }
    for i, name in ipairs(names) do
        local function wheel() return hud.telemetry.wheels and hud.telemetry.wheels[i] end
        local function cell(width, read)
            return ui.text { class = "number", font = "default", width = width, text_align = "right",
                text = function() return wheel() and read(wheel()) or "" end }
        end
        list[#list + 1] = ui.row { class = "hud_row",
            ui.box { width = 4, height = 18, background = function() return wheel() and TireState.color(wheel()) or "$control" end },
            ui.text { name, class = "label", grow = 1 },
            cell(80, function(w) return string.format("%.1f kN", w.load / 1000) end),
            cell(64, function(w) return string.format("%.0f%%", math.min(TireState.usage(w), 1.5) * 100) end),
            cell(64, function(w) return string.format("%.0f%%", math.abs(math.max(-1, math.min(9.99, w.slip_ratio)) * 100)) end),
        }
    end
    return ui.col(list)
end

function pages.electronics()
    local list = { gap = 1 }
    for i, setting in ipairs(Mfd.SETTINGS) do
        local function picked() return cursor == i end
        list[i] = ui.row { class = "hud_row hud_setting", checked = picked,
            ui.text { setting.title, class = "label", grow = 1 },
            ui.icon { "unfold_more", font_size = 18, visible = picked },
            ui.text { class = "number", width = 90, text_align = "right",
                text = function() return Session.car() and setting.text(Session.car()) or "-" end },
            ui.row { visible = picked,
                ui.icon { "arrow_left", font_size = 20 }, ui.icon { "arrow_right", font_size = 20 } },
        }
    end
    return ui.col(list)
end

function Mfd.build(hud)
    local icons = { gap = 12 }
    for i, page in ipairs(Mfd.PAGES) do
        icons[i] = ui.icon { page.icon, font_size = 20,
            color = function() return Mfd.page() == page and "$text" or "#ffffff50" end }
    end
    return ui.col { anchor = "bottom_left", x = 20, y = -20, width = k_width, gap = 1, update_rate = 10,
        visible = function() return values.hud_mfd and Session.car() ~= nil end,
        ui.row { class = "widget", height = 36, padding = { 0, 12 }, justify = "between",
            ui.text { class = "widget_title", text = function() return Mfd.page().title end }, ui.row(icons) },
        ui.dynamic { key = function() return Mfd.page().id .. tostring(Session.actor()) end,
            render = function() return pages[Mfd.page().id](hud) end },
    }
end

return Mfd
