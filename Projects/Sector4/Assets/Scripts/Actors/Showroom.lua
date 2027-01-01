-- The room behind the main menu: shows the car chosen there under light strips, seen
-- by a slowly circling camera that frames it in the menu's window (Game/MainMenu.lua).

local Cars = require("Game.Cars")
local MainMenu = require("Game.MainMenu")

local k_seconds = 90      -- of one turn around the car
local k_width = 6.2       -- m across the window: a car turned side on, with some air
local k_tall = 2.6        -- m the window shows at least from top to bottom
local k_pitch = 8         -- degrees the camera looks down
local k_fov = 26
local k_exposure = 0.35

local ui = fox.ui

local Showroom = fox.actor {
    components = {
        { name = "floor", type = "box", size = vec3(40, 0.2, 40), position = vec3(0, -0.1, 0), color = vec3(0.05, 0.05, 0.055) },
        { name = "strip_left", type = "box", size = vec3(0.35, 0.06, 7), position = vec3(-2.2, 4.2, 0),
          emissive = vec3(0.12, 0.125, 0.135), collision = false, cast_shadows = false },
        { name = "strip_middle", type = "box", size = vec3(0.35, 0.06, 7), position = vec3(0, 4.4, 0),
          emissive = vec3(0.12, 0.125, 0.135), collision = false, cast_shadows = false },
        { name = "strip_right", type = "box", size = vec3(0.35, 0.06, 7), position = vec3(2.2, 4.2, 0),
          emissive = vec3(0.12, 0.125, 0.135), collision = false, cast_shadows = false },
        { name = "key", type = "point_light", position = vec3(5, 6, 5), color = vec3(1, 0.97, 0.92), intensity = 0.2, radius = 18 },
        { name = "fill", type = "point_light", position = vec3(-6, 5, 2), color = vec3(0.9, 0.95, 1), intensity = 0.12, radius = 18 },
        { name = "back", type = "point_light", position = vec3(0, 6, -6), color = vec3(1, 1, 1), intensity = 0.2, radius = 18 },
    },
}

Showroom.controls_camera = true

function Showroom:on_start()
    self.angle = 215
    -- The dark room would make the eye adapt until the paint burns out.
    fox.graphics.exposure = k_exposure
    fox.graphics.purkinje = 0
end

function Showroom:on_update()
    local chosen = Cars.chosen()
    local wanted = chosen and chosen.path
    if wanted and wanted ~= self.shown then
        self.shown = wanted
        if self.car then self.car:remove() end
        -- A definition that does not load must not stop the menu.
        local ok, car = pcall(fox.vehicle.spawn, wanted, self.transform.world_position, 0)
        self.car, self.failed = ok and car or nil, not ok
        if not ok then fox.log.error(tostring(car)) end
    end
    if self.car and self.car.error then self.failed = true end
    if self.car and self.car.ready then self.car:set_input(0, 1, 0, 1) end
end

-- The window's centre and size in points; the whole view without one.
local function window()
    for _, id in ipairs(MainMenu.CAR_VIEWS) do
        local element = ui.find(id)
        if element and element:is_visible() then
            local x, y, w, h = element:rect()
            if w > 0 and h > 0 then return x + w / 2, y + h / 2, w, h end
        end
    end
    local w, h = ui.screen_size()
    return w / 2, h / 2, w, h
end

function Showroom:on_late_update()
    self.angle = self.angle + fox.time.unscaled_dt * 360 / k_seconds
    local a, pitch = math.rad(self.angle), math.rad(k_pitch)
    local centre = self.transform.world_position + vec3(0, 0.6, 0)
    local x, y, w, h = window()
    local screen_w, screen_h = ui.screen_size()
    local focal = screen_h / 2 / math.tan(math.rad(k_fov / 2)) -- points
    local distance = focal * math.max(k_width / w, k_tall / h)
    local back = vec3(math.sin(a) * math.cos(pitch), math.sin(pitch), math.cos(a) * math.cos(pitch))
    local right = vec3(-math.cos(a), 0, math.sin(a))
    local up = vec3(-math.sin(a) * math.sin(pitch), math.cos(pitch), -math.cos(a) * math.sin(pitch))
    -- Aiming beside the car puts it off the centre of the view, into the window.
    local target = centre - right * ((x - screen_w / 2) * distance / focal) + up * ((y - screen_h / 2) * distance / focal)
    fox.camera.fov = k_fov
    fox.camera.position = centre + back * distance
    fox.camera.look_at(target)
end

function Showroom:on_destroy()
    if self.car then self.car:remove() end
end

return Showroom
