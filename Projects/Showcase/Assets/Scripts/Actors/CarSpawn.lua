-- A car spawn: loads a vehicle on start and drives it from the game view.
--
-- Place one in a level (its position and yaw are the spawn). While it exists
-- it owns fox.camera, and Game/PlayerController.lua stands down (see
-- controls_camera below). The car itself is runtime state: it is not saved
-- with the level and disappears when the scene reloads.
--
-- Controls: drive_throttle/drive_brake pedals, drive_left/drive_right steer,
-- drive_handbrake drifts, drive_shift_up/down shifts (forces manual), reset
-- returns to the spawn, drive_toggle_auto toggles the gearbox, drive_tc and
-- drive_abs toggle the driver aids (the speed-sensitive steering lock is off by
-- default; the pause menu toggles it). A gamepad uses the left stick to steer,
-- the triggers for pedals, the right stick to orbit the chase camera and the
-- shoulders to shift.
-- drive_camera (C, right stick click) cycles chase, bumper, driver and two
-- track-side cameras.

-- Below k_steerFullLockSpeed the assist keeps full lock (hairpins, donuts: a
-- sliding car relaunching at walking pace must not lose steering); above it the
-- lock halves k_steerRefSpeed later, close to the old 1 / (1 + v / 18) at speed.
local k_steerFullLockSpeed = 12.0  -- m/s
local k_steerRefSpeed      = 13.7  -- m/s past full-lock speed where the assisted lock halves
local k_steerStiffnessPad  = 10.0  -- 1/s: how fast steering follows the thumbstick
local k_steerStiffnessKeys = 6.0   -- 1/s: how fast steering follows keyboard input
local k_reverseDelay   = 0.25  -- s held at standstill before engaging reverse
local k_standstill     = 1.0   -- m/s
local k_cameraStiffness = 9.0  -- 1/s
local k_slopeStiffness = 3.0  -- 1/s: how fast the chase camera follows the road slope
local k_headStiffness  = 14.0  -- 1/s: how fast an onboard view follows the chassis roll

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
          tooltip = "Arrows on the ground along the car's optimal racing line: green full throttle, yellow partial throttle, red brake (toggle in the pause menu)." },
        { name = "ai_driver", type = "boolean", default = false,
          tooltip = "An AI driver drives the car round its racing line (on a level with an AI track; toggle in the pause menu). The drive actions are ignored meanwhile." },
        { name = "own_camera", type = "boolean", default = true,
          tooltip = "Whether this car owns the game camera and HUD (disable on extra AI grid cars; press Tab in Play mode to cycle cars)." },
        { name = "steering_assist", type = "boolean", default = false,
          tooltip = "Reduce steering lock above 43 km/h, so a thumbstick or keys cannot overload the front tires (toggle in the pause menu)." },
    },
}

-- Game/PlayerController.lua leaves the camera alone while an actor whose class
-- sets this exists.
CarSpawn.controls_camera = true

-- Pure helpers (covered by CarSpawn_test.lua) -------------------------------

function CarSpawn.approach(value, target, maxDelta)
    return value + math.max(math.min(target - value, maxDelta), -maxDelta)
end

-- Rotates a ground-plane direction by yaw in degrees (positive turns +Z to +X).
function CarSpawn.rotate_y(direction, yaw)
    local a = math.rad(yaw)
    local c, s = math.cos(a), math.sin(a)
    return vec3(direction.x * c + direction.z * s, 0, -direction.x * s + direction.z * c)
end

function CarSpawn.gear_label(gear)
    if gear < 0 then return "R" end
    if gear == 0 then return "N" end
    return tostring(gear)
end

function CarSpawn.aids_label(car, steering_assist)
    local aids = car.automatic and "AUTO" or "MAN"
    if steering_assist then
        aids = aids .. " SA"
    end
    if car.traction_control then
        local tag = car.traction_control_level and ("TC" .. tostring(car.traction_control_level)) or "TC"
        aids = aids .. (car.traction_control_active and (" [" .. tag .. "]") or (" " .. tag))
    end
    if car.abs then
        aids = aids .. (car.abs_active and " [ABS]" or " ABS")
    end
    return aids
end

function CarSpawn.wants_reverse(gear, stopped, throttle, brake)
    if gear < 0 or not stopped then return false end
    return brake > 0.2 and throttle < 0.05
end

function CarSpawn.wants_forward(gear, stopped, throttle, brake)
    if gear >= 0 or not stopped then return false end
    return throttle > 0.2 and brake < 0.05
end

-- Next entry after `current` (wrapping) for which usable(index) is true;
-- `current` itself when none is.
function CarSpawn.next_camera_mode(current, count, usable)
    for step = 1, count do
        local index = (current - 1 + step) % count + 1
        if usable(index) then
            return index
        end
    end
    return current
end

-- Where a track-side camera stands for a car: `ahead` m along its heading and
-- `side` m to its right, at the car's height.
function CarSpawn.trackside_spot(car_position, car_forward, spec)
    local right = CarSpawn.rotate_y(car_forward, 90)
    return car_position + car_forward * spec.ahead + right * spec.side
end

-- The car has driven past the camera by spec.pass m, or is spec.max m away.
function CarSpawn.trackside_expired(spot, car_position, car_forward, spec)
    local offset = spot - car_position
    return offset:dot(car_forward) < -spec.pass or offset:length() > spec.max
end

-- Onboard views tilt with the chassis (banking, body roll, kerbs) like a
-- driver's head does, a little damped so suspension chatter does not shake
-- the horizon. Moves `current` towards `target` (unit up vectors).
function CarSpawn.smooth_up(current, target, dt)
    local blend = 1 - math.exp(-dt * k_headStiffness)
    return (current + (target - current) * blend):normalized()
end

-- Tilts a chassis view about the chassis right axis: negative degrees look
-- down. Returns the new forward and up.
function CarSpawn.pitch_view(forward, up, degrees)
    local c, s = math.cos(math.rad(degrees)), math.sin(math.rad(degrees))
    return (forward * c + up * s):normalized(), (up * c - forward * s):normalized()
end

-- Forward and up of a view along the ground direction `dir` on a slope of
-- `pitch` degrees (positive uphill).
function CarSpawn.slope_frame(dir, pitch)
    local c, s = math.cos(math.rad(pitch)), math.sin(math.rad(pitch))
    return dir * c + vec3(0, s, 0), vec3(0, c, 0) - dir * s
end

-- Camera modes, cycled with drive_camera. `mount` modes follow a camera mount
-- of the vehicle definition; `spot` modes are fixed track-side cameras (long
-- lenses, to judge the sound over distance and the fly-by Doppler).
local k_cameraModes = {
    { label = "Chase" },
    { label = "Bumper", mount = "bumper", fov = 70 },
    { label = "Driver", mount = "driver", fov = 60},
    { label = "Trackside", fov = 35,
      spot = { ahead = 90, side = 12, height = 1.6, pass = 45, max = 260 } },
    { label = "Far trackside", fov = 16,
      spot = { ahead = 260, side = 30, height = 3.0, pass = 120, max = 450 } },
}

local k_driverActions = {
    { action = "drive_toggle_auto", apply = function(car) car.automatic = not car.automatic end },
    { action = "drive_shift_up",    apply = function(car) car:shift_up() end },
    { action = "drive_shift_down",  apply = function(car) car:shift_down() end },
    { action = "drive_tc",          apply = function(car) car.traction_control = not car.traction_control end },
    { action = "drive_abs",         apply = function(car) car.abs = not car.abs end },
    { action = "drive_headlights",  apply = function(car, spawn)
        spawn.lights_manual = true
        car.headlights = not car.headlights
    end },
}

-- Until the driver toggles them, the headlights follow the sun: on once it is this low (degrees).
local k_headlights_sun_elevation = 8

local function stick_curve(value)
    if value == 0 then return 0 end
    return (value < 0 and -1 or 1) * math.abs(value) ^ 1.5
end

local function key_steer()
    local keys = 0
    if fox.input.action_down("drive_left") then keys = keys - 1 end
    if fox.input.action_down("drive_right") then keys = keys + 1 end
    return keys
end

local function pedal_value(trigger, action)
    return math.max(trigger, fox.input.action_down(action) and 1 or 0)
end

function CarSpawn:on_start()
    local transform = self.transform
    self.spawn_position = transform.world_position
    self.spawn_yaw = transform.rotation.y
    self.steer = 0
    self.orbit_yaw = 0
    self.reverse_timer = 0
    self.camera_dir = nil
    self.camera_mode = 1
    self.camera_spot = nil
    self.mounts = {}
    self.lights_manual = false
    self.car = fox.vehicle.spawn(self.vehicle, self.spawn_position, self.spawn_yaw)
end

function CarSpawn:on_update(dt)
    local car = self.car
    if car and car.ready then
        -- Applied while paused too, so the pause menu toggles show at once.
        car.line_assist = self.own_camera and self.line_assist
        local ai = self.ai_driver and fox.track.available
        if ai and not car.ai_driving then
            car:set_ai_driver()
        elseif not ai and car.ai_driving then
            car:clear_ai_driver()
            self.steer = 0
        end
    end
    if not car or not car.ready or dt <= 0 then
        return
    end
    if not self.own_camera then
        car.onboard_sound = false
        if not self.lights_manual then
            car.headlights = fox.lighting.sun_elevation < k_headlights_sun_elevation
        end
        return
    end
    if self._camera_switched_this_frame then
        self._camera_switched_this_frame = false
    elseif fox.input.key_pressed("Tab") then
        local spawns = fox.world.actors("Assets/Scripts/Actors/CarSpawn.lua")
        if #spawns > 1 then
            for i, actor in ipairs(spawns) do
                if actor == self then
                    local next_actor = spawns[i % #spawns + 1]
                    self.own_camera = false
                    car.onboard_sound = false
                    next_actor.own_camera = true
                    next_actor._camera_switched_this_frame = true
                    next_actor.camera_dir = nil
                    next_actor.camera_up = nil
                    next_actor.camera_pitch = nil
                    next_actor.camera_spot = nil
                    break
                end
            end
            return
        end
    end
    if car.ai_driving then
        if not self.lights_manual then
            car.headlights = fox.lighting.sun_elevation < k_headlights_sun_elevation
        end
        if fox.input.action_pressed("drive_camera") then
            self:cycle_camera(car)
        end
        return
    end

    self:handle_driver_actions(car)
    local pad = fox.input.gamepad()
    local throttle = pedal_value(pad.right_trigger, "drive_throttle")
    local brake = pedal_value(pad.left_trigger, "drive_brake")
    self:update_steering(car, pad, dt)
    throttle, brake = self:resolve_reverse(car, throttle, brake, dt)
    car:set_input(throttle, brake, self.steer,
                  fox.input.action_down("drive_handbrake") and 1 or 0)
    car.steering_wheel = self.steer
end

function CarSpawn:handle_driver_actions(car)
    if fox.input.action_pressed("reset") then
        car:reset(self.spawn_position, self.spawn_yaw)
        self.steer = 0
        self.reverse_timer = 0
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
        self:cycle_camera(car)
    end
end

-- Switches to the next usable camera mode (a vehicle definition may omit the
-- driver or bumper mount).
function CarSpawn:cycle_camera(car)
    local mode = CarSpawn.next_camera_mode(self.camera_mode, #k_cameraModes, function(index)
        local mount = k_cameraModes[index].mount
        if not mount then
            return true
        end
        if self.mounts[mount] == nil then
            self.mounts[mount] = (pcall(car.camera_mount, car, mount))
        end
        return self.mounts[mount]
    end)
    self.camera_mode = mode
    self.camera_spot = nil
    self.camera_dir = nil
    self.camera_up = nil
    self.camera_pitch = nil
    fox.camera.fov = k_cameraModes[mode].fov or self.base_fov or fox.camera.fov
end

-- Progressive stick curve, plus with steering_assist reduced lock with speed
-- (a thumbstick has no force feedback to find the grip limit).
function CarSpawn:update_steering(car, pad, dt)
    local stick = stick_curve(pad.left_x)
    local keys = key_steer()
    local using_stick = math.abs(stick) > math.abs(keys) * 0.5
    local lock = self.steering_assist
        and 1 / (1 + math.max(math.abs(car.speed) - k_steerFullLockSpeed, 0) / k_steerRefSpeed)
        or 1
    local target = (using_stick and stick or keys) * lock
    local stiffness = using_stick and k_steerStiffnessPad or k_steerStiffnessKeys
    self.steer = self.steer + (target - self.steer) * (1 - math.exp(-dt * stiffness))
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
    self:update_camera(dt, car)
end

function CarSpawn:update_camera(dt, car)
    if not self.base_fov then
        self.base_fov = fox.camera.fov
    end
    local mode = k_cameraModes[self.camera_mode]
    car.onboard_sound = mode.mount ~= nil
    if mode.mount then
        self:update_mounted_camera(dt, car, mode)
    elseif mode.spot then
        self:update_trackside_camera(car, mode.spot)
    else
        self:update_chase_camera(dt, car)
    end
end

-- Bumper and driver cameras ride the chassis and pitch and roll with it; both
-- hear the inside sound bank (onboard_sound), as in LMU.
function CarSpawn:update_mounted_camera(dt, car, mode)
    local position, forward, up = car:camera_mount(mode.mount)
    if mode.pitch then
        forward, up = CarSpawn.pitch_view(forward, up, mode.pitch)
    end
    -- First frame of the view (or after a mode switch) starts on the chassis up.
    self.camera_up = self.camera_up and CarSpawn.smooth_up(self.camera_up, up, dt) or up
    fox.camera.position = position
    fox.camera.look_at(position + forward * 20, self.camera_up)
end

-- Fixed track-side camera: it waits beside the road ahead of the car, follows
-- it with a long lens and hops to a new spot once the car has passed.
function CarSpawn:update_trackside_camera(car, spec)
    local car_position = car.position
    local spot = self.camera_spot
    if not spot or CarSpawn.trackside_expired(spot, car_position, car.forward, spec) then
        spot = CarSpawn.trackside_spot(car_position, car.forward, spec)
        -- Stand on the ground there: whatever static geometry is below the spot.
        local hit = fox.physics.raycast(spot + vec3(0, 60, 0), vec3(0, -1, 0), 150)
        spot = vec3(spot.x, (hit and hit.position.y or car_position.y) + spec.height, spot.z)
        self.camera_spot = spot
    end
    fox.camera.position = spot
    fox.camera.look_at(car_position + vec3(0, 0.6, 0))
end

function CarSpawn:update_chase_camera(dt, car)
    local pad = fox.input.gamepad()
    -- The right stick's direction picks the viewing direction around the car
    -- (right = right side, down = behind); released, the view returns forward.
    local target = 0
    if pad.right_x * pad.right_x + pad.right_y * pad.right_y > 0.25 * 0.25 then
        target = math.deg(math.atan(pad.right_x, pad.right_y))
    end
    local delta = (target - self.orbit_yaw + 180) % 360 - 180  -- shortest way round
    self.orbit_yaw = (self.orbit_yaw + delta * (1 - math.exp(-dt * 10)) + 180) % 360 - 180
    local view = CarSpawn.rotate_y(car.forward, self.orbit_yaw)

    -- Only the viewing direction is smoothed (so turns swing the camera in
    -- gently); distance to the car is fixed, so acceleration never pulls the
    -- camera back.
    if not self.camera_dir then
        self.camera_dir = view
    else
        local blend = 1 - math.exp(-dt * k_cameraStiffness)
        self.camera_dir = (self.camera_dir + (view - self.camera_dir) * blend):normalized()
    end
    local dir = self.camera_dir
    local car_position = car.position

    -- The camera sits in the road's slope frame, so on a hill the car keeps its
    -- place in the picture and the road ahead stays in view. The slope is the
    -- chassis pitch, low-passed so crests and dips ease in instead of snapping.
    local pitch = car.pitch
    if not self.camera_pitch then
        self.camera_pitch = pitch
    else
        self.camera_pitch = self.camera_pitch + (pitch - self.camera_pitch) * (1 - math.exp(-dt * k_slopeStiffness))
    end
    local forward, up = CarSpawn.slope_frame(dir, self.camera_pitch)

    fox.camera.position = car_position - forward * self.camera_distance + up * self.camera_height
    -- Aim past the car so the road ahead stays in view over the wing.
    fox.camera.look_at(car_position + forward * self.camera_look_ahead + up * 0.8)
end

function CarSpawn:on_gui()
    if not self.own_camera then
        return
    end
    local car = self.car
    local width, height = fox.ui.screen_size()
    if not car or not car.ready then
        fox.ui.draw_text(24, height - 48, "Loading car...", fox.ui.rgba(1, 1, 1, 0.9))
        return
    end
    CarSpawn.draw_dashboard(car, width, height, self.steering_assist)
    local multi = #fox.world.actors("Assets/Scripts/Actors/CarSpawn.lua") > 1
    local cam_text = "Camera: " .. k_cameraModes[self.camera_mode].label .. "  (C to switch)"
    if multi then
        cam_text = cam_text .. "   |   " .. (self.entity and self.entity.name or tostring(car)) .. "  (Tab to switch car)"
    end
    fox.ui.draw_text(24, 24, cam_text, fox.ui.rgba(1, 1, 1, 0.85))
    local ai = car:ai_state()
    if ai then
        fox.ui.draw_text(24, 48, CarSpawn.ai_label(ai), fox.ui.rgba(1, 1, 1, 0.85))
    end
end

-- "m:ss.mmm" (lap times).
function CarSpawn.format_lap(seconds)
    local minutes = math.floor(seconds / 60)
    return string.format("%d:%06.3f", minutes, seconds - minutes * 60)
end

-- One HUD line for an AI driver's state.
function CarSpawn.ai_label(ai)
    if ai.status == "waiting" then
        return "AI driver: waiting for racing lines"
    elseif ai.status == "stuck" then
        return "AI driver: out (stuck)"
    end
    local text = "AI driver: " .. (ai.lap_time > 0 and ("lap " .. (ai.laps + 1) .. "  " .. CarSpawn.format_lap(ai.lap_time))
                                                       or "out lap")
    if ai.last_lap > 0 then
        text = text .. "   last " .. CarSpawn.format_lap(ai.last_lap) .. "   best " .. CarSpawn.format_lap(ai.best_lap)
    end
    if ai.status == "recovering" then
        text = text .. "   recovering" .. (ai.traffic == "yielding" and ", waiting for traffic" or "")
    elseif ai.mistake then
        text = text .. "   " .. ai.mistake .. (ai.mistake_corner > 0 and (" at T" .. ai.mistake_corner) or "")
    end
    if ai.traffic == "following" and ai.gap then
        text = text .. string.format("   following %.0f m", ai.gap)
    elseif ai.traffic == "passing" or ai.traffic == "alongside" then
        text = text .. "   " .. ai.traffic
    end
    return text
end

function CarSpawn.draw_dashboard(car, width, height, steering_assist)
    local speed = math.abs(car.speed) * 3.6
    fox.ui.draw_text(width - 250, height - 120, string.format("%3.0f", speed),
                     fox.ui.rgba(1, 1, 1, 0.95))
    fox.ui.draw_text(width - 150, height - 104, "km/h", fox.ui.rgba(0.8, 0.8, 0.8, 0.9))
    fox.ui.draw_text(width - 96, height - 124, CarSpawn.gear_label(car.gear),
                     fox.ui.rgba(1, 0.82, 0.24, 1))
    CarSpawn.draw_rpm_bar(car, width, height, steering_assist)
end

function CarSpawn.draw_rpm_bar(car, width, height, steering_assist)
    -- Full scale sits a little past the limiter so it stays visible.
    local ratio = math.min(car.rpm / (car.limiter_rpm * 1.01), 1)
    local x, y, w, h = width - 250, height - 54, 240, 10
    fox.ui.draw_rect(x, y, w, h, fox.ui.rgba(0, 0, 0, 0.55), true)
    local color = ratio > 0.9 and fox.ui.rgba(1, 0.28, 0.16, 1) or fox.ui.rgba(0.31, 0.78, 1, 1)
    fox.ui.draw_rect(x, y, w * ratio, h, color, true)
    fox.ui.draw_text(x, y + 14, string.format("%5.0f rpm  %s", car.rpm, CarSpawn.aids_label(car, steering_assist)),
                     fox.ui.rgba(0.86, 0.86, 0.86, 0.9))
end

function CarSpawn:on_destroy()
    self.car = nil
end

return CarSpawn
