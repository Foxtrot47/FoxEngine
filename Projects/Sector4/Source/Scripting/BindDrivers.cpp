#include <algorithm>
#include <cmath>
#include <string>
#include "AI/AIDriver.h"
#include "RaceScene.h"
#include "Scripting/Bindings.h"

namespace Sector4 {

using namespace Scripting;

namespace {

// The race's record of a car that is ready.
RaceScene::Car& RequireCar(ScriptContext& ctx, const ScriptVehicle& handle, const char* api)
{
    const SceneRuntime::VehicleInstance& vehicle = RequireVehicle(ctx, handle, api);
    return *FindRace(ctx)->FindCar(vehicle.id); // it has every spawned vehicle
}

double ClampValue(double value, double min, double max, const char* field)
{
    if (!std::isfinite(value))
        Raise("%s must be a finite number", field);
    return std::clamp(value, min, max);
}

// Reads sector4.AIDriverOptions over `profile` (unknown keys and bad values raise).
void ReadDriverOptions(const sol::object& options, DriverProfile& profile)
{
    const char* api = "sector4.ai.set_driver";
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

} // namespace

void BindDrivers(ScriptApi& api, ScriptContext& ctx)
{
    ApiDocs::Block& driverOptions = api.DocClass("sector4.AIDriverOptions", "Options of sector4.ai.set_driver.");
    driverOptions.fields = {
        { "line", "string?", "Racing line followed: \"optimal\" (default), \"geometric\" or \"tight\"." },
        { "grip", "number?", "Share of the car's measured cornering grip used, 0.5..1.05 (default 1; the lines are planned at 1)." },
        { "braking", "number?", "Share of the car's measured braking its braking points are planned with, 0.5..1 (default 1)." },
        { "corners", "sector4.AIDriverCorners?", "Share of the cornering grip used per corner type (weaker corners), 0.5..1.05 each (default 1)." },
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
    ApiDocs::Block& driverCorners = api.DocClass("sector4.AIDriverCorners", "Share of the cornering grip an AI driver uses per corner type (sector4.track corner types).");
    driverCorners.fields = {
        { "hairpin", "number?", "Over 120 degrees under 40 m radius." },
        { "slow", "number?", "Under 60 m." },
        { "medium", "number?", "Under 130 m." },
        { "fast", "number?", "130 m and over." },
        { "chicane", "number?", "Corners in a chicane, on top of their type." },
    };
    ApiDocs::Block& driverState = api.DocClass("sector4.AIDriverState", "What an AI driver is doing.");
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

    api.Module("ai",
        "AI drivers. They follow a car's racing line on the level's AI track through the same\n"
        "controls as fox.Vehicle:set_input and the same physics.")
        .Function("set_driver", "(car: fox.Vehicle, options?: sector4.AIDriverOptions) -> nil",
            "Hands the car to an AI driver, which overrides its set_input. It waits on the\n"
            "brakes until the car's lines are planned. Calling it again changes the driver's\n"
            "options and keeps its lap times. Raises when the level has no AI track.",
            [&ctx](const ScriptVehicle& self, const sol::object& options) {
                RaceScene::Car& car = RequireCar(ctx, self, "sector4.ai.set_driver");
                RaceScene& race = *FindRace(ctx);
                if (!race.GetTrack())
                    Raise("sector4.ai.set_driver: the level has no AI track (settings.game.track)");
                DriverProfile profile = car.driver ? car.driver->Profile() : DriverProfile();
                ReadDriverOptions(options, profile);
                race.SetDriver(car, profile);
            })
        .Function("clear_driver", "(car: fox.Vehicle) -> nil",
            "Takes the car back from its AI driver: set_input drives it again (the\n"
            "controls are released).",
            [&ctx](const ScriptVehicle& self) {
                RaceScene::Car& car = RequireCar(ctx, self, "sector4.ai.clear_driver");
                FindRace(ctx)->ClearDriver(car);
            })
        .Function("is_driving", "(car: fox.Vehicle) -> boolean", "True while an AI driver drives the car.",
            [&ctx](const ScriptVehicle& self) {
                return RequireCar(ctx, self, "sector4.ai.is_driving").driver != nullptr;
            })
        .Function("state", "(car: fox.Vehicle) -> sector4.AIDriverState?",
            "The AI driver's state, or nil when none drives the car.",
            [&ctx](const ScriptVehicle& self, sol::this_state s) -> sol::object {
                const RaceScene::Car& car = RequireCar(ctx, self, "sector4.ai.state");
                sol::state_view lua(s);
                if (!car.driver)
                    return sol::make_object(lua, sol::lua_nil);
                const DriverState& state = car.driver->State();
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
        .Function("mistake", "(car: fox.Vehicle, kind: string, severity?: number, corner?: integer) -> boolean",
            "Queues a driver mistake from script at `corner` (1-based sector4.track corner\n"
            "number) or at the very next upcoming corner when omitted/0:\n"
            "Time-loss (clean): \"early_brake\", \"missed_apex\", \"hesitant_exit\";\n"
            "Limit-handling: \"late_brake\", \"wide\", \"over_trail_brake\", \"lift_off\",\n"
            "\"power_oversteer\" (gated by TC), \"off_line\" (kerb/verge);\n"
            "severity 0..1 (default 0.5); \"none\" cancels one not yet begun. Physics\n"
            "decides the outcome. Returns false while a mistake is under way. Raises\n"
            "when no AI driver drives the car.",
            [&ctx](const ScriptVehicle& self, const std::string& kind, sol::optional<double> severity,
                   sol::optional<lua_Integer> corner) {
                RaceScene::Car& car = RequireCar(ctx, self, "sector4.ai.mistake");
                if (!car.driver)
                    Raise("sector4.ai.mistake: no AI driver drives the car (sector4.ai.set_driver)");
                const DriverMistake mistake = DriverMistakeFromName(kind);
                if (mistake == DriverMistake::None && kind != "none")
                    Raise("sector4.ai.mistake: unknown mistake '%s' (early_brake, missed_apex, hesitant_exit, late_brake, wide, over_trail_brake, lift_off, power_oversteer, off_line, none)",
                          kind.c_str());
                const int targetCorner = static_cast<int>(std::clamp<lua_Integer>(corner.value_or(0), 0, 999));
                return car.driver->QueueMistake(
                    mistake, static_cast<float>(ClampValue(severity.value_or(0.5), 0.0, 1.0, "severity")), targetCorner);
            });

    api.Module("line_assist",
        "Driving line assist: arrows on the ground along a car's optimal racing line ahead of\n"
        "it, coloured by the car's speed now against the highest it could have there: green\n"
        "with speed to spare, yellow at the limit, red too fast. Needs a level with an AI\n"
        "track; the arrows appear once the car's lines are planned (they start when it spawns)\n"
        "and follow the first car that has it on.")
        .Function("set", "(car: fox.Vehicle, on: boolean) -> nil", "Off for a new car.",
            [&ctx](const ScriptVehicle& self, bool on) {
                RequireCar(ctx, self, "sector4.line_assist.set").lineAssist = on;
            })
        .Function("get", "(car: fox.Vehicle) -> boolean", "Whether the car has it on.",
            [&ctx](const ScriptVehicle& self) { return RequireCar(ctx, self, "sector4.line_assist.get").lineAssist; });
}

} // namespace Sector4
