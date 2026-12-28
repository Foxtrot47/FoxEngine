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
-- drive_abs toggle the driver aids (the gamepad steering assist is on by
-- default; the pause menu toggles it). A gamepad uses the left stick to steer,
-- the triggers for pedals, the right stick to orbit the chase/drone camera and
-- the shoulders to shift.
-- drive_camera (C, right stick click) cycles chase, bumper, driver, track-side
-- and drone cameras (implemented in Actors/CarCamera.lua).

local CarCamera = require("Actors.CarCamera")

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
          tooltip = "Whether this car owns the game camera and HUD (disable on extra AI grid cars; press Tab in Play mode to cycle cars)." },
        { name = "steering_assist", type = "boolean", default = true,
          tooltip = "Steering help for the stick and the keys: they cannot overload the front tires, and the car countersteers slides (toggle in the pause menu). Off while a steering wheel is the active controller." },
    },
}

-- Game/PlayerController.lua leaves the camera alone while an actor whose class
-- sets this exists.
CarSpawn.controls_camera = true

-- Pure helpers (covered by CarSpawn_test.lua) -------------------------------

function CarSpawn.approach(value, target, maxDelta)
    return value + math.max(math.min(target - value, maxDelta), -maxDelta)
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

function CarSpawn:ensure_camera()
    if not self.camera then
        self.camera = CarCamera.new()
    end
    return self.camera
end

-- set_ai_driver options: the racecraft properties, overlaid by self.ai_profile
-- (a fox.AIDriverOptions table a race director such as Game/RaceControl sets).
function CarSpawn:ai_options()
    local options = { aggression = self.aggression, adherence = self.adherence, defence = self.defence,
                      divebomb = self.divebomb, late_block = self.late_block, squeeze = self.squeeze }
    for key, value in pairs(self.ai_profile or {}) do
        options[key] = value
    end
    return options
end

function CarSpawn:on_start()
    local transform = self.transform
    self.spawn_position = transform.world_position
    self.spawn_yaw = transform.rotation.y
    self.steer = 0
    self.pad_steering = false
    self.reverse_timer = 0
    self.camera = CarCamera.new()
    self.lights_manual = false
    self.car = fox.vehicle.spawn(self.vehicle, self.spawn_position, self.spawn_yaw)
end

function CarSpawn:on_update(dt)
    local car = self.car
    if car and car.ready then
        -- Applied while paused too, so the pause menu toggles show at once.
        car.line_assist = self.own_camera and self.line_assist
        local ai = self.ai_driver and fox.track.available and not self.held
        if ai and not car.ai_driving then
            car:set_ai_driver(self:ai_options())
        elseif not ai and car.ai_driving then
            car:clear_ai_driver()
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
                    next_actor.own_camera = true
                    next_actor._camera_switched_this_frame = true
                    next_actor:ensure_camera():reset()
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
            self:ensure_camera():cycle(car)
        end
        return
    end
    if self.held then
        self.steer = 0
        car:set_input(0, 1, 0, 0)
        car.steering_wheel = 0
        if fox.input.action_pressed("drive_camera") then
            self:ensure_camera():cycle(car)
        end
        return
    end

    self:handle_driver_actions(car)
    local pad = fox.input.gamepad()
    local throttle = pedal_value(pad.right_trigger, "drive_throttle")
    local brake = pedal_value(pad.left_trigger, "drive_brake")
    local steer, assisted = self:update_steering(car, pad, dt)
    throttle, brake = self:resolve_reverse(car, throttle, brake, dt)
    car:set_input(throttle, brake, steer,
                  fox.input.action_down("drive_handbrake") and 1 or 0, assisted)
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
        self:ensure_camera():cycle(car)
    end
end

-- Which device steers: the last one used.
function CarSpawn.steers_with_pad(pad_steering, stick, keys)
    if keys ~= 0 then return math.abs(stick) > 0.5 end
    return pad_steering or stick ~= 0
end

-- A steering wheel sets the lock itself.
function CarSpawn.assists_steering(steering_assist, pad)
    return steering_assist and not pad.is_wheel
end

-- Returns the steer for car:set_input and whether the car's steering assist
-- filters it (the raw stick or keys); otherwise it is the lock, from a
-- progressive stick curve or the keys.
function CarSpawn:update_steering(car, pad, dt)
    local stick = stick_curve(pad.left_x)
    local keys = key_steer()
    self.pad_steering = CarSpawn.steers_with_pad(self.pad_steering, stick, keys)
    if CarSpawn.assists_steering(self.steering_assist, pad) then
        self.steer = car.steering_wheel
        return self.pad_steering and pad.left_x or keys, true
    end
    local target = self.pad_steering and stick or keys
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
    CarSpawn.draw_dashboard(car, width, height,
                            CarSpawn.assists_steering(self.steering_assist, fox.input.gamepad()))
    local multi = #fox.world.actors("Assets/Scripts/Actors/CarSpawn.lua") > 1
    local cam_text = "Camera: " .. self:ensure_camera():label() .. "  (C to switch)"
    if multi then
        cam_text = cam_text .. "   |   " .. (self.entity and self.entity.name or tostring(car)) .. "  (Tab to switch car)"
    end
    fox.ui.draw_text(24, 24, cam_text, fox.ui.rgba(1, 1, 1, 0.85))
    local ai = car:ai_state()
    if ai then
        fox.ui.draw_text(24, 48, CarSpawn.ai_label(ai), fox.ui.rgba(1, 1, 1, 0.85))
        CarSpawn.draw_duel_debug(ai, car)
    end
    if car.wake > 0.01 then
        fox.ui.draw_text(24, 72, string.format("Tow %.0f%%", car.wake * 100), fox.ui.rgba(0.6, 0.9, 1, 0.9))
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
    if ai.move and ai.move ~= "none" and ai.move ~= "follow" then
        text = text .. string.format("   %s T%d", ai.move, ai.move_corner)
        if math.abs(ai.brake_offset) >= 0.5 then
            text = text .. string.format(" (%+.0f m)", ai.brake_offset)
        end
    end
    if ai.squeezing then text = text .. "   squeezing" end
    return text
end

local function lane_slot_name(count, index)
    if not index then return "?" end
    if count == 2 then
        return index == 0 and "Left" or "Right"
    end
    if index == 0 then return "Left" end
    if index == 1 then return "Middle" end
    return "Right"
end

-- Structured debug readout for duel / side-by-side mode, or nil when in clear air.
function CarSpawn.duel_info(ai, car)
    if not ai or ai.status ~= "driving" then return nil end
    local move = ai.move or "none"
    local sbs = ai.side_by_side or 0
    local traffic = ai.traffic or "clear"
    local active = sbs >= 2 or move ~= "none" or traffic == "alongside" or traffic == "passing"
    if not active then return nil end

    local corner = (ai.move_corner and ai.move_corner > 0) and ("T" .. tostring(ai.move_corner)) or "next corner"
    local line = ai.line or "optimal"

    -- Role / header
    local role = "stalking"
    local title = "DUEL: FOLLOWING"
    if move == "inside" or move == "outside" or move == "cutback" or move == "divebomb" or move == "attack" then
        role = "attack"
        title = sbs >= 2 and string.format("DUEL: ATTACKING (%d-WIDE)", sbs) or "DUEL: ATTACKING"
    elseif move == "cover" or move == "late_block" or move == "concede" then
        role = "defend"
        title = sbs >= 2 and string.format("DUEL: DEFENDING (%d-WIDE)", sbs) or "DUEL: DEFENDING"
    elseif sbs >= 2 then
        role = "side"
        title = string.format("DUEL: SIDE-BY-SIDE (%d-WIDE)", sbs)
    elseif traffic == "passing" then
        role = "side"
        title = "TRAFFIC: PASSING"
    end

    -- What it is currently doing
    local now_text
    if sbs >= 2 then
        now_text = string.format("Now: %d-wide %s lane (%s)", sbs, lane_slot_name(sbs, ai.lane_index), line)
    elseif traffic == "alongside" then
        now_text = string.format("Now: Alongside rival (%s)", line)
    elseif traffic == "passing" then
        now_text = string.format("Now: Going round slower car (%s)", line)
    elseif traffic == "following" and ai.gap then
        now_text = string.format("Now: Following %.1f m behind (%s)", ai.gap, line)
    else
        now_text = string.format("Now: On %s", line)
    end
    if ai.squeezing then
        now_text = now_text .. "  [SQUEEZING]"
    end

    -- What it is going to do
    local lead = ai.pass_lead or 0
    local lead_str = math.abs(lead) >= 0.1 and string.format(" (exit lead %+.1f m)", lead) or ""
    local plan_text
    if move == "inside" then
        plan_text = string.format("Plan: Overtake INSIDE at %s%s", corner, lead_str)
    elseif move == "outside" then
        plan_text = string.format("Plan: Overtake OUTSIDE at %s%s", corner, lead_str)
    elseif move == "cutback" then
        plan_text = string.format("Plan: Switchback CUTBACK at %s%s", corner, lead_str)
    elseif move == "divebomb" then
        plan_text = string.format("Plan: DIVEBOMB inside at %s%s", corner, lead_str)
    elseif move == "attack" then
        plan_text = string.format("Plan: Looking for opening at %s (chance %.0f%%)", corner, (ai.chance or 0) * 100)
    elseif move == "cover" then
        plan_text = string.format("Plan: Defend INSIDE at %s (%s)", corner, line)
    elseif move == "late_block" then
        plan_text = string.format("Plan: LATE BLOCK at %s", corner)
    elseif move == "concede" then
        plan_text = string.format("Plan: Concede inside, hold outside at %s", corner)
    elseif move == "follow" then
        plan_text = string.format("Plan: Hold station into %s (no clean pass)", corner)
    elseif sbs >= 2 then
        plan_text = "Plan: Hold side-by-side lane through corner"
    else
        plan_text = "Plan: Clear obstacle and rejoin optimal"
    end

    -- Live lateral / speed targets
    local lat_str = (ai.lateral and ai.lane)
        and string.format("Lat: %+.1f -> %+.1f m", ai.lateral, ai.lane)
        or string.format("Line: %s", line)
    local spd_now = car and car.speed and (math.abs(car.speed) * 3.6) or nil
    local spd_tgt = ai.target_speed and (ai.target_speed * 3.6) or nil
    local spd_str = (spd_now and spd_tgt)
        and string.format("Spd: %.0f / %.0f km/h", spd_now, spd_tgt)
        or (spd_tgt and string.format("Tgt: %.0f km/h", spd_tgt) or "")
    local brake_str = (ai.brake_offset and math.abs(ai.brake_offset) >= 0.4)
        and string.format("  Brake %+.1fm", ai.brake_offset) or ""
    local detail_text = lat_str .. (spd_str ~= "" and ("   " .. spd_str) or "") .. brake_str

    return {
        role = role,
        title = title,
        now = now_text,
        plan = plan_text,
        detail = detail_text,
    }
end

function CarSpawn.draw_duel_debug(ai, car)
    local info = CarSpawn.duel_info(ai, car)
    if not info then return end
    local x, y, w, h = 24, 98, 390, 96
    local accent = fox.ui.rgba(0.75, 0.78, 0.85, 1)
    if info.role == "attack" then
        accent = fox.ui.rgba(1.0, 0.62, 0.18, 1)
    elseif info.role == "defend" then
        accent = fox.ui.rgba(0.42, 0.72, 1.0, 1)
    elseif info.role == "side" then
        accent = fox.ui.rgba(0.32, 0.95, 0.72, 1)
    end
    fox.ui.draw_rect(x, y, w, h, fox.ui.rgba(0.05, 0.06, 0.09, 0.72), true, 6)
    fox.ui.draw_rect(x, y, 4, h, accent, true, 2)
    fox.ui.draw_text(x + 12, y + 8,  info.title,  accent)
    fox.ui.draw_text(x + 12, y + 30, info.now,    fox.ui.rgba(0.95, 0.95, 0.95, 0.95))
    fox.ui.draw_text(x + 12, y + 50, info.plan,   fox.ui.rgba(1.0, 0.94, 0.72, 0.95))
    fox.ui.draw_text(x + 12, y + 70, info.detail, fox.ui.rgba(0.72, 0.78, 0.86, 0.9))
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
