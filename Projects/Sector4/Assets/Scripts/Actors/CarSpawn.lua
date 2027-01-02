-- A car spawn: loads a vehicle on start and drives it from the game view.
--
-- Place one in a level (its position and yaw are the spawn). While it exists
-- it owns fox.camera, and Game/PlayerController.lua stands down (see
-- controls_camera below). The car itself is runtime state: it is not saved
-- with the level and disappears when the scene reloads.
--
-- Controls: drive_throttle/drive_brake pedals, drive_steer steers,
-- drive_handbrake drifts, drive_shift_up/down shifts (forces manual), reset
-- returns to the spawn, drive_toggle_auto toggles the gearbox. The
-- HUD's Electronics page sets traction control and ABS; the steering assist
-- is on by default (the pause menu toggles it). A gamepad uses the left stick to
-- steer, the triggers for pedals, the right stick to orbit the chase/drone camera and
-- the shoulders to shift.
-- drive_camera (C, right stick click) cycles chase, bumper, driver, track-side
-- and drone cameras (implemented in Actors/CarCamera.lua). The HUD of the car on
-- camera is Game/CarHud.lua. The car chosen in the menu replaces `vehicle` for the
-- one that owns the camera.

local CarCamera = require("Actors.CarCamera")
local Session = require("Game.Session")

local k_steerStiffnessPad  = 10.0  -- 1/s: how fast steering follows the thumbstick
local k_steerStiffnessKeys = 6.0   -- 1/s: how fast steering follows keyboard input
local k_reverseDelay       = 0.25  -- s held at standstill before engaging reverse
local k_standstill         = 1.0   -- m/s

-- Until the driver toggles them, the headlights follow the sun: on once it is this low (degrees).
local k_headlights_sun_elevation = 8

local CarSpawn = fox.actor {
    components = {
        -- Render-only spawn marker (hidden, no collider) so the placement is
        -- visible to level tooling and the class owns at least one part.
        { name = "marker", type = "box", size = vec3(0.9, 0.05, 2.2), visible = false,
          collision = false, cast_shadows = false },
    },
    properties = {
        { name = "vehicle", type = "file",
          extensions = { "vehicle.json" },
          default = "Assets/Vehicles/Porsche911GT3R/vehicle.json",
          tooltip = "Vehicle definition (physics plus the visual mesh block)." },
        { name = "camera_distance", type = "number", default = 4.5, min = 4, max = 6,
          tooltip = "Chase camera distance behind the car in m." },
        { name = "camera_height", type = "number", default = 1.8, min = 1.4, max = 2.0,
          tooltip = "Chase camera height above the car origin in m." },
        { name = "camera_look_ahead", type = "number", default = 6, min = 0, max = 50,
          tooltip = "How far past the car the camera aims, in m." },
        { name = "line_assist", type = "boolean", default = true,
          tooltip = "Arrows on the ground along the car's optimal racing line, coloured by the car's speed: green has speed to spare, yellow is at the limit, red is too fast (toggle in the pause menu)." },
        { name = "ai_driver", type = "boolean", default = false,
          tooltip = "An AI driver drives the car round its racing line (on a level with an AI track; toggle in the pause menu). The drive actions are ignored meanwhile." },
        { name = "aggression", type = "number", default = 0.55, min = 0, max = 1,
          tooltip = "0 follows without challenging; 1 tries small openings." },
        { name = "adherence", type = "number", default = 1, min = 0, max = 1,
          tooltip = "Respect for racing rules. Low values and high aggression allow dirty moves." },
        { name = "defence", type = "number", default = 0.5, min = 0, max = 1,
          tooltip = "0 concedes; 1 protects the inside against more distant cars." },
        { name = "divebomb", type = "number", default = 1, min = 0, max = 1 },
        { name = "late_block", type = "number", default = 1, min = 0, max = 1 },
        { name = "squeeze", type = "number", default = 1, min = 0, max = 1 },
        { name = "own_camera", type = "boolean", default = true,
          tooltip = "Whether this car owns the game camera and HUD (disable on extra AI grid cars; next_car, Tab, cycles cars)." },
        { name = "steering_assist", type = "boolean", default = true,
          tooltip = "Steering help for the stick and the keys: they cannot overload the front tires, and the car countersteers slides (toggle in the pause menu). Off while a steering wheel is the active controller." },
    },
}

-- Game/PlayerController.lua leaves the camera alone while an actor whose class
-- sets this exists.
CarSpawn.controls_camera = true
CarSpawn.action_set = "driving"

-- Pure helpers (covered by CarSpawn_test.lua) -------------------------------

function CarSpawn.approach(value, target, maxDelta)
    return value + math.max(math.min(target - value, maxDelta), -maxDelta)
end

function CarSpawn.wants_reverse(gear, stopped, throttle, brake)
    if gear < 0 or not stopped then return false end
    return brake > 0.2 and throttle < 0.05
end

function CarSpawn.wants_forward(gear, stopped, throttle, brake)
    if gear >= 0 or not stopped then return false end
    return throttle > 0.2 and brake < 0.05
end

local k_driverActions = {
    { action = "drive_toggle_auto", apply = function(car) car.automatic = not car.automatic end },
    { action = "drive_shift_up",    apply = function(car) car:shift_up() end },
    { action = "drive_shift_down",  apply = function(car) car:shift_down() end },
    { action = "drive_headlights",  apply = function(car, spawn)
        spawn.lights_manual = true
        car.headlights = not car.headlights
    end },
}

local function stick_curve(value)
    if value == 0 then return 0 end
    return (value < 0 and -1 or 1) * math.abs(value) ^ 1.5
end

function CarSpawn:ensure_camera()
    if not self.camera then
        self.camera = CarCamera.new()
    end
    return self.camera
end

-- sector4.ai.set_driver options: the racecraft properties, overlaid by self.ai_profile
-- (a sector4.AIDriverOptions table a race director such as Actors/RaceControl sets).
function CarSpawn:ai_options()
    local options = { grip = 1, braking = 1, aggression = self.aggression, adherence = self.adherence, defence = self.defence,
                      divebomb = self.divebomb, late_block = self.late_block, squeeze = self.squeeze }
    for key, value in pairs(self.ai_profile or {}) do
        options[key] = value
    end
    return options
end

function CarSpawn:on_start()
    local transform = self.transform
    if not self.placement_due then -- a race director may have placed it already
        self.spawn_position = transform.world_position
        self.spawn_yaw = transform.rotation.y
    end
    self.steer = 0
    self.pad_steering = false
    self.reverse_timer = 0
    self.camera = CarCamera.new()
    self.lights_manual = false
    if self.own_camera and Session.launch and Session.launch.vehicle then self.vehicle = Session.launch.vehicle end
    local ok, car = pcall(fox.vehicle.spawn, self.vehicle, self.spawn_position, self.spawn_yaw, not self.own_camera)
    if ok then self.car = car else self.spawn_error = tostring(car) end -- the engine logs it
end

-- Why there will never be a car, or nil.
function CarSpawn:load_error()
    return self.spawn_error or self.car and self.car.error
end

-- Puts the car on its spawn. `resets` counts these jumps for the lap timers.
function CarSpawn:reset_car()
    self.car:reset(self.spawn_position, self.spawn_yaw)
    self.steer, self.reverse_timer = 0, 0
    self.resets = (self.resets or 0) + 1
end

-- Moves the car (and its reset point) somewhere else, once it has loaded.
function CarSpawn:place(position, yaw)
    self.spawn_position, self.spawn_yaw = position, yaw
    self.placement_due = true
end

-- Nobody drives: the last inputs would stay on.
function CarSpawn:release_controls(car)
    self.steer = 0
    car:set_input(0, 0, 0, 0)
end

function CarSpawn:on_update(dt)
    local car = self.car
    if car and car.ready then
        if self.placement_due then
            self.placement_due = false
            self:reset_car()
        end
        -- Applied while paused too, so the pause menu toggles show at once.
        sector4.line_assist.set(car, self.own_camera and self.line_assist)
        local ai = self.ai_driver and sector4.track.available and not self.held
        if ai and not sector4.ai.is_driving(car) then
            sector4.ai.set_driver(car, self:ai_options())
        elseif not ai and sector4.ai.is_driving(car) then
            sector4.ai.clear_driver(car)
            self.steer = 0
        end
    end
    if not car or not car.ready or dt <= 0 then
        return
    end
    if not self.own_camera then
        if not self.lights_manual then
            car.headlights = fox.lighting.sun_elevation < k_headlights_sun_elevation
        end
        if self.held then
            car:set_input(0, 1, 0, 0)
        elseif not sector4.ai.is_driving(car) then
            self:release_controls(car)
        end
        return
    end
    local blocked = Session.input_blocked()
    if blocked or self.view_changed_at == fox.time.frame then
        -- A menu has the keys, or another car handed the camera over this frame and
        -- its key press is spent.
    elseif fox.input.action_pressed("next_car") and #Session.cars() > 1 then
        Session.view()
        if not sector4.ai.is_driving(car) and not self.held then self:release_controls(car) end
        return
    end
    if sector4.ai.is_driving(car) then
        if not self.lights_manual then
            car.headlights = fox.lighting.sun_elevation < k_headlights_sun_elevation
        end
        if not blocked and fox.input.action_pressed("drive_camera") then
            self:ensure_camera():cycle(car)
        end
        return
    end
    if self.held then
        self.steer = 0
        car:set_input(0, 1, 0, 0)
        car.steering_wheel = 0
        if not blocked and fox.input.action_pressed("drive_camera") then
            self:ensure_camera():cycle(car)
        end
        return
    end
    if blocked then
        self:release_controls(car)
        return
    end

    self:handle_driver_actions(car)
    local throttle = fox.input.action_value("drive_throttle")
    local brake = fox.input.action_value("drive_brake")
    local steer, assisted = self:update_steering(car, dt)
    throttle, brake = self:resolve_reverse(car, throttle, brake, dt)
    car:set_input(throttle, brake, steer,
                  fox.input.action_down("drive_handbrake") and 1 or 0, assisted)
end

function CarSpawn:handle_driver_actions(car)
    if fox.input.action_pressed("reset") then
        self:reset_car()
    end
    for _, binding in ipairs(k_driverActions) do
        if fox.input.action_pressed(binding.action) then
            binding.apply(car, self)
        end
    end
    if not self.lights_manual then
        car.headlights = fox.lighting.sun_elevation < k_headlights_sun_elevation
    end
    if fox.input.action_pressed("drive_camera") then
        self:ensure_camera():cycle(car)
    end
end

-- Which device steers: the last one used. `analog`: the stick set `input`.
function CarSpawn.steers_with_pad(pad_steering, input, analog)
    if input ~= 0 then return analog end
    return pad_steering
end

-- A steering wheel sets the lock itself.
function CarSpawn.assists_steering(steering_assist, pad)
    return steering_assist and not pad.is_wheel
end

-- Returns the steer for car:set_input and whether the car's steering assist
-- filters it (the raw stick or keys); otherwise it is the lock, from a
-- progressive stick curve or the keys.
function CarSpawn:update_steering(car, dt)
    local input, analog = fox.input.action_value("drive_steer")
    self.pad_steering = CarSpawn.steers_with_pad(self.pad_steering, input, analog)
    if CarSpawn.assists_steering(self.steering_assist, fox.input.gamepad()) then
        self.steer = car.steering_wheel
        return input, true
    end
    local target = self.pad_steering and stick_curve(input) or input
    local stiffness = self.pad_steering and k_steerStiffnessPad or k_steerStiffnessKeys
    self.steer = self.steer + (target - self.steer) * (1 - math.exp(-dt * stiffness))
    return self.steer, false
end

-- Automatic: holding the brake at a standstill selects reverse, where the
-- pedals swap; holding throttle at a standstill returns to first.
function CarSpawn:resolve_reverse(car, throttle, brake, dt)
    if not car.automatic then
        return throttle, brake
    end
    local gear = car.gear
    local stopped = math.abs(car.speed) < k_standstill
    self.reverse_timer = self:reverse_hold(gear, stopped, throttle, brake, dt)
    if self.reverse_timer > k_reverseDelay then
        car:select_gear(gear < 0 and 1 or -1)
        self.reverse_timer = 0
    end
    if gear < 0 then
        return brake, throttle
    end
    return throttle, brake
end

function CarSpawn:reverse_hold(gear, stopped, throttle, brake, dt)
    if CarSpawn.wants_reverse(gear, stopped, throttle, brake) or
       CarSpawn.wants_forward(gear, stopped, throttle, brake) then
        return self.reverse_timer + dt
    end
    return 0
end

-- After the physics step, so the camera follows the same chassis transform
-- that this frame renders (on_update runs before the scene steps physics).
function CarSpawn:on_late_update(dt)
    local car = self.car
    if not self.own_camera or not car or not car.ready or dt <= 0 then
        return
    end
    self:ensure_camera():update(dt, car, self, {
        distance = self.camera_distance,
        height = self.camera_height,
        look_ahead = self.camera_look_ahead,
    })
end

function CarSpawn:on_destroy()
    if self.car then
        self.car:remove()
        self.car = nil
    end
end

return CarSpawn
