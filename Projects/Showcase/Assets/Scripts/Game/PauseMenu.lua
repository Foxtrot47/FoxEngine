-- The pause menu: resume, the project's levels and the settings pages. Also shows
-- the frame rate, applies the saved settings and names the window after the level.
--
-- The pause action opens it; Escape, gamepad B or Start close it. While it is
-- open fox.time.scale is 0 (the simulation holds, the scene keeps rendering) and
-- the cursor is released.

require("UI.Theme")
local Levels = require("Game.Levels")
local Settings = require("Game.Settings")
local SettingsPages = require("UI.SettingsPages")

local ui = fox.ui
local values = Settings.values

local PauseMenu = fox.script {}

function PauseMenu:on_start()
    self.paused = self.paused or false
    self.scene_ready = self.scene_ready or false
    Settings.apply_display()
end

function PauseMenu:on_scene_loaded(scene)
    self.scene_ready = true
    self.page = nil
    self.paused = false -- without set_paused: the new scene chose its own action set
    fox.time.scale = 1
    Settings.apply_graphics()
    fox.window.set_title(fox.app.project_name() .. " - " .. scene.name)
end

function PauseMenu:on_disable()
    if self.paused then self:set_paused(false) end -- never leave the game frozen
end

function PauseMenu:set_paused(paused)
    -- Game actions stay quiet behind the menu; the previous set returns with the game.
    if paused and not self.paused then
        self.game_actions = fox.input.action_set()
        fox.input.set_action_set("menu")
    elseif self.paused and not paused then
        fox.input.set_action_set(self.game_actions)
    end
    self.paused = paused
    fox.time.scale = paused and 0 or 1
    if paused then fox.input.capture_cursor(false) end
end

function PauseMenu:on_update()
    if not self.scene_ready then return end
    if not self.paused then
        if not ui.wants_keyboard() and fox.input.action_pressed("pause") then self:set_paused(true) end
    elseif fox.input.action_pressed("pause") and not fox.input.key_pressed("Escape") then -- which on_cancel gets
        self:set_paused(false)
    end
end

-- The open page, or nil while only the entries show.
function PauseMenu:current_page()
    for _, page in ipairs(SettingsPages.PAGES) do
        if page.id == self.page then return page end
    end
    return nil
end

local function entries(self)
    local function entry(id, text, on_click, props)
        props = props or {}
        props.id, props.class, props.on_click, props[1] = id, "entry", on_click, ui.text { text }
        return ui.row(props)
    end
    local function heading(text)
        return ui.text { text, class = "section", margin = { 24, 24, 6, 24 }, color = "$text_dim" }
    end
    local list = { class = "page", width = 340, padding = { 40, 0, 24, 0 },
        ui.text { class = "title", padding = { 0, 24 }, margin = { 0, 0, 22, 0 }, ellipsis = true,
            text = function() return Levels.get(fox.scene.path()).title end },
        entry("resume", "Resume", function() self:set_paused(false) end),
        heading("Levels"),
    }
    for _, level in ipairs(Levels.list(fox.scene.list())) do
        list[#list + 1] = entry("level_" .. level.id, level.title, function()
            Levels.requested = level.path
            fox.scene.load(level.path)
        end, { checked = function() return fox.scene.path() == level.path end })
    end
    list[#list + 1] = heading("Settings")
    for _, page in ipairs(SettingsPages.PAGES) do
        list[#list + 1] = entry("page_" .. page.id, page.title,
            function() self.page = self.page ~= page.id and page.id or nil end,
            { checked = function() return self.page == page.id end })
    end
    list[#list + 1] = ui.spacer()
    list[#list + 1] = entry("quit", fox.app.is_editor() and "Stop playing" or "Quit", fox.app.quit)
    return ui.col(list)
end

function PauseMenu:on_ui()
    local menu = ui.screen { modal = true, layer = 100, background = "$backdrop",
        visible = function() return self.paused and self.scene_ready end,
        on_cancel = function() self:set_paused(false) end,
        ui.row { height = "100%", align = "stretch", gap = 1, anchor = "top_left",
            entries(self),
            ui.dynamic { class = "page", width = 760, visible = function() return self.page ~= nil end,
                key = function() return self.page end,
                render = function(key)
                    if not key then return nil end
                    local page = self:current_page()
                    return ui.col { height = "100%", padding = { 40, 16, 24, 16 },
                        ui.text { page.title, class = "title", padding = { 0, 14 }, margin = { 0, 0, 18, 0 } },
                        ui.scroll { padding = { 0, 12, 0, 0 }, page.build() },
                    }
                end },
        },
    }
    local fps = ui.row { layer = 200, anchor = "top", y = 2, update_rate = 4, during_loading = true,
        visible = function() return values.show_fps end,
        ui.text { class = "note", font_size = 14, tabular = true, text = function()
            return string.format("%.0f fps  %.1f ms", fox.time.fps, fox.time.unscaled_dt * 1000)
        end } }
    return { menu, fps }
end

return PauseMenu
