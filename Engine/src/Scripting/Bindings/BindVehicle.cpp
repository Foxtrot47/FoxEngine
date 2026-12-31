#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>
#include <tuple>
#include <DirectXMath.h>
#include "Engine/Physics/Vehicle/VehicleDesc.h"
#include "Engine/Scene/SceneRuntime.h"
#include "Scripting/ScriptApi.h"
#include "Scripting/ScriptContext.h"
#include "Scripting/ScriptTypes.h"

using namespace DirectX;

namespace SE::Scripting {

namespace {

constexpr double k_radToDeg = 180.0 / 3.14159265358979323846;

SceneRuntime& RequireRuntime(ScriptContext& ctx, const char* api)
{
    if (!ctx.host.scene)
        Raise("%s is not available in this context (no scene runtime)", api);
    return *ctx.host.scene;
}

SceneRuntime::VehicleInstance& RequireVehicle(ScriptContext& ctx, const ScriptVehicle& handle,
                                              const char* api)
{
    SceneRuntime& scene = RequireRuntime(ctx, api);
    if (handle.generation != ctx.sceneGeneration)
        Raise("%s: this vehicle belongs to a scene that is no longer loaded", api);
    SceneRuntime::VehicleInstance* vehicle = scene.FindVehicle(handle.id);
    if (!vehicle)
    {
        const SceneRuntime::VehicleSpawnState state = scene.GetVehicleSpawnState(handle.id);
        if (state == SceneRuntime::VehicleSpawnState::Loading)
            Raise("%s: vehicle %u is still loading", api, handle.id);
        if (state == SceneRuntime::VehicleSpawnState::Failed)
            Raise("%s: vehicle %u is not available (%s)", api, handle.id,
                  scene.GetVehicleSpawnError(handle.id).c_str());
        Raise("%s: vehicle %u is not available", api, handle.id);
    }
    return *vehicle;
}

bool IsReady(ScriptContext& ctx, const ScriptVehicle& handle, const char* api)
{
    SceneRuntime& scene = RequireRuntime(ctx, api);
    if (handle.generation != ctx.sceneGeneration)
        Raise("%s: this vehicle belongs to a scene that is no longer loaded", api);
    return scene.FindVehicle(handle.id) != nullptr;
}

double ClampValue(double value, double min, double max, const char* field)
{
    if (!std::isfinite(value))
        Raise("%s must be a finite number", field);
    return std::clamp(value, min, max);
}

// Reads fox.AIDriverOptions over `profile` (unknown keys and bad values raise).
void ReadDriverOptions(const sol::object& options, DriverProfile& profile)
{
    const char* api = "fox.Vehicle.set_ai_driver";
    if (options.get_type() == sol::type::lua_nil || options.get_type() == sol::type::none)
        return;
    if (options.get_type() != sol::type::table)
        Raise("%s: options must be a table", api);
    for (const auto& [key, value] : options.as<sol::table>())
    {
        const std::string name = key.get_type() == sol::type::string ? key.as<std::string>() : std::string();
        const auto number = [&, &value = value](double low, double high) {
            if (value.get_type() != sol::type::number)
                Raise("%s: options.%s must be a number", api, name.c_str());
            return static_cast<float>(ClampValue(value.as<double>(), low, high, name.c_str()));
        };
        if (name == "line")
        {
            const std::string line = value.get_type() == sol::type::string ? value.as<std::string>() : std::string();
            if (line != "optimal" && line != "geometric" && line != "tight")
                Raise("%s: options.line must be \"optimal\", \"geometric\" or \"tight\"", api);
            profile.line = line;
        }
        else if (name == "grip")
            profile.grip = number(0.5, 1.05);
        else if (name == "braking")
            profile.braking = number(0.5, 1.0);
        else if (name == "corners")
        {
            if (value.get_type() != sol::type::table)
                Raise("%s: options.corners must be a table", api);
            for (const auto& [typeKey, share] : value.as<sol::table>())
            {
                const std::string type = typeKey.get_type() == sol::type::string ? typeKey.as<std::string>() : std::string();
                if (share.get_type() != sol::type::number)
                    Raise("%s: options.corners.%s must be a number", api, type.c_str());
                const float f = static_cast<float>(ClampValue(share.as<double>(), 0.5, 1.05, type.c_str()));
                CornerSkill& c = profile.corners;
                if (type == "hairpin") c.hairpin = f;
                else if (type == "slow") c.slow = f;
                else if (type == "medium") c.medium = f;
                else if (type == "fast") c.fast = f;
                else if (type == "chicane") c.chicane = f;
                else
                    Raise("%s: unknown corner type '%s' (hairpin, slow, medium, fast, chicane)", api, type.c_str());
            }
        }
        else if (name == "smoothness")
            profile.smoothness = number(0.0, 1.0);
        else if (name == "consistency")
            profile.consistency = number(0.0, 1.0);
        else if (name == "aggression")
            profile.aggression = number(0.0, 1.0);
        else if (name == "adherence")
            profile.adherence = number(0.0, 1.0);
        else if (name == "defence")
            profile.defence = number(0.0, 1.0);
        else if (name == "divebomb")
            profile.divebomb = number(0.0, 1.0);
        else if (name == "late_block")
            profile.lateBlock = number(0.0, 1.0);
        else if (name == "squeeze")
            profile.squeeze = number(0.0, 1.0);
        else if (name == "mistake_rate")
            profile.mistakeRate = number(0.0, 20.0);
        else if (name == "mistakes")
        {
            if (value.get_type() != sol::type::table)
                Raise("%s: options.mistakes must be a list of mistake names", api);
            profile.mistakes.fill(false);
            for (const auto& [index, kind] : value.as<sol::table>())
            {
                const std::string kindName = kind.get_type() == sol::type::string ? kind.as<std::string>() : std::string();
                const DriverMistake mistake = DriverMistakeFromName(kindName);
                if (mistake == DriverMistake::None)
                    Raise("%s: unknown mistake '%s' (early_brake, missed_apex, hesitant_exit, late_brake, wide, over_trail_brake, lift_off, power_oversteer, off_line)",
                          api, kindName.c_str());
                profile.mistakes[static_cast<size_t>(mistake)] = true;
            }
        }
        else if (name == "traction_control")
            profile.tractionControl = static_cast<int>(std::lround(number(0.0, static_cast<double>(Vehicle::k_maxTcLevel))));
        else if (name == "seed")
            profile.seed = static_cast<uint32_t>(number(0.0, 4294967295.0));
        else
            Raise("%s: unknown option '%s'", api, name.c_str());
    }
}

ScriptVec3 Forward(const TransformComponent& transform)
{
    XMFLOAT3 forward;
    XMStoreFloat3(&forward, XMVector3Normalize(transform.GetWorldMatrix().r[2]));
    forward.y = 0.0f;
    const float length = std::sqrt(forward.x * forward.x + forward.z * forward.z);
    if (length < 1e-5f)
        return { 0.0, 0.0, 1.0 };
    return { forward.x / length, 0.0, forward.z / length };
}

} // namespace

void BindVehicle(ScriptApi& api, ScriptContext& ctx)
{
    ApiDocs::Block& driverOptions = api.DocClass("fox.AIDriverOptions", "Options of fox.Vehicle.set_ai_driver.");
    driverOptions.fields = {
        { "line", "string?", "Racing line followed: \"optimal\" (default), \"geometric\" or \"tight\"." },
        { "grip", "number?", "Share of the car's measured cornering grip used, 0.5..1.05 (default 1; the lines are planned at 1)." },
        { "braking", "number?", "Share of the car's measured braking its braking points are planned with, 0.5..1 (default 1)." },
        { "corners", "fox.AIDriverCorners?", "Share of the cornering grip used per corner type (weaker corners), 0.5..1.05 each (default 1)." },
        { "smoothness", "number?", "0 aggressive (snappy steering and pedals) .. 1 smooth (slow, progressive inputs); default 0.5." },
        { "consistency", "number?", "1 (default) drives every lap the same; lower gives up a random share of grip and braking per corner and lap (about 4% at 0)." },
        { "aggression", "number?", "0 keeps following without racing, 1 takes small openings (default 0.55)." },
        { "adherence", "number?", "0..1 respect for one defensive move, no moving under braking and room alongside (default 1). Unsporting moves require high aggression and low adherence." },
        { "defence", "number?", "0 concedes, 1 covers the inside against more distant challengers (default 0.5)." },
        { "divebomb", "number?", "Willingness to dive down the inside from far back, 0..1 (default 1, gated by aggression and adherence)." },
        { "late_block", "number?", "Willingness to block late, even under braking, 0..1 (default 1, gated by aggression and adherence)." },
        { "squeeze", "number?", "Willingness to squeeze a rival off track, 0..1 (default 1, gated by aggression and adherence)." },
        { "mistake_rate", "number?", "Mistakes per lap on average at random corners, 0..20 (default 0)." },
        { "mistakes", "string[]?", "Kinds made at random when mistake_rate > 0: \"early_brake\", \"missed_apex\", \"hesitant_exit\", \"late_brake\", \"wide\", \"over_trail_brake\", \"lift_off\", \"power_oversteer\", \"off_line\" (default all)." },
        { "traction_control", "integer?", "GT3 traction control level applied to the car, 0..10 (0 off, higher = safer/slower exits; omit to keep the car's level)." },
        { "seed", "integer?", "Random sequence for consistency and mistakes (default: a fresh one per driver)." },
    };
    ApiDocs::Block& driverCorners = api.DocClass("fox.AIDriverCorners", "Share of the cornering grip an AI driver uses per corner type (fox.track corner types).");
    driverCorners.fields = {
        { "hairpin", "number?", "Over 120 degrees under 40 m radius." },
        { "slow", "number?", "Under 60 m." },
        { "medium", "number?", "Under 130 m." },
        { "fast", "number?", "130 m and over." },
        { "chicane", "number?", "Corners in a chicane, on top of their type." },
    };
    ApiDocs::Block& vehicleInfo = api.DocClass("fox.VehicleInfo", "Facts of a vehicle definition.");
    vehicleInfo.fields = {
        { "name", "string", "The definition's name." },
        { "mass", "number", "kg." },
        { "power", "number", "Peak engine power in W." },
        { "limiter_rpm", "number", "Rev limiter." },
        { "gear_count", "integer", "Forward gears." },
        { "drive", "\"front\"|\"rear\"|\"all\"", "Driven axles." },
    };
    ApiDocs::Block& driverState = api.DocClass("fox.AIDriverState", "What an AI driver is doing.");
    driverState.fields = {
        { "status", "string", "\"waiting\" (for the car's racing lines, on the brakes), \"driving\", \"recovering\" (spun or facing the wrong way: stopping, then turning back toward its line) or \"stuck\" (stopped or on its side for too long: out, no recovery)." },
        { "s", "number", "Metres along the track from the start/finish line." },
        { "lateral", "number", "Metres right of the centreline." },
        { "line_error", "number", "Metres right of its racing line." },
        { "target_speed", "number", "m/s it aims for." },
        { "laps", "integer", "Timed laps completed (the first crossing of the start line starts timing)." },
        { "lap_time", "number", "Seconds into the current timed lap (0 before timing starts)." },
        { "last_lap", "number", "Seconds of the last timed lap (0 before one)." },
        { "best_lap", "number", "Seconds of the best timed lap (0 before one)." },
        { "mistake", "string?", "Mistake queued or under way (\"early_brake\", \"missed_apex\", \"hesitant_exit\", \"late_brake\", \"wide\", \"over_trail_brake\", \"lift_off\", \"power_oversteer\", \"off_line\"), nil without one." },
        { "mistake_corner", "integer", "Number of the corner it is planned at (0 until one is chosen)." },
        { "mistakes", "integer", "Mistakes made so far." },
        { "recovery", "string?", "While recovering: \"stopping\" (both feet in), \"forward\" (turning toward its line) or \"reverse\" (backing up); nil otherwise." },
        { "traffic", "string", "What other cars make it do: \"clear\", \"following\" (speed held behind a car in its path), \"passing\" (going round a much slower or stopped car), \"alongside\" (keeping to its side of a car beside it) or \"yielding\" (off the track, waiting for cars to go by)." },
        { "gap", "number?", "Metres of clear road to the car ahead in its path, nil without one." },
        { "move", "string", "Tactic: none, follow, attack, inside, outside, cutback, divebomb, cover, late_block or concede." },
        { "move_corner", "integer", "Corner being contested, 0 without one." },
        { "chance", "number", "Current overtaking opportunity 0..1, not a random roll." },
        { "lane", "number?", "Requested lateral at the steering aim point, before traffic avoidance, metres right of centre." },
        { "brake_offset", "number", "Tactical braking shift in metres, positive later." },
        { "squeezing", "boolean", "Trying to deny an overlapping car racing room." },
        { "line", "string", "Racing line followed: its own (\"optimal\", ...), a side-by-side lane (\"lane2_1\": lane 1 of 2, 0 = leftmost) or a corner's cover (\"cover3\")." },
        { "side_by_side", "integer", "Cars running side by side with it, itself included (2 or 3), 0 when none." },
        { "lane_index", "integer?", "Its lane among them (0 = leftmost), nil when not side by side." },
        { "pass_lead", "number", "Metres it is predicted to lead the car it attacks by at the corner's exit (+ ahead), 0 when not attacking." },
    };

    ApiDocs::Block& telemetry = api.DocClass("fox.VehicleTelemetry", "Physics state of a car (fox.Vehicle:telemetry).");
    telemetry.fields = {
        { "speed", "number", "m/s, signed." },
        { "rpm", "number", "" },
        { "gear", "integer", "-1 reverse, 0 neutral, 1.. forward." },
        { "throttle_input", "number", "Pedal as driven, 0..1 (the player's or the AI driver's)." },
        { "brake_input", "number", "0..1" },
        { "steer_input", "number", "-1..1, right positive." },
        { "handbrake_input", "number", "0..1" },
        { "throttle", "number", "Effective throttle after limiter and traction control." },
        { "clutch", "number", "Engagement 0..1." },
        { "tc_active", "boolean", "" },
        { "abs_active", "boolean", "" },
        { "accel_lateral", "number", "m/s^2, right positive." },
        { "accel_vertical", "number", "m/s^2" },
        { "accel_longitudinal", "number", "m/s^2, forward positive." },
        { "downforce_front", "number", "N" },
        { "downforce_rear", "number", "N" },
        { "drag", "number", "N" },
        { "ride_height_front", "number", "m" },
        { "ride_height_rear", "number", "m" },
        { "wake", "number", "Slipstream strength 0..1." },
        { "wheels", "fox.WheelTelemetry[]", "Front left, front right, rear left, rear right." },
    };
    ApiDocs::Block& wheelTelemetry = api.DocClass("fox.WheelTelemetry", "One wheel of fox.VehicleTelemetry.");
    wheelTelemetry.fields = {
        { "contact", "boolean", "Touching the ground." },
        { "load", "number", "N" },
        { "compression", "number", "Suspension travel from full droop, m." },
        { "slip_ratio", "number", "Negative under braking, positive under power." },
        { "slip_angle", "number", "Degrees." },
        { "longitudinal_force", "number", "N" },
        { "lateral_force", "number", "N" },
        { "available_force", "number", "Peak lateral force at the present load, N." },
        { "angular_velocity", "number", "rad/s" },
        { "steer_angle", "number", "Degrees." },
        { "slide_speed", "number", "Speed of the tread over the road, m/s." },
        { "grip", "number", "Surface grip under the tread (1 = dry asphalt)." },
    };

    api.Class<ScriptVehicle>("Vehicle",
        "A wheeled vehicle spawned at runtime (meshes load asynchronously; `ready`\n"
        "turns true once it can be driven). Vehicles are not saved with the level\n"
        "and are removed by the next scene load.",
        sol::no_constructor)
        .ReadOnly("ready", "boolean", "True once the meshes are loaded and the chassis exists.",
            [&ctx](const ScriptVehicle& self) {
                return IsReady(ctx, self, "fox.Vehicle.ready");
            })
        .ReadOnly("error", "string?", "Why the car will never be ready (a mesh that does not load), else nil.",
            [&ctx](const ScriptVehicle& self) -> sol::optional<std::string> {
                SceneRuntime& scene = RequireRuntime(ctx, "fox.Vehicle.error");
                if (self.generation != ctx.sceneGeneration ||
                    scene.GetVehicleSpawnState(self.id) != SceneRuntime::VehicleSpawnState::Failed)
                    return sol::nullopt;
                return scene.GetVehicleSpawnError(self.id);
            })
        .ReadOnly("position", "fox.Vec3", "Chassis origin in world space.",
            [&ctx](const ScriptVehicle& self) {
                const auto& vehicle = RequireVehicle(ctx, self, "fox.Vehicle.position");
                XMFLOAT3 position;
                XMStoreFloat3(&position, vehicle.transform->GetWorldMatrix().r[3]);
                return FromFloat3(position);
            })
        .ReadOnly("forward", "fox.Vec3", "Unit forward direction on the ground plane.",
            [&ctx](const ScriptVehicle& self) {
                return Forward(*RequireVehicle(ctx, self, "fox.Vehicle.forward").transform);
            })
        .ReadOnly("yaw", "number", "Heading in degrees (yaw turns +Z toward +X).",
            [&ctx](const ScriptVehicle& self) {
                const ScriptVec3 forward = Forward(*RequireVehicle(ctx, self, "fox.Vehicle.yaw").transform);
                return std::atan2(forward.x, forward.z) * k_radToDeg;
            })
        .ReadOnly("pitch", "number", "Chassis pitch in degrees, positive nose up (the slope under the car, plus suspension dive and squat).",
            [&ctx](const ScriptVehicle& self) {
                XMFLOAT3 forward;
                XMStoreFloat3(&forward, XMVector3Normalize(
                    RequireVehicle(ctx, self, "fox.Vehicle.pitch").transform->GetWorldMatrix().r[2]));
                return std::asin(std::clamp(static_cast<double>(forward.y), -1.0, 1.0)) * k_radToDeg;
            })
        .ReadOnly("speed", "number", "Signed speed along the chassis forward axis, m/s.",
            [&ctx](const ScriptVehicle& self) {
                return static_cast<double>(RequireVehicle(ctx, self, "fox.Vehicle.speed")
                                               .vehicle->GetTelemetry().speed);
            })
        .ReadOnly("name", "string", "The definition's name (\"Porsche 911 GT3 R\").",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.name").vehicle->GetDesc().name;
            })
        .Method("telemetry", "(into?: fox.VehicleTelemetry) -> fox.VehicleTelemetry",
            "The car's physics state of the last step. Pass the table of an earlier call to\n"
            "refill it instead of allocating a new one every frame.",
            [&ctx](const ScriptVehicle& self, sol::optional<sol::table> into, sol::this_state s) {
                const Vehicle& vehicle = *RequireVehicle(ctx, self, "fox.Vehicle.telemetry").vehicle;
                const VehicleTelemetry& t = vehicle.GetTelemetry();
                const VehicleInput& input = vehicle.GetInput();
                // Called every frame: the plain C API writes the ~70 fields without a
                // registry reference per access.
                lua_State* L = s;
                luaL_checkstack(L, 8, nullptr);
                const auto number = [L](const char* key, double value) {
                    lua_pushnumber(L, value);
                    lua_setfield(L, -2, key);
                };
                const auto boolean = [L](const char* key, bool value) {
                    lua_pushboolean(L, value);
                    lua_setfield(L, -2, key);
                };
                // Pushes the subtable at the key on top of the stack, creating it when missing.
                const auto subtable = [L](lua_Integer index) {
                    if (lua_rawgeti(L, -1, index) == LUA_TTABLE)
                        return;
                    lua_pop(L, 1);
                    lua_createtable(L, 0, 12);
                    lua_pushvalue(L, -1);
                    lua_rawseti(L, -3, index);
                };
                if (into)
                    into->push(L);
                else
                    lua_createtable(L, 0, 24);
                number("speed", t.speed);
                number("rpm", t.engineRpm);
                lua_pushinteger(L, t.gear);
                lua_setfield(L, -2, "gear");
                number("throttle_input", input.throttle);
                number("brake_input", input.brake);
                number("steer_input", input.steer);
                number("handbrake_input", input.handbrake);
                number("throttle", t.throttle);
                number("clutch", t.clutch);
                boolean("tc_active", t.tractionControlActive);
                boolean("abs_active", t.absActive);
                number("accel_lateral", t.acceleration.x);
                number("accel_vertical", t.acceleration.y);
                number("accel_longitudinal", t.acceleration.z);
                number("downforce_front", t.downforceFront);
                number("downforce_rear", t.downforceRear);
                number("drag", t.drag);
                number("ride_height_front", t.rideHeightFront);
                number("ride_height_rear", t.rideHeightRear);
                number("wake", t.wake);
                luaL_getsubtable(L, -1, "wheels");
                for (int i = 0; i < VehicleDesc::WheelCount; ++i)
                {
                    const WheelTelemetry& w = t.wheels[static_cast<size_t>(i)];
                    subtable(i + 1);
                    boolean("contact", w.contact);
                    number("load", w.load);
                    number("compression", w.compression);
                    number("slip_ratio", w.slipRatio);
                    number("slip_angle", w.slipAngle * k_radToDeg);
                    number("longitudinal_force", w.longitudinalForce);
                    number("lateral_force", w.lateralForce);
                    number("available_force", w.availableForce);
                    number("angular_velocity", w.angularVelocity);
                    number("steer_angle", w.steerAngle * k_radToDeg);
                    number("slide_speed", w.slideSpeed);
                    number("grip", w.grip);
                    lua_pop(L, 1);
                }
                lua_pop(L, 1); // wheels
                sol::table out(L, -1);
                lua_pop(L, 1);
                return out;
            })
        .ReadOnly("wake", "number", "Slipstream strength, 0 clean air to 1 maximum drag and downforce reduction.",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.wake").vehicle->GetTelemetry().wake;
            })
        .ReadOnly("rpm", "number", "Engine speed.",
            [&ctx](const ScriptVehicle& self) {
                return static_cast<double>(RequireVehicle(ctx, self, "fox.Vehicle.rpm")
                                               .vehicle->GetTelemetry().engineRpm);
            })
        .ReadOnly("limiter_rpm", "number", "Rev limiter engine speed from the definition.",
            [&ctx](const ScriptVehicle& self) {
                return static_cast<double>(RequireVehicle(ctx, self, "fox.Vehicle.limiter_rpm")
                                               .vehicle->GetDesc().engine.limiterRpm);
            })
        .ReadOnly("gear", "integer", "-1 reverse, 0 neutral, 1..gear_count forward.",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.gear").vehicle->GetTelemetry().gear;
            })
        .ReadOnly("gear_count", "integer", "Forward gears.",
            [&ctx](const ScriptVehicle& self) {
                return static_cast<int>(RequireVehicle(ctx, self, "fox.Vehicle.gear_count")
                                            .vehicle->GetDesc().gearbox.ratios.size());
            })
        .ReadOnly("shifting", "boolean", "True while the gearbox interrupts drive.",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.shifting").vehicle->GetTelemetry().shifting;
            })
        .ReadOnly("clutch", "number", "Clutch engagement 0..1.",
            [&ctx](const ScriptVehicle& self) {
                return static_cast<double>(RequireVehicle(ctx, self, "fox.Vehicle.clutch")
                                               .vehicle->GetTelemetry().clutch);
            })
        .ReadOnly("throttle", "number", "Effective throttle after limiter and traction control.",
            [&ctx](const ScriptVehicle& self) {
                return static_cast<double>(RequireVehicle(ctx, self, "fox.Vehicle.throttle")
                                               .vehicle->GetTelemetry().throttle);
            })
        .ReadOnly("traction_control_active", "boolean", "Traction control is cutting torque.",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.traction_control_active")
                    .vehicle->GetTelemetry().tractionControlActive;
            })
        .ReadOnly("abs_active", "boolean", "ABS is releasing brake pressure.",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.abs_active")
                    .vehicle->GetTelemetry().absActive;
            })
        .ReadOnly("acceleration", "fox.Vec3",
            "Chassis-space acceleration in m/s^2 (x right, y up, z forward).",
            [&ctx](const ScriptVehicle& self) {
                return FromFloat3(RequireVehicle(ctx, self, "fox.Vehicle.acceleration")
                                      .vehicle->GetTelemetry().acceleration);
            })
        .Property("automatic", "boolean", "Automatic gearbox (on by default).",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.automatic").vehicle->IsAutomatic();
            },
            [&ctx](const ScriptVehicle& self, bool value) {
                RequireVehicle(ctx, self, "fox.Vehicle.automatic").vehicle->SetAutomatic(value);
            })
        .Property("traction_control", "boolean", "Traction control on/off (on by default; true restores the last non-zero level).",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.traction_control")
                    .vehicle->IsTractionControlEnabled();
            },
            [&ctx](const ScriptVehicle& self, bool value) {
                RequireVehicle(ctx, self, "fox.Vehicle.traction_control").vehicle->SetTractionControl(value);
            })
        .Property("traction_control_level", "integer",
            "GT3 traction control level, 0..10 (0 off, 1 minimal race slip control,\n"
            "5 default balanced, 10 maximum wet/beginner intervention at the cost of exit speed).",
            [&ctx](const ScriptVehicle& self) {
                return static_cast<lua_Integer>(RequireVehicle(ctx, self, "fox.Vehicle.traction_control_level")
                                                    .vehicle->GetTractionControlLevel());
            },
            [&ctx](const ScriptVehicle& self, lua_Integer value) {
                RequireVehicle(ctx, self, "fox.Vehicle.traction_control_level")
                    .vehicle->SetTractionControlLevel(static_cast<int>(
                        std::clamp<lua_Integer>(value, 0, Vehicle::k_maxTcLevel)));
            })
        .Property("abs", "boolean", "Anti-lock brakes (on by default).",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.abs").vehicle->IsAbsEnabled();
            },
            [&ctx](const ScriptVehicle& self, bool value) {
                RequireVehicle(ctx, self, "fox.Vehicle.abs").vehicle->SetAbs(value);
            })
        .Property("listener_view", "\"cockpit\"|\"bonnet\"|\"bumper\"|\"chase\"|\"trackside\"|\"free\"",
            "The camera that hears the car. Setting it makes this the focused car, the one\n"
            "the camera follows (one at a time): in the cockpit, bonnet and bumper views it\n"
            "plays its inside sounds, everywhere else and for every other car the outside\n"
            "ones.",
            [&ctx](const ScriptVehicle& self) {
                return std::string(VehicleListenerViewName(
                    RequireVehicle(ctx, self, "fox.Vehicle.listener_view").listenerView));
            },
            [&ctx](const ScriptVehicle& self, const std::string& value) {
                auto& vehicle = RequireVehicle(ctx, self, "fox.Vehicle.listener_view");
                if (!ParseVehicleListenerView(value, vehicle.listenerView))
                    Raise("fox.Vehicle.listener_view: unknown view \"%s\" (expected cockpit, bonnet, bumper, "
                          "chase, trackside or free)", value.c_str());
                ctx.host.scene->focusedVehicle = vehicle.id;
            })
        .Property("line_assist", "boolean",
            "Driving line assist: arrows on the ground along the car's optimal racing line\n"
            "ahead of it, coloured by the car's speed now against the highest it could have\n"
            "there: green with speed to spare, yellow at the limit, red too fast (default\n"
            "false). Needs a level with an AI track; the arrows appear once its lines are\n"
            "planned (they start when the car spawns) and follow the first vehicle that has\n"
            "it on.",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.line_assist").lineAssist;
            },
            [&ctx](const ScriptVehicle& self, bool value) {
                RequireVehicle(ctx, self, "fox.Vehicle.line_assist").lineAssist = value;
            })
        .Property("headlights", "boolean",
            "True while the car's headlights are on: their beams (spot lights) and lamp glow,\n"
            "and the tail lights at idle brightness (defaults to true when the vehicle\n"
            "definition has headlights or lamps). Brake lights follow the brake pedal either way.",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.headlights").headlightsOn;
            },
            [&ctx](const ScriptVehicle& self, bool value) {
                RequireVehicle(ctx, self, "fox.Vehicle.headlights").headlightsOn = value;
            })
        .Property("steering_wheel", "number",
            "Visual steering wheel turn in -1..1 (+ = right/clockwise). Updated by\n"
            "set_input, or set directly by the car script.",
            [&ctx](const ScriptVehicle& self) {
                return static_cast<double>(
                    RequireVehicle(ctx, self, "fox.Vehicle.steering_wheel").vehicle->GetSteeringWheel());
            },
            [&ctx](const ScriptVehicle& self, double value) {
                const float clamped = static_cast<float>(
                    ClampValue(value, -1.0, 1.0, "fox.Vehicle.steering_wheel"));
                RequireVehicle(ctx, self, "fox.Vehicle.steering_wheel").vehicle->SetSteeringWheel(clamped);
            })
        .Method("set_input", "(throttle: number, brake: number, steer: number, handbrake?: number, gamepad_steering?: boolean) -> nil",
            "Driver controls for the next physics step: pedals 0..1, steer -1..1\n"
            "(+ = right). Held until changed. With gamepad_steering, steer is a raw\n"
            "thumbstick (or -1, 0, 1 from keys) rather than the lock: the car limits the\n"
            "front tires' slip, smooths it and countersteers a slide, and steering_wheel\n"
            "follows the result.",
            [&ctx](const ScriptVehicle& self, double throttle, double brake, double steer,
                   sol::optional<double> handbrake, sol::optional<bool> gamepadSteering) {
                VehicleInput input;
                input.throttle  = static_cast<float>(ClampValue(throttle, 0.0, 1.0, "fox.Vehicle.set_input throttle"));
                input.brake     = static_cast<float>(ClampValue(brake, 0.0, 1.0, "fox.Vehicle.set_input brake"));
                input.steer     = static_cast<float>(ClampValue(steer, -1.0, 1.0, "fox.Vehicle.set_input steer"));
                input.handbrake = static_cast<float>(ClampValue(handbrake.value_or(0.0), 0.0, 1.0,
                                                                "fox.Vehicle.set_input handbrake"));
                input.gamepadSteering = gamepadSteering.value_or(false);
                RequireVehicle(ctx, self, "fox.Vehicle.set_input").vehicle->SetInput(input);
            })
        .Method("set_ai_driver", "(options?: fox.AIDriverOptions) -> nil",
            "Hands the car to an AI driver that follows its racing line on the level's\n"
            "AI track, through the same controls as set_input (which it overrides) and\n"
            "the same physics. It waits on the brakes until the car's lines are planned.\n"
            "Calling it again changes the driver's options and keeps its lap times.\n"
            "Raises when the level has no AI track.",
            [&ctx](const ScriptVehicle& self, const sol::object& options) {
                SceneRuntime& scene = RequireRuntime(ctx, "fox.Vehicle.set_ai_driver");
                SceneRuntime::VehicleInstance& instance = RequireVehicle(ctx, self, "fox.Vehicle.set_ai_driver");
                if (!scene.track)
                    Raise("fox.Vehicle.set_ai_driver: the level has no AI track (settings.ai.track)");
                DriverProfile profile = instance.driver ? instance.driver->Profile() : DriverProfile();
                ReadDriverOptions(options, profile);
                if (instance.driver)
                {
                    instance.driver->SetProfile(profile);
                    return;
                }
                scene.RequestRacingLines(instance.definitionPath);
                instance.driver = std::make_unique<AIDriver>(scene.track, profile);
                instance.driver->SetTraffic(scene.GetTraffic());
                instance.vehicle->SetController(instance.driver.get());
            })
        .Method("clear_ai_driver", "() -> nil",
            "Takes the car back from its AI driver: set_input drives it again (the\n"
            "controls are released).",
            [&ctx](const ScriptVehicle& self) {
                SceneRuntime::VehicleInstance& instance = RequireVehicle(ctx, self, "fox.Vehicle.clear_ai_driver");
                instance.vehicle->SetController(nullptr);
                instance.vehicle->SetInput({});
                instance.driver.reset();
            })
        .ReadOnly("ai_driving", "boolean", "True while an AI driver drives the car (set_ai_driver).",
            [&ctx](const ScriptVehicle& self) {
                return RequireVehicle(ctx, self, "fox.Vehicle.ai_driving").driver != nullptr;
            })
        .Method("ai_state", "() -> fox.AIDriverState?", "The AI driver's state, or nil when none drives the car.",
            [&ctx](const ScriptVehicle& self, sol::this_state s) -> sol::object {
                const SceneRuntime::VehicleInstance& instance = RequireVehicle(ctx, self, "fox.Vehicle.ai_state");
                sol::state_view lua(s);
                if (!instance.driver)
                    return sol::make_object(lua, sol::lua_nil);
                const DriverState& state = instance.driver->State();
                sol::table result = lua.create_table();
                result["status"] = DriverStatusName(state.status);
                result["s"] = state.s;
                result["lateral"] = state.lateral;
                result["line_error"] = state.lineError;
                result["target_speed"] = state.targetSpeed;
                result["laps"] = state.laps;
                result["lap_time"] = state.lapTime;
                result["last_lap"] = state.lastLap;
                result["best_lap"] = state.bestLap;
                if (state.mistake != DriverMistake::None)
                    result["mistake"] = DriverMistakeName(state.mistake);
                result["mistake_corner"] = state.mistakeCorner;
                result["mistakes"] = state.mistakes;
                if (state.status == DriverStatus::Recovering)
                    result["recovery"] = DriverRecoveryName(state.recovery);
                result["traffic"] = DriverTrafficName(state.traffic);
                result["move"] = RaceMoveName(state.race.move);
                result["move_corner"] = state.race.corner;
                result["chance"] = state.race.chance;
                if (state.race.move != RaceMove::None || state.race.squeezing)
                    result["lane"] = state.race.lateral;
                result["brake_offset"] = state.race.brakeOffset;
                result["squeezing"] = state.race.squeezing;
                result["line"] = state.race.line;
                result["side_by_side"] = state.race.sideBySide;
                if (state.race.laneIndex >= 0)
                    result["lane_index"] = state.race.laneIndex;
                result["pass_lead"] = state.race.passLead;
                if (state.gap >= 0.0f)
                    result["gap"] = state.gap;
                return result;
            })
        .Method("ai_mistake", "(kind: string, severity?: number, corner?: integer) -> boolean",
            "Queues a driver mistake from script at `corner` (1-based fox.track corner\n"
            "number) or at the very next upcoming corner when omitted/0:\n"
            "Time-loss (clean): \"early_brake\", \"missed_apex\", \"hesitant_exit\";\n"
            "Limit-handling: \"late_brake\", \"wide\", \"over_trail_brake\", \"lift_off\",\n"
            "\"power_oversteer\" (gated by TC), \"off_line\" (kerb/verge);\n"
            "severity 0..1 (default 0.5); \"none\" cancels one not yet begun. Physics\n"
            "decides the outcome. Returns false while a mistake is under way. Raises\n"
            "when no AI driver drives the car.",
            [&ctx](const ScriptVehicle& self, const std::string& kind, sol::optional<double> severity,
                   sol::optional<lua_Integer> corner) {
                SceneRuntime::VehicleInstance& instance = RequireVehicle(ctx, self, "fox.Vehicle.ai_mistake");
                if (!instance.driver)
                    Raise("fox.Vehicle.ai_mistake: no AI driver drives the car (set_ai_driver)");
                const DriverMistake mistake = DriverMistakeFromName(kind);
                if (mistake == DriverMistake::None && kind != "none")
                    Raise("fox.Vehicle.ai_mistake: unknown mistake '%s' (early_brake, missed_apex, hesitant_exit, late_brake, wide, over_trail_brake, lift_off, power_oversteer, off_line, none)",
                          kind.c_str());
                const int targetCorner = static_cast<int>(std::clamp<lua_Integer>(corner.value_or(0), 0, 999));
                return instance.driver->QueueMistake(
                    mistake, static_cast<float>(ClampValue(severity.value_or(0.5), 0.0, 1.0, "severity")), targetCorner);
            })
        .Method("wheel_surface", "(wheel: integer) -> string",
            "Ground surface under a wheel's tread centre (1 front left, 2 front right,\n"
            "3 rear left, 4 rear right): its name in the level's surface table, \"\"\n"
            "for unnamed ground or a wheel in the air.",
            [&ctx](const ScriptVehicle& self, lua_Integer wheel) {
                if (wheel < 1 || wheel > VehicleDesc::WheelCount)
                    Raise("fox.Vehicle.wheel_surface: wheel must be 1..4, got %lld",
                          static_cast<long long>(wheel));
                const Vehicle& vehicle = *RequireVehicle(ctx, self, "fox.Vehicle.wheel_surface").vehicle;
                return SurfaceName(vehicle.GetTelemetry().wheels[static_cast<size_t>(wheel - 1)].surface);
            })
        .Method("shift_up", "() -> nil", "Queues the next higher gear (forces manual).",
            [&ctx](const ScriptVehicle& self) {
                Vehicle& vehicle = *RequireVehicle(ctx, self, "fox.Vehicle.shift_up").vehicle;
                vehicle.SetAutomatic(false);
                vehicle.ShiftUp();
            })
        .Method("shift_down", "() -> nil", "Queues the next lower gear (forces manual).",
            [&ctx](const ScriptVehicle& self) {
                Vehicle& vehicle = *RequireVehicle(ctx, self, "fox.Vehicle.shift_down").vehicle;
                vehicle.SetAutomatic(false);
                vehicle.ShiftDown();
            })
        .Method("select_gear", "(gear: integer) -> nil", "-1 reverse, 0 neutral, 1..gear_count.",
            [&ctx](const ScriptVehicle& self, lua_Integer gear) {
                RequireVehicle(ctx, self, "fox.Vehicle.select_gear")
                    .vehicle->SelectGear(static_cast<int>(std::clamp<lua_Integer>(gear, -1, 99)));
            })
        .Method("reset", "(position?: fox.Vec3, yaw?: number) -> nil",
            "Teleports upright to the position and heading (default: current) and\n"
            "clears all dynamic state (recovery after a crash or flip).",
            [&ctx](const ScriptVehicle& self, sol::optional<ScriptVec3> position,
                   sol::optional<double> yaw) {
                SceneRuntime::VehicleInstance& instance = RequireVehicle(ctx, self, "fox.Vehicle.reset");
                XMFLOAT3 ground = instance.transform->position;
                if (position)
                    ground = ToFloat3(*position);
                const float heading = static_cast<float>(yaw.value_or(instance.transform->eulerDeg.y));
                instance.vehicle->Reset(ground, heading);
                instance.lapClock.Teleport();
                instance.trackHint = -1;
            })
        .Method("remove", "() -> nil",
            "Removes the car from the scene (or cancels its spawn). The handle is of no use\n"
            "afterwards. Does nothing when it is already gone.",
            [&ctx](const ScriptVehicle& self) {
                if (self.generation == ctx.sceneGeneration)
                    RequireRuntime(ctx, "fox.Vehicle.remove").RemoveVehicle(self.id);
            })
        .Method("camera_mount", "(name: string) -> fox.Vec3, fox.Vec3, fox.Vec3, number?",
            "World-space eye position, forward and up of the definition's camera mount\n"
            "(\"driver\" or \"bumper\") and its vertical field of view in degrees, nil when\n"
            "the definition leaves it open. Forward and up follow the chassis pitch and\n"
            "roll and include the mount's own pitch. Raises when the definition has no\n"
            "such mount.",
            [&ctx](const ScriptVehicle& self, const std::string& name) {
                const SceneRuntime::VehicleInstance& instance = RequireVehicle(ctx, self, "fox.Vehicle.camera_mount");
                const auto mount = instance.cameraMounts.find(name);
                if (mount == instance.cameraMounts.end())
                    Raise("fox.Vehicle.camera_mount: '%s' is not a camera mount of this vehicle "
                          "(its definition's \"cameras\" block names \"driver\" and \"bumper\")", name.c_str());
                const SceneRuntime::VehicleCameraMount& view = mount->second;
                const XMMATRIX world = instance.transform->GetWorldMatrix();
                const XMMATRIX look = XMMatrixRotationX(-XMConvertToRadians(view.pitch)) * world;
                XMFLOAT3 position, forward, up;
                XMStoreFloat3(&position, XMVector3Transform(XMLoadFloat3(&view.position), world));
                XMStoreFloat3(&forward, XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(0, 0, 1, 0), look)));
                XMStoreFloat3(&up, XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(0, 1, 0, 0), look)));
                return std::make_tuple(FromFloat3(position), FromFloat3(forward), FromFloat3(up),
                                       view.fov > 0.0f ? sol::optional<double>(view.fov) : sol::nullopt);
            })
        .Operator(sol::meta_function::to_string, "",
            [&ctx](const ScriptVehicle& self) {
                SceneRuntime& scene = RequireRuntime(ctx, "fox.Vehicle");
                const SceneRuntime::VehicleInstance* vehicle =
                    self.generation == ctx.sceneGeneration ? scene.FindVehicle(self.id) : nullptr;
                if (!vehicle)
                    return "fox.Vehicle " + std::to_string(self.id) + " (not ready)";
                return "fox.Vehicle '" + vehicle->vehicle->GetDesc().name + "'";
            });

    api.Module("vehicle",
        "Runtime-spawned wheeled vehicles. The definition JSON holds the physics\n"
        "(chassis, axles, engine, gearbox) and a \"visual\" block with the body and\n"
        "wheel meshes. Spawning imports meshes asynchronously; check `ready` before\n"
        "driving. Vehicles are not saved and are removed by the next scene load.")
        .Function("spawn", "(path: string, position?: fox.Vec3, yaw?: number) -> fox.Vehicle",
            "Starts spawning a vehicle definition (\"Assets/Vehicles/Car/vehicle.json\")\n"
            "with its wheels on the position (default origin). Spawns load one after\n"
            "another in call order; the returned handle is usable once `ready` is true.",
            [&ctx](const std::string& path, sol::optional<ScriptVec3> position, sol::optional<double> yaw) {
                SceneRuntime& scene = RequireRuntime(ctx, "fox.vehicle.spawn");
                if (!scene.HasScene())
                    Raise("fox.vehicle.spawn: no scene is loaded");
                const XMFLOAT3 ground = position ? ToFloat3(*position) : XMFLOAT3 { 0.0f, 0.0f, 0.0f };
                const uint32_t id = scene.RequestVehicleSpawn(path, ground,
                                                              static_cast<float>(yaw.value_or(0.0)));
                if (id == 0)
                    Raise("fox.vehicle.spawn: %s", scene.GetVehicleSpawnError().c_str());
                return ScriptVehicle { id, ctx.sceneGeneration };
            })
        .Function("remove_all", "() -> nil", "Removes every spawned vehicle.",
            [&ctx] { RequireRuntime(ctx, "fox.vehicle.remove_all").RemoveVehicles(); })
        .Function("count", "() -> integer", "Vehicles that finished loading.",
            [&ctx] { return static_cast<int>(RequireRuntime(ctx, "fox.vehicle.count").vehicles.size()); })
        .Function("info", "(path: string) -> fox.VehicleInfo",
            "Reads a definition without spawning it (car selection screens).",
            [](const std::string& path, sol::this_state s) {
                VehicleDesc desc;
                std::string error;
                if (!LoadVehicleDesc(path, desc, &error))
                    Raise("fox.vehicle.info: %s", error.c_str());
                double power = 0.0;
                for (const auto& [rpm, torque] : desc.engine.torqueCurve)
                    if (rpm <= desc.engine.limiterRpm)
                        power = (std::max)(power, static_cast<double>(rpm) * torque * 3.14159265358979323846 / 30.0);
                sol::state_view lua(s);
                sol::table info = lua.create_table(0, 6);
                info["name"] = desc.name;
                info["mass"] = desc.chassis.mass;
                info["power"] = power;
                info["limiter_rpm"] = desc.engine.limiterRpm;
                info["gear_count"] = static_cast<int>(desc.gearbox.ratios.size());
                info["drive"] = desc.front.driven && desc.rear.driven ? "all" : desc.front.driven ? "front" : "rear";
                return info;
            })
        .Function("definitions", "(directory?: string) -> string[]",
            "Vehicle definitions installed in the project: every <directory>/<Car>/vehicle.json\n"
            "(default directory \"Assets/Vehicles\"), sorted by path. Publish ships every\n"
            "definition in Assets/Vehicles when a script calls this.",
            [](sol::optional<std::string> directory, sol::this_state s) {
                namespace fs = std::filesystem;
                const std::string root = directory.value_or("Assets/Vehicles");
                const fs::path rootPath(root);
                if (rootPath.is_absolute() || root.find("..") != std::string::npos)
                    Raise("fox.vehicle.definitions: '%s' must be a project-relative directory", root.c_str());
                std::vector<std::string> paths;
                std::error_code ec;
                for (fs::directory_iterator it(rootPath, ec), end; !ec && it != end; it.increment(ec))
                {
                    std::error_code fileEc;
                    if (it->is_directory(fileEc) && fs::is_regular_file(it->path() / "vehicle.json", fileEc))
                        paths.push_back((it->path() / "vehicle.json").generic_string());
                }
                std::sort(paths.begin(), paths.end());
                sol::state_view lua(s);
                sol::table result = lua.create_table(static_cast<int>(paths.size()), 0);
                for (size_t i = 0; i < paths.size(); ++i)
                    result[i + 1] = paths[i];
                return result;
            });
}

} // namespace SE::Scripting
