-- What race control shows the driver (top centre): a marshal
-- light panel for the start lights and the flags, and the latest messages.

local Session = require("Game.Session")
local Settings = require("Game.Settings")
local Theme = require("UI.Theme")

local ui = fox.ui
local values = Settings.values

local Flags = {}

local k_columns, k_lines, k_dot = 16, 9, 7

local MESSAGE_COLORS = { yellow = Theme.colors.yellow, red = Theme.colors.red, green = Theme.colors.green,
                         warning = Theme.colors.yellow, best = Theme.colors.best, checkered = Theme.colors.white,
                         info = Theme.colors.white }

-- Letters of the light panel, one string per line.
local LETTERS = {
    F = { "###", "#..", "##.", "#..", "#.." }, C = { "###", "#..", "#..", "#..", "###" },
    Y = { "#.#", "#.#", ".#.", ".#.", ".#." },
}

-- Whether dot (column, line), 0-based, of the panel burns for a flag. state: the
-- half (0 or 1) of a waved yellow, or how many of the five start lights are on.
function Flags.lit(flag, column, line, state)
    if flag == "lights" then
        local light, x = (column - 1) // 3, (column - 1) % 3
        return x < 2 and light >= 0 and light < state and line > 0 and line < k_lines - 1
    end
    if flag == "checkered" then return (column // 2 + line // 2) % 2 == 0 end
    if flag == "yellow" then return (column < k_columns // 2) == (state == 0) end
    if flag == "full_yellow" then
        if column == 0 or column == k_columns - 1 or line == 0 or line == k_lines - 1 then return true end
        local letter = LETTERS[("FCY"):sub((column - 2) // 4 + 1, (column - 2) // 4 + 1)]
        local x, y = (column - 2) % 4 + 1, line - 1
        return letter ~= nil and x <= 3 and y >= 1 and y <= 5 and letter[y]:sub(x, x) == "#"
    end
    return true
end

local COLORS = { lights = Theme.colors.red, yellow = Theme.colors.yellow, full_yellow = Theme.colors.yellow, red = Theme.colors.red,
                 blue = Theme.colors.blue, green = Theme.colors.green, checkered = "#ffffff" }

-- The flag for the driver on camera and what it means, or nil.
local function shown()
    local race = Session.race()
    local director = race and race.director
    if not director then return nil end
    if race.phase == "lights" then return "lights", "Get ready" end
    if race.phase ~= "racing" then return nil end
    local flag = director:flag()
    if flag == "red" then return "red", "Red flag. Stop." end
    if director.control == "yellow" then return "full_yellow", "Full course yellow. No overtaking." end
    if flag == "yellow" then
        local sectors = {}
        for sector in pairs(director.sector_flags) do sectors[#sectors + 1] = sector end
        table.sort(sectors)
        return "yellow", "Yellow flag, sector " .. table.concat(sectors, " and ")
    end
    if flag == "checkered" then return "checkered", "Chequered flag" end
    local entrant = race:entrant_of(Session.actor())
    if entrant and entrant.blue then return "blue", "Blue flag" end
    if race.timer < 3 then return "green", "Green flag" end
    return nil
end

local function panel()
    return ui.row { class = "widget", padding = 0, gap = 0, visible = function() return shown() ~= nil end,
        ui.canvas { width = k_columns * k_dot + 8, height = k_lines * k_dot + 8, redraw = 30, draw = function(c, w, h)
            local flag = shown()
            if not flag then return end
            local state = flag == "lights" and Session.race():lights_on() or math.floor(fox.time.real_time * 3) % 2
            c:rect(0, 0, w, h, "#060708")
            for line = 0, k_lines - 1 do
                for column = 0, k_columns - 1 do
                    c:circle(4 + (column + 0.5) * k_dot, 4 + (line + 0.5) * k_dot, 2.7,
                             Flags.lit(flag, column, line, state) and COLORS[flag] or "#24262b")
                end
            end
        end },
        ui.text { class = "label", font_size = 19, padding = { 0, 18 }, text = function()
            local _, text = shown()
            return text or ""
        end },
    }
end

local function messages()
    local function recent()
        local race = Session.race()
        local list, director = {}, race and race.director
        if not director or race.phase ~= "racing" then return list end
        for _, message in ipairs(director.messages) do
            if #list >= 3 or (director.elapsed or 0) - message.time > 6 then break end
            -- The light panel already says so.
            if not COLORS[message.kind] then list[#list + 1] = message end
        end
        return list
    end
    return ui.each { gap = 1, align = "center", items = recent, key = function(message) return message end,
        render = function(row)
            return ui.row { class = "widget", height = 30, padding = { 0, 12, 0, 0 }, gap = 10,
                ui.box { width = 4, height = 30, background = MESSAGE_COLORS[row.item.kind] or MESSAGE_COLORS.info },
                ui.text { row.item.text, class = "label" } }
        end }
end

function Flags.build()
    return ui.col { anchor = "top", y = 20, gap = 6, align = "center", visible = function() return values.hud_flags end,
        panel(), messages() }
end

return Flags
