local CarCameraMath = require("Actors.CarCameraMath")

local test = fox.test
local EPS = 1e-6

test.case("rotate_y turns +Z towards +X", function()
    local right = CarCameraMath.rotate_y(vec3(0, 0, 1), 90)
    test.expect_near(right.x, 1, EPS)
    test.expect_near(right.z, 0, EPS)
    local back = CarCameraMath.rotate_y(vec3(0, 0, 1), 180)
    test.expect_near(back.z, -1, EPS)
end)

test.case("rotate_y keeps the heading on the ground plane", function()
    local turned = CarCameraMath.rotate_y(vec3(1, 0, 0), 37)
    test.expect_near(turned.y, 0, EPS)
    test.expect_near(turned:length(), 1, EPS)
end)

test.case("next_camera_mode wraps and skips unusable modes", function()
    local all = function() return true end
    test.expect_eq(CarCameraMath.next_camera_mode(1, 5, all), 2)
    test.expect_eq(CarCameraMath.next_camera_mode(5, 5, all), 1)
    local no_mounts = function(index) return index ~= 2 and index ~= 3 end
    test.expect_eq(CarCameraMath.next_camera_mode(1, 5, no_mounts), 4)
    test.expect_eq(CarCameraMath.next_camera_mode(5, 5, no_mounts), 1)
    test.expect_eq(CarCameraMath.next_camera_mode(3, 5, function() return false end), 3)
end)

test.case("trackside_spot stands ahead of the car on its right", function()
    local spec = { ahead = 90, side = 12 }
    local spot = CarCameraMath.trackside_spot(vec3(10, 2, 20), vec3(0, 0, 1), spec)
    test.expect_near(spot.x, 22, EPS)
    test.expect_near(spot.y, 2, EPS)
    test.expect_near(spot.z, 110, EPS)
    local east = CarCameraMath.trackside_spot(vec3(0, 0, 0), vec3(1, 0, 0), spec)
    test.expect_near(east.x, 90, EPS)
    test.expect_near(east.z, -12, EPS)
end)

test.case("trackside_expired once the car is past or far away", function()
    local spec = { pass = 45, max = 260 }
    local car, forward = vec3(0, 0, 0), vec3(0, 0, 1)
    test.expect(not CarCameraMath.trackside_expired(vec3(10, 0, 90), car, forward, spec))
    test.expect(not CarCameraMath.trackside_expired(vec3(10, 0, -44), car, forward, spec))
    test.expect(CarCameraMath.trackside_expired(vec3(10, 0, -46), car, forward, spec))
    test.expect(CarCameraMath.trackside_expired(vec3(0, 0, 261), car, forward, spec))
end)

test.case("trackside_lateral stays beside the legal edge and in front of walls", function()
    local edges = { legal_left = 6, legal_right = 6, drivable_left = 14, drivable_right = 14,
                    wall_left = 9, wall_right = nil }
    test.expect_near(CarCameraMath.trackside_lateral(edges, 1, 4), 10, EPS)
    test.expect_near(CarCameraMath.trackside_lateral(edges, -1, 4), -7.5, EPS)
    local tight_wall = { legal_left = 6, legal_right = 6, drivable_left = 8, drivable_right = 8,
                         wall_left = nil, wall_right = 6.5 }
    test.expect_near(CarCameraMath.trackside_lateral(tight_wall, 1, 4), 5.0, EPS)
end)

test.case("trackside_fov zooms in with distance and clamps to lens limits", function()
    local spec = { min_fov = 14, max_fov = 44 }
    local close_fov = CarCameraMath.trackside_fov(5, spec)
    local mid_fov = CarCameraMath.trackside_fov(50, spec)
    local far_fov = CarCameraMath.trackside_fov(400, spec)
    test.expect_near(close_fov, 44, EPS)
    test.expect(mid_fov < close_fov and mid_fov > far_fov)
    test.expect_near(far_fov, 14, EPS)
end)

test.case("drone_framing_offset widens and shifts aim when a rival is nearby", function()
    local spec = { distance = 6.8, side = 3.2, height = 2.6, look_ahead = 2.0,
                   rival_range = 26, rival_full = 12, fov = 52, fov_max = 60 }
    local solo_rel, solo_b, solo_sep = CarCameraMath.blend_rivals(vec3(0, 0, 0), { vec3(40, 0, 0) }, spec)
    local solo_focus, solo_d, solo_s, solo_h, solo_fov =
        CarCameraMath.drone_framing_offset(vec3(0, 0, 1), solo_rel, solo_b, solo_sep, spec)
    test.expect_near(solo_b, 0, EPS)
    test.expect_near(solo_focus.x, 0, EPS)
    test.expect_near(solo_d, 6.8, EPS)
    test.expect_near(solo_fov, 52, EPS)

    local battle_rel, battle_b, battle_sep = CarCameraMath.blend_rivals(vec3(0, 0, 0), { vec3(6, 0, 0) }, spec)
    local battle_focus, battle_d, battle_s, battle_h, battle_fov =
        CarCameraMath.drone_framing_offset(vec3(0, 0, 1), battle_rel, battle_b, battle_sep, spec)
    test.expect_near(battle_b, 1, EPS)
    test.expect(battle_focus.x > 2.0 and battle_focus.x < 3.0)
    test.expect(battle_d > solo_d)
    test.expect(battle_s > solo_s)
    test.expect(battle_h > solo_h)
    test.expect_near(battle_fov, 60, EPS)
end)

test.case("smooth_damp converges without overshooting", function()
    local val, vel = 0, 0
    for _ = 1, 180 do
        val, vel = CarCameraMath.smooth_damp(val, 10, vel, 0.5, 1 / 60)
        test.expect(val <= 10.001)
    end
    test.expect_near(val, 10, 1e-2)
    local v, vv = CarCameraMath.smooth_damp_vec3(vec3(0, 0, 0), vec3(3, -4, 5), vec3(0, 0, 0), 0.3, 1 / 60)
    test.expect(v.x > 0 and v.y < 0 and v.z > 0)
    test.expect(vv.x > 0 and vv.y < 0 and vv.z > 0)
end)

test.case("blend_rivals smoothly combines multiple nearby cars", function()
    local spec = { rival_range = 26, rival_full = 12 }
    local rel, blend, sep = CarCameraMath.blend_rivals(vec3(0, 0, 0), { vec3(-8, 0, 0), vec3(8, 0, 0) }, spec)
    test.expect_near(rel.x, 0, EPS)
    test.expect_near(blend, 1, EPS)
    test.expect_near(sep, 8, EPS)
    local far_rel, far_blend = CarCameraMath.blend_rivals(vec3(0, 0, 0), { vec3(30, 0, 0) }, spec)
    test.expect_near(far_rel:length(), 0, EPS)
    test.expect_near(far_blend, 0, EPS)
    -- Barely inside range should barely shift the blend.
    local edge_rel, edge_blend = CarCameraMath.blend_rivals(vec3(0, 0, 0), { vec3(25.5, 0, 0) }, spec)
    test.expect(edge_blend > 0 and edge_blend < 0.01)
    test.expect_near(edge_rel.x, 25.5, EPS)
end)

test.case("smooth_up follows a banked chassis without overshooting and stays unit length", function()
    local level = vec3(0, 1, 0)
    local banked = vec3(math.sin(math.rad(20)), math.cos(math.rad(20)), 0)
    local up = CarCameraMath.smooth_up(level, banked, 1 / 60)
    test.expect(up.x > 0 and up.x < banked.x)
    test.expect_near(up:length(), 1, EPS)
    for _ = 1, 120 do
        up = CarCameraMath.smooth_up(up, banked, 1 / 60)
    end
    test.expect_near(up.x, banked.x, 1e-3)
    test.expect_near(up.y, banked.y, 1e-3)
end)

test.case("pitch_view tilts forward and up together about the chassis right axis", function()
    local forward, up = CarCameraMath.pitch_view(vec3(0, 0, 1), vec3(0, 1, 0), -5)
    test.expect_near(forward.y, -math.sin(math.rad(5)), EPS)
    test.expect_near(forward:length(), 1, EPS)
    test.expect_near(forward:dot(up), 0, EPS)
    test.expect_near(forward.x, 0, EPS)
    local same = CarCameraMath.pitch_view(vec3(0, 0, 1), vec3(0, 1, 0), 0)
    test.expect_near(same.z, 1, EPS)
end)

test.case("slope_frame tilts a level view along the slope and keeps up perpendicular", function()
    local flat_forward, flat_up = CarCameraMath.slope_frame(vec3(0, 0, 1), 0)
    test.expect_near(flat_forward.z, 1, EPS)
    test.expect_near(flat_up.y, 1, EPS)
    local forward, up = CarCameraMath.slope_frame(vec3(1, 0, 0), -10)
    test.expect_near(forward.y, -math.sin(math.rad(10)), EPS)
    test.expect_near(forward:length(), 1, EPS)
    test.expect_near(up:length(), 1, EPS)
    test.expect_near(forward:dot(up), 0, EPS)
end)
