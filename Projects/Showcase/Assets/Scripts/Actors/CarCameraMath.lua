-- Pure camera math, smoothing and framing helpers used by Actors/CarCamera.lua.
-- No scene or input access so Actors/CarCameraMath_test.lua can cover them directly.

local CarCameraMath = {}

local k_headStiffness = 14.0 -- 1/s: how fast an onboard view follows the chassis roll

-- Rotates a ground-plane direction by yaw in degrees (positive turns +Z to +X).
function CarCameraMath.rotate_y(direction, yaw)
    local a = math.rad(yaw)
    local c, s = math.cos(a), math.sin(a)
    return vec3(direction.x * c + direction.z * s, 0, -direction.x * s + direction.z * c)
end

-- Next entry after `current` (wrapping) for which usable(index) is true;
-- `current` itself when none is.
function CarCameraMath.next_camera_mode(current, count, usable)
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
function CarCameraMath.trackside_spot(car_position, car_forward, spec)
    local right = CarCameraMath.rotate_y(car_forward, 90)
    return car_position + car_forward * spec.ahead + right * spec.side
end

-- The car is far away, or well past the camera along its heading.
function CarCameraMath.trackside_expired(spot, car_position, car_forward, spec)
    local offset = spot - car_position
    return offset:dot(car_forward) < -spec.pass or offset:length() > spec.max
end

-- Safe lateral offset beside the track from fox.track.edges(s): sits just off
-- the legal edge, stays inside the drivable corridor and in front of walls.
function CarCameraMath.trackside_lateral(edges, side_sign, margin)
    local right = side_sign >= 0
    local legal, drivable, wall
    if right then
        legal, drivable, wall = edges.legal_right, edges.drivable_right, edges.wall_right
    else
        legal, drivable, wall = edges.legal_left, edges.drivable_left, edges.wall_left
    end
    local ideal = legal + (margin or 4.0)
    local wall_limit = wall and math.max(wall - 1.5, 0) or nil
    local outer_limit = drivable + 2.0
    if wall_limit then
        outer_limit = math.min(outer_limit, wall_limit)
    end
    local min_dist = legal + 1.5
    if wall_limit then
        min_dist = math.min(min_dist, wall_limit)
    end
    local dist = math.max(min_dist, math.min(ideal, outer_limit))
    return (right and 1 or -1) * math.max(dist, 0)
end

-- Telephoto FOV for a fixed track-side camera at `distance` m from the car,
-- clamped to [spec.min_fov, spec.max_fov].
function CarCameraMath.trackside_fov(distance, spec)
    local d = math.max(distance, 1.0)
    local target_height = 10.0 + d * 0.22
    local fov = math.deg(2 * math.atan(target_height / (2 * d)))
    return math.max(spec.min_fov, math.min(spec.max_fov, fov))
end

-- Critically-damped scalar smoothing (no overshoot, smooth start and stop).
function CarCameraMath.smooth_damp(current, target, velocity, smooth_time, dt)
    if smooth_time <= 1e-4 or dt <= 0 then
        return target, 0
    end
    local omega = 2.0 / smooth_time
    local x = omega * dt
    local decay = 1.0 / (1.0 + x + 0.48 * x * x + 0.235 * x * x * x)
    local change = current - target
    local temp = (velocity + omega * change) * dt
    local next_vel = (velocity - omega * temp) * decay
    local next_val = target + (change + temp) * decay
    return next_val, next_vel
end

-- Critically-damped vec3 smoothing (independent per component).
function CarCameraMath.smooth_damp_vec3(current, target, velocity, smooth_time, dt)
    local x, vx = CarCameraMath.smooth_damp(current.x, target.x, velocity.x, smooth_time, dt)
    local y, vy = CarCameraMath.smooth_damp(current.y, target.y, velocity.y, smooth_time, dt)
    local z, vz = CarCameraMath.smooth_damp(current.z, target.z, velocity.z, smooth_time, dt)
    return vec3(x, y, z), vec3(vx, vy, vz)
end

-- Smoothly blends all nearby rivals within spec.rival_range so the drone never
-- snaps when two cars trade the closest spot in a pack.
-- Returns weighted relative offset (vec3), blend (0..1), separation (m).
function CarCameraMath.blend_rivals(car_pos, rival_positions, spec)
    local total_w = 0
    local sum_rel = vec3(0, 0, 0)
    local weighted_sep = 0
    local max_w = 0
    local span = math.max(spec.rival_range - spec.rival_full, 1e-3)
    for _, rpos in ipairs(rival_positions) do
        local rel = rpos - car_pos
        local dist = rel:length()
        if dist < spec.rival_range and dist > 0.1 then
            local t = math.max(0, math.min(1, (spec.rival_range - dist) / span))
            local w = t * t * (3 - 2 * t)
            total_w = total_w + w
            sum_rel = sum_rel + rel * w
            weighted_sep = weighted_sep + dist * w
            if w > max_w then
                max_w = w
            end
        end
    end
    if total_w <= 1e-5 then
        return vec3(0, 0, 0), 0, 0
    end
    return sum_rel / total_w, max_w, weighted_sep / total_w
end

-- Car-relative framing parameters for the drone camera from a blended rival
-- offset. Returns focus_offset (from car_pos), distance, side, height, fov.
function CarCameraMath.drone_framing_offset(car_forward, rival_rel, blend, separation, spec)
    local mid_off = rival_rel * (0.42 * blend)
    local look_ahead = spec.look_ahead * (1 - 0.5 * blend)
    local focus_offset = mid_off + car_forward * look_ahead + vec3(0, 0.7, 0)
    local distance = spec.distance + math.min(separation * 0.45, 5.5) * blend
    local side = spec.side + 1.0 * blend
    local height = spec.height + 1.2 * blend
    local fov = spec.fov + (spec.fov_max - spec.fov) * blend
    return focus_offset, distance, side, height, fov
end

-- Onboard views tilt with the chassis (banking, body roll, kerbs) like a
-- driver's head does, a little damped so suspension chatter does not shake
-- the horizon. Moves `current` towards `target` (unit up vectors).
function CarCameraMath.smooth_up(current, target, dt)
    local blend = 1 - math.exp(-dt * k_headStiffness)
    return (current + (target - current) * blend):normalized()
end

-- Tilts a chassis view about the chassis right axis: negative degrees look
-- down. Returns the new forward and up.
function CarCameraMath.pitch_view(forward, up, degrees)
    local c, s = math.cos(math.rad(degrees)), math.sin(math.rad(degrees))
    return (forward * c + up * s):normalized(), (up * c - forward * s):normalized()
end

-- Forward and up of a view along the ground direction `dir` on a slope of
-- `pitch` degrees (positive uphill).
function CarCameraMath.slope_frame(dir, pitch)
    local c, s = math.cos(math.rad(pitch)), math.sin(math.rad(pitch))
    return dir * c + vec3(0, s, 0), vec3(0, c, 0) - dir * s
end

return CarCameraMath
