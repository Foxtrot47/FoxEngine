-- Camera controller for Actors/CarSpawn.lua.
-- Manages camera modes (chase, mounted bumper/driver, track-side, action drone),
-- static occlusion/ground checks, rival framing, and per-mode smoothing state.

local CarCameraMath = require("Actors.CarCameraMath")

local CarCamera = {}
CarCamera.__index = CarCamera

local k_cameraStiffness  = 9.0  -- 1/s
local k_slopeStiffness   = 3.0  -- 1/s: how fast the chase camera follows the road slope
local k_occludedCutDelay = 0.25 -- s of sustained static occlusion before track-side cuts
local k_tracksideFovTime = 0.55 -- s: smooth time for track-side telephoto zoom
local k_droneDirTime     = 0.35 -- s: smooth time for drone heading follow
local k_dronePitchTime   = 0.45 -- s: smooth time for drone slope follow
local k_droneFrameTime   = 0.85 -- s: smooth time for drone distance/height/side framing
local k_droneFocusTime   = 0.70 -- s: smooth time for drone aim offset
local k_droneSideTime    = 1.40 -- s: smooth time for drone sweeping left/right
local k_droneSideHold    = 1.80 -- s: minimum hold before flipping outside-of-corner side
local k_droneFovTime     = 0.90 -- s: smooth time for drone FOV transitions
local k_droneLiftUpRate  = 5.0  -- 1/s: how fast drone rises over a low barrier
local k_droneLiftDnRate  = 1.2  -- 1/s: how fast drone settles back after clearing a barrier
local k_droneArmInRate   = 14.0 -- 1/s: how fast drone pulls in when a wall blocks sight
local k_droneArmOutRate  = 1.8  -- 1/s: how fast drone eases back out after clearing a wall
local k_droneFloorDnRate = 2.0  -- 1/s: how fast the ground-clearance floor relaxes downward

-- Camera modes, cycled with drive_camera. `mount` modes follow a camera mount
-- of the vehicle definition; `spot` is a fixed track-side camera that holds
-- its shot until the car is far away or out of view; `drone` follows the
-- action up close (and widens to frame a nearby car during an overtake).
local k_cameraModes = {
    { label = "Chase", listener = "chase" },
    { label = "Bumper", listener = "bumper", mount = "bumper", fov = 70 },
    { label = "Driver", listener = "cockpit", mount = "driver", fov = 60 },
    { label = "Trackside", listener = "trackside", fov = 32,
      spot = { ahead = 140, side = 14, height = 3.0, pass = 220, max = 320,
               min_fov = 14, max_fov = 44 } },
    { label = "Drone", listener = "free", fov = 52,
      drone = { distance = 6.8, side = 3.2, height = 2.6, look_ahead = 2.0,
                rival_range = 26, rival_full = 12, min_ground = 1.2,
                fov = 52, fov_max = 60 } },
}

-- Scene query helpers -------------------------------------------------------

-- Casts straight down skipping dynamic bodies (cars) so we measure the road or
-- terrain rather than a car roof.
local function raycast_static_down(x, start_y, z, max_dist)
    local y = start_y
    local remaining = max_dist
    for _ = 1, 3 do
        if remaining <= 0 then
            return nil
        end
        local hit = fox.physics.raycast(vec3(x, y, z), vec3(0, -1, 0), remaining)
        if not hit then
            return nil
        end
        if not hit.dynamic then
            return hit
        end
        local step = math.max((y - hit.position.y) + 2.2, 2.2)
        y = y - step
        remaining = remaining - step
    end
    return nil
end

-- Ground height at (x, z) relative to ref_y. Tries a modest ceiling first so
-- high overpasses/gantries do not steal the hit, then casts high for hills
-- rising above ref_y + 18 m.
local function sample_ground(x, z, ref_y)
    local hit = raycast_static_down(x, ref_y + 18, z, 80)
    if hit and hit.normal.y > 0.35 then
        return hit.position.y
    end
    hit = raycast_static_down(x, ref_y + 200, z, 400)
    if hit and hit.normal.y > 0.35 then
        return hit.position.y
    end
    return nil
end

local function ray_clear_static(from, to, end_margin)
    local delta = to - from
    local dist = delta:length()
    if dist <= 0.1 then
        return true, nil
    end
    local hit = fox.physics.raycast(from, delta / dist, dist)
    if hit and not hit.dynamic and hit.distance < dist - end_margin then
        return false, hit
    end
    return true, nil
end

-- Checks both directions against static geometry:
-- 1) car roof -> camera catches single-sided hills/ground if the camera were
--    behind or below terrain.
-- 2) camera -> car mid-height catches low barriers facing the camera.
local function has_clear_sight(cam_pos, car_pos)
    if not ray_clear_static(car_pos + vec3(0, 1.8, 0), cam_pos, 0.5) then
        return false
    end
    return (ray_clear_static(cam_pos, car_pos + vec3(0, 0.9, 0), 2.5))
end

local function collect_rival_cars(owner, car_pos, max_range)
    local spawns = fox.world.actors("Assets/Scripts/Actors/CarSpawn.lua")
    local rivals = {}
    for _, actor in ipairs(spawns) do
        if actor ~= owner and actor.car and actor.car.ready then
            local pos = actor.car.position
            if (pos - car_pos):length() < max_range then
                rivals[#rivals + 1] = pos
            end
        end
    end
    return rivals
end

local function build_trackside_candidate(base_pt, min_ref_y, elev)
    local ground_y = sample_ground(base_pt.x, base_pt.z, base_pt.y)
    local floor_y = ground_y and math.max(ground_y, min_ref_y) or min_ref_y
    return vec3(base_pt.x, floor_y + elev, base_pt.z)
end

local function find_trackside_spot(car_position, car_forward, spec, side_sign)
    if sector4.track.available then
        local len = sector4.track.length
        local proj = sector4.track.project(car_position)
        local attempts = {
            { ahead = spec.ahead,        side = side_sign,  elev = spec.height },
            { ahead = spec.ahead,        side = -side_sign, elev = spec.height },
            { ahead = spec.ahead,        side = side_sign,  elev = spec.height + 5.0 },
            { ahead = spec.ahead,        side = -side_sign, elev = spec.height + 5.0 },
            { ahead = spec.ahead * 0.6,  side = side_sign,  elev = spec.height + 2.0 },
            { ahead = spec.ahead * 0.6,  side = -side_sign, elev = spec.height + 2.0 },
            { ahead = spec.ahead * 0.35, side = side_sign,  elev = spec.height + 4.0 },
            { ahead = spec.ahead * 0.35, side = -side_sign, elev = spec.height + 4.0 },
        }
        local first_visible = nil
        for _, c in ipairs(attempts) do
            local s = (proj.s + c.ahead) % len
            local edges = sector4.track.edges(s)
            local lat = CarCameraMath.trackside_lateral(edges, c.side, 4.0)
            local base = sector4.track.point(s, lat)
            local spot = build_trackside_candidate(base, base.y, c.elev)
            if has_clear_sight(spot, car_position) then
                if not first_visible then
                    first_visible = spot
                end
                local approach = sector4.track.point((s - 35) % len, 0)
                local pass = sector4.track.point(s, 0)
                if has_clear_sight(spot, approach) and has_clear_sight(spot, pass) then
                    return spot
                end
            end
        end
        if first_visible then
            return first_visible
        end
        -- Last-resort elevated spot near the track so it stays above ground and visible.
        local s = (proj.s + 25) % len
        local edges = sector4.track.edges(s)
        local lat = CarCameraMath.trackside_lateral(edges, side_sign, 4.0)
        local base = sector4.track.point(s, lat)
        for _, elev in ipairs({ 6, 12, 18, 26 }) do
            local spot = build_trackside_candidate(base, base.y, elev)
            if has_clear_sight(spot, car_position) then
                return spot
            end
        end
        return build_trackside_candidate(base, math.max(base.y, car_position.y), 12)
    end

    -- Fallback for scenes without sector4.track.
    local attempts = {
        { ahead = spec.ahead,        side = spec.side * side_sign,  elev = spec.height },
        { ahead = spec.ahead,        side = -spec.side * side_sign, elev = spec.height },
        { ahead = spec.ahead,        side = spec.side * side_sign,  elev = spec.height + 6.0 },
        { ahead = spec.ahead * 0.55, side = spec.side * side_sign,  elev = spec.height + 2.0 },
        { ahead = spec.ahead * 0.55, side = -spec.side * side_sign, elev = spec.height + 2.0 },
    }
    for _, c in ipairs(attempts) do
        local raw = CarCameraMath.trackside_spot(car_position, car_forward, c)
        local ground_y = sample_ground(raw.x, raw.z, car_position.y)
        local base_y = ground_y or car_position.y
        local spot = vec3(raw.x, base_y + c.elev, raw.z)
        if has_clear_sight(spot, car_position) then
            return spot
        end
    end
    local raw = CarCameraMath.trackside_spot(car_position, car_forward, { ahead = 25, side = spec.side * side_sign })
    local ground_y = sample_ground(raw.x, raw.z, car_position.y)
    return vec3(raw.x, math.max(ground_y or car_position.y, car_position.y) + 8.0, raw.z)
end

-- Camera state & public API -------------------------------------------------

function CarCamera.new()
    local self = setmetatable({}, CarCamera)
    self.mode = 1
    self.orbit_yaw = 0
    self.trackside_side = 1
    self.base_fov = nil
    self.mounts = {}
    self:reset()
    return self
end

function CarCamera:reset()
    self.camera_spot = nil
    self.camera_dir = nil
    self.camera_up = nil
    self.camera_pitch = nil
    self.camera_fov = nil
    self.camera_fov_vel = 0
    self.camera_occluded_time = 0
    self.drone_ready = false
    self.drone_dir = nil
    self.drone_dir_vel = vec3(0, 0, 0)
    self.drone_pitch = 0
    self.drone_pitch_vel = 0
    self.drone_side = self.drone_side or 1
    self.drone_side_target = self.drone_side_target or 1
    self.drone_side_vel = 0
    self.drone_side_hold = 0
    self.drone_dist = nil
    self.drone_dist_vel = 0
    self.drone_height = nil
    self.drone_height_vel = 0
    self.drone_side_mag = nil
    self.drone_side_mag_vel = 0
    self.drone_focus_off = nil
    self.drone_focus_vel = vec3(0, 0, 0)
    self.drone_arm = 1.0
    self.drone_lift = 0.0
    self.drone_ground_floor = nil
end

function CarCamera:label()
    return k_cameraModes[self.mode].label
end

-- Switches to the next usable camera mode (a vehicle definition may omit the
-- driver or bumper mount).
function CarCamera:cycle(car)
    local mode = CarCameraMath.next_camera_mode(self.mode, #k_cameraModes, function(index)
        local mount = k_cameraModes[index].mount
        if not mount then
            return true
        end
        if self.mounts[mount] == nil then
            self.mounts[mount] = (pcall(car.camera_mount, car, mount))
        end
        return self.mounts[mount]
    end)
    self.mode = mode
    self:reset()
    fox.camera.fov = k_cameraModes[mode].fov or self.base_fov or fox.camera.fov
end

function CarCamera:update(dt, car, owner, chase)
    if not self.base_fov then
        self.base_fov = fox.camera.fov
    end
    local mode = k_cameraModes[self.mode]
    car.listener_view = mode.listener
    if mode.mount then
        self:update_mounted(dt, car, mode)
    elseif mode.spot then
        self:update_trackside(dt, car, mode.spot)
    elseif mode.drone then
        self:update_drone(dt, car, owner, mode.drone)
    else
        self:update_chase(dt, car, chase)
    end
end

-- The right stick's direction picks the viewing direction around the car
-- (right = right side, down = behind); released, the view returns forward.
function CarCamera:update_orbit(dt, rate)
    local x, y = fox.input.action_vector("drive_orbit")
    local target = 0
    if x * x + y * y > 0.25 * 0.25 then
        target = math.deg(math.atan(x, y))
    end
    local delta = (target - self.orbit_yaw + 180) % 360 - 180 -- shortest way round
    self.orbit_yaw = (self.orbit_yaw + delta * (1 - math.exp(-dt * rate)) + 180) % 360 - 180
end

-- Bumper and driver cameras ride the chassis and pitch and roll with it; both
-- hear the car's inside sounds (listener_view).
function CarCamera:update_mounted(dt, car, mode)
    local position, forward, up, fov = car:camera_mount(mode.mount)
    fox.camera.fov = fov or mode.fov
    -- First frame of the view (or after a mode switch) starts on the chassis up.
    self.camera_up = self.camera_up and CarCameraMath.smooth_up(self.camera_up, up, dt) or up
    fox.camera.position = position
    fox.camera.look_at(position + forward * 20, self.camera_up)
end

-- Fixed track-side camera: stands safely above ground with clear sight along
-- the track, zooms gently to keep the car framed, and holds the shot until the
-- car is far away or stays occluded behind scenery.
function CarCamera:update_trackside(dt, car, spec)
    local car_position = car.position
    local spot = self.camera_spot
    local occluded = false
    if spot then
        if not has_clear_sight(spot, car_position) then
            self.camera_occluded_time = self.camera_occluded_time + dt
            occluded = self.camera_occluded_time >= k_occludedCutDelay
        else
            self.camera_occluded_time = 0
        end
    end
    local need_new = not spot or occluded
        or CarCameraMath.trackside_expired(spot, car_position, car.forward, spec)
    if need_new then
        self.trackside_side = -self.trackside_side
        spot = find_trackside_spot(car_position, car.forward, spec, self.trackside_side)
        self.camera_spot = spot
        self.camera_occluded_time = 0
        self.camera_fov = nil
        self.camera_fov_vel = 0
    end
    local dist = (spot - car_position):length()
    local target_fov = CarCameraMath.trackside_fov(dist, spec)
    if not self.camera_fov then
        self.camera_fov = target_fov
    else
        self.camera_fov, self.camera_fov_vel =
            CarCameraMath.smooth_damp(self.camera_fov, target_fov, self.camera_fov_vel, k_tracksideFovTime, dt)
    end
    fox.camera.fov = self.camera_fov
    fox.camera.position = spot
    fox.camera.look_at(car_position + vec3(0, 0.7, 0))
end

-- Close-up action drone camera: tracks in car-relative coordinates with
-- critically-damped smoothing so turns, corner side-sweeps, and multi-car
-- overtake framing glide smoothly without speed lag or pack-switching pops.
function CarCamera:update_drone(dt, car, owner, spec)
    self:update_orbit(dt, 8)
    local car_pos = car.position
    local car_fwd = car.forward
    local view_fwd = CarCameraMath.rotate_y(car_fwd, self.orbit_yaw)

    -- Choose the outside of corners with hysteresis + hold time so esses do
    -- not make the drone ping-pong behind the car.
    self.drone_side_hold = math.max(self.drone_side_hold - dt, 0)
    if sector4.track.available and self.drone_side_hold <= 0 then
        local proj = sector4.track.project(car_pos)
        local curv = sector4.track.curvature(proj.s)
        local want = self.drone_side_target
        if curv > 0.006 then
            want = -1
        elseif curv < -0.006 then
            want = 1
        end
        if want ~= self.drone_side_target then
            self.drone_side_target = want
            self.drone_side_hold = k_droneSideHold
        end
    end

    local rivals = collect_rival_cars(owner, car_pos, spec.rival_range)
    local rival_rel, blend, separation = CarCameraMath.blend_rivals(car_pos, rivals, spec)
    local focus_off, target_dist, target_side_mag, target_height, target_fov =
        CarCameraMath.drone_framing_offset(car_fwd, rival_rel, blend, separation, spec)

    local target_pitch = car.pitch
    if not self.drone_ready then
        self.drone_ready = true
        self.drone_dir = view_fwd
        self.drone_pitch = target_pitch
        self.drone_side = self.drone_side_target
        self.drone_dist = target_dist
        self.drone_height = target_height
        self.drone_side_mag = target_side_mag
        self.drone_focus_off = focus_off
        self.camera_fov = target_fov
    else
        local dir, dir_vel = CarCameraMath.smooth_damp_vec3(self.drone_dir, view_fwd, self.drone_dir_vel, k_droneDirTime, dt)
        local dir_len = dir:length()
        self.drone_dir = dir_len > 1e-4 and (dir / dir_len) or view_fwd
        self.drone_dir_vel = dir_vel
        self.drone_pitch, self.drone_pitch_vel =
            CarCameraMath.smooth_damp(self.drone_pitch, target_pitch, self.drone_pitch_vel, k_dronePitchTime, dt)
        self.drone_side, self.drone_side_vel =
            CarCameraMath.smooth_damp(self.drone_side, self.drone_side_target, self.drone_side_vel, k_droneSideTime, dt)
        self.drone_dist, self.drone_dist_vel =
            CarCameraMath.smooth_damp(self.drone_dist, target_dist, self.drone_dist_vel, k_droneFrameTime, dt)
        self.drone_height, self.drone_height_vel =
            CarCameraMath.smooth_damp(self.drone_height, target_height, self.drone_height_vel, k_droneFrameTime, dt)
        self.drone_side_mag, self.drone_side_mag_vel =
            CarCameraMath.smooth_damp(self.drone_side_mag, target_side_mag, self.drone_side_mag_vel, k_droneFrameTime, dt)
        self.drone_focus_off, self.drone_focus_vel =
            CarCameraMath.smooth_damp_vec3(self.drone_focus_off, focus_off, self.drone_focus_vel, k_droneFocusTime, dt)
        self.camera_fov, self.camera_fov_vel =
            CarCameraMath.smooth_damp(self.camera_fov, target_fov, self.camera_fov_vel, k_droneFovTime, dt)
    end

    local fwd, up = CarCameraMath.slope_frame(self.drone_dir, self.drone_pitch)
    local right = CarCameraMath.rotate_y(self.drone_dir, 90)
    local base_pos = car_pos - fwd * self.drone_dist
        + right * (self.drone_side_mag * self.drone_side)
        + up * (self.drone_height + self.drone_lift)

    -- Fast-in, slow-out spring arm against static walls/hills (no popping).
    local car_above = car_pos + vec3(0, 1.8, 0)
    local full_delta = base_pos - car_above
    local full_dist = full_delta:length()
    local target_arm = 1.0
    local blocked_wall, hit_wall = ray_clear_static(car_above, base_pos, 0.5)
    if not blocked_wall and hit_wall and full_dist > 1e-3 then
        target_arm = math.max(2.2, hit_wall.distance - 0.6) / full_dist
    end
    local arm_rate = target_arm < self.drone_arm and k_droneArmInRate or k_droneArmOutRate
    self.drone_arm = self.drone_arm + (target_arm - self.drone_arm) * (1 - math.exp(-dt * arm_rate))
    local pos = car_above + full_delta * self.drone_arm

    -- Smoothly lift over low barriers instead of snapping +2 m in a single frame.
    local want_lift = ray_clear_static(pos, car_pos + vec3(0, 0.9, 0), 2.5) and 0.0 or 2.0
    local lift_rate = want_lift > self.drone_lift and k_droneLiftUpRate or k_droneLiftDnRate
    self.drone_lift = self.drone_lift + (want_lift - self.drone_lift) * (1 - math.exp(-dt * lift_rate))

    -- Keep safely above static ground; rise immediately if below, ease back down gently.
    local ground_y = sample_ground(pos.x, pos.z, car_pos.y)
    local min_y = (ground_y or car_pos.y) + spec.min_ground
    if not self.drone_ground_floor or min_y >= self.drone_ground_floor then
        self.drone_ground_floor = min_y
    else
        self.drone_ground_floor = self.drone_ground_floor
            + (min_y - self.drone_ground_floor) * (1 - math.exp(-dt * k_droneFloorDnRate))
    end
    if pos.y < self.drone_ground_floor then
        pos = vec3(pos.x, self.drone_ground_floor, pos.z)
    end

    fox.camera.fov = self.camera_fov
    fox.camera.position = pos
    fox.camera.look_at(car_pos + self.drone_focus_off)
end

function CarCamera:update_chase(dt, car, chase)
    self:update_orbit(dt, 10)
    local view = CarCameraMath.rotate_y(car.forward, self.orbit_yaw)

    -- Only the viewing direction is smoothed (so turns swing the camera in
    -- gently); distance to the car is fixed, so acceleration never pulls the
    -- camera back.
    if not self.camera_dir then
        self.camera_dir = view
    else
        local blend = 1 - math.exp(-dt * k_cameraStiffness)
        self.camera_dir = (self.camera_dir + (view - self.camera_dir) * blend):normalized()
    end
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
    local forward, up = CarCameraMath.slope_frame(self.camera_dir, self.camera_pitch)

    fox.camera.position = car_position - forward * chase.distance + up * chase.height
    -- Aim past the car so the road ahead stays in view over the wing.
    fox.camera.look_at(car_position + forward * chase.look_ahead + up * 0.8)
end

return CarCamera
