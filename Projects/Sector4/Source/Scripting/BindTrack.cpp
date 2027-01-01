#include <cmath>
#include <string>
#include <tuple>
#include "AI/TrackNav.h"
#include "RaceScene.h"
#include "Scripting/Bindings.h"

namespace Sector4 {

using namespace Scripting;

namespace {

constexpr double k_radToDeg = 180.0 / 3.14159265358979323846;

const TrackNav* FindTrack(ScriptContext& ctx)
{
    const RaceScene* race = FindRace(ctx);
    return race ? race->GetTrack().get() : nullptr;
}

const TrackNav& RequireTrack(ScriptContext& ctx, const char* api)
{
    const TrackNav* track = FindTrack(ctx);
    if (!track)
        Raise("%s: the level has no track (settings.game.track)", api);
    return *track;
}

float RequireS(double s, const char* api)
{
    if (!std::isfinite(s))
        Raise("%s: s must be a finite number", api);
    return static_cast<float>(s);
}

sol::table CornerTable(sol::state_view lua, const TrackCorner& c)
{
    sol::table t = lua.create_table();
    t["number"] = c.number;
    t["type"] = CornerTypeName(c.type);
    t["direction"] = c.direction > 0 ? "right" : "left";
    t["start_s"] = c.start;
    t["apex_s"] = c.apex;
    t["end_s"] = c.end;
    t["radius"] = c.radius;
    t["angle"] = c.angle * k_radToDeg;
    t["chicane"] = c.chicane;
    return t;
}

sol::object KerbTable(sol::state_view lua, const TrackKerb& kerb)
{
    if (!kerb.Present())
        return sol::make_object(lua, sol::lua_nil);
    sol::table t = lua.create_table();
    t["inner"] = kerb.inner;
    t["outer"] = kerb.outer;
    t["height"] = kerb.height;
    t["surface"] = SurfaceName(kerb.surface);
    return sol::make_object(lua, t);
}

sol::object WallValue(sol::state_view lua, float wall)
{
    return wall >= TrackSide::k_noWall ? sol::make_object(lua, sol::lua_nil) : sol::make_object(lua, wall);
}

} // namespace

RaceScene* FindRace(ScriptContext& ctx)
{
    return ctx.host.scene ? static_cast<RaceScene*>(ctx.host.scene->GetExtension()) : nullptr;
}

void BindTrack(ScriptApi& api, ScriptContext& ctx)
{
    ApiDocs::Block& position = api.DocClass("sector4.TrackPosition", "A world position in track coordinates.");
    position.fields = {
        { "s", "number", "Metres along the centreline from the start/finish line." },
        { "lateral", "number", "Metres right of the centreline (negative = left)." },
        { "height", "number", "Metres above the centreline." },
        { "distance", "number", "Metres from the centreline." },
    };
    ApiDocs::Block& edges = api.DocClass("sector4.TrackEdges",
        "The band at one s, in metres from the centreline on each side (positive outward),\n"
        "measured from the level's colliders and their surfaces.");
    edges.fields = {
        { "legal_left", "number", "Track limits: end of the legal surface." },
        { "legal_right", "number", "" },
        { "drivable_left", "number", "End of the drivable ground (kerbs, runoff, grass, gravel)." },
        { "drivable_right", "number", "" },
        { "wall_left", "number?", "First barrier; nil when none is in range." },
        { "wall_right", "number?", "" },
        { "kerb_left", "sector4.TrackKerb?", "Kerb band at the legal edge." },
        { "kerb_right", "sector4.TrackKerb?", "" },
    };
    ApiDocs::Block& kerb = api.DocClass("sector4.TrackKerb", "A kerb band beside the legal edge.");
    kerb.fields = {
        { "inner", "number", "Metres from the centreline where it starts." },
        { "outer", "number", "Where it ends." },
        { "height", "number", "Highest point above the road at the legal edge, metres." },
        { "surface", "string", "Its surface table entry." },
    };
    ApiDocs::Block& corner = api.DocClass("sector4.TrackCorner",
        "A corner found from the centreline's curvature (its radii are the centreline's).");
    corner.fields = {
        { "number", "integer", "1-based in lap order." },
        { "type", "\"hairpin\"|\"slow\"|\"medium\"|\"fast\"",
          "hairpin: over 120 deg under 40 m radius; otherwise by tightest radius: slow under\n"
          "60 m, medium under 130, fast above." },
        { "direction", "\"left\"|\"right\"", "" },
        { "start_s", "number", "" },
        { "apex_s", "number", "Curvature-weighted middle." },
        { "end_s", "number", "" },
        { "radius", "number", "Tightest radius, metres." },
        { "angle", "number", "Total direction change, degrees." },
        { "chicane", "boolean", "Opposite-direction neighbour within 30 m." },
    };
    ApiDocs::Block& linePoint = api.DocClass("sector4.RacingLinePoint", "A racing line at one s.");
    linePoint.fields = {
        { "lateral", "number", "Metres right of the centreline." },
        { "speed", "number", "m/s the car can carry there: the speed profile under its measured envelope." },
    };
    ApiDocs::Block& reference = api.DocClass("sector4.TrackReference", "A source reference line at one s.");
    reference.fields = {
        { "lateral", "number", "Metres right of the centreline." },
        { "speed", "number?", "m/s, when the source gave speeds." },
    };

    api.Module("track",
        "The level's track corridor (settings.game.track): (s, lateral) coordinates along\n"
        "the circuit's centreline, its edges, kerbs and corners. Functions raise when the\n"
        "level has no track; check `available` first.")
        .ReadOnly("available", "boolean", "The level has a track.",
            [&ctx] { return FindTrack(ctx) != nullptr; })
        .ReadOnly("name", "string", "",
            [&ctx] { return RequireTrack(ctx, "sector4.track.name").Name(); })
        .ReadOnly("length", "number", "Lap length of the centreline, metres.",
            [&ctx] { return RequireTrack(ctx, "sector4.track.length").Main().Length(); })
        .ReadOnly("pit_leave_s", "number?", "s where the pit lane branches off; nil without one.",
            [&ctx](sol::this_state st) {
                const TrackNav& track = RequireTrack(ctx, "sector4.track.pit_leave_s");
                return track.PitLane() ? sol::make_object(st, track.PitLeave()) : sol::make_object(st, sol::lua_nil);
            })
        .ReadOnly("pit_join_s", "number?", "s where the pit lane rejoins; nil without one.",
            [&ctx](sol::this_state st) {
                const TrackNav& track = RequireTrack(ctx, "sector4.track.pit_join_s");
                return track.PitLane() ? sol::make_object(st, track.PitJoin()) : sol::make_object(st, sol::lua_nil);
            })
        .Function("project", "(position: fox.Vec3) -> sector4.TrackPosition",
            "Nearest centreline point of a world position.",
            [&ctx](const ScriptVec3& p, sol::this_state st) {
                const TrackProjection pr = RequireTrack(ctx, "sector4.track.project").Main().Project(ToFloat3(p));
                sol::table t = sol::state_view(st).create_table();
                t["s"] = pr.s;
                t["lateral"] = pr.lateral;
                t["height"] = pr.height;
                t["distance"] = pr.distance;
                return t;
            })
        .Function("point", "(s: number, lateral?: number) -> fox.Vec3",
            "World position at s, lateral metres right of the centreline (default 0).",
            [&ctx](double s, sol::optional<double> lateral) {
                const TrackNav& track = RequireTrack(ctx, "sector4.track.point");
                return FromFloat3(track.Main().Point(RequireS(s, "sector4.track.point"),
                                                     static_cast<float>(lateral.value_or(0.0))));
            })
        .Function("direction", "(s: number) -> fox.Vec3", "Unit forward of the centreline at s.",
            [&ctx](double s) {
                return FromFloat3(RequireTrack(ctx, "sector4.track.direction").Main()
                                      .Sample(RequireS(s, "sector4.track.direction")).forward);
            })
        .Function("right", "(s: number) -> fox.Vec3", "Unit right of the centreline at s (lateral axis).",
            [&ctx](double s) {
                return FromFloat3(RequireTrack(ctx, "sector4.track.right").Main()
                                      .Sample(RequireS(s, "sector4.track.right")).right);
            })
        .Function("curvature", "(s: number) -> number",
            "Centreline curvature at s, 1/m; positive turns right.",
            [&ctx](double s) {
                return RequireTrack(ctx, "sector4.track.curvature").Main().Sample(RequireS(s, "sector4.track.curvature")).curvature;
            })
        .Function("edges", "(s: number) -> sector4.TrackEdges", "The band at s.",
            [&ctx](double s, sol::this_state st) {
                const TrackStation station = RequireTrack(ctx, "sector4.track.edges").Main()
                                                 .Sample(RequireS(s, "sector4.track.edges"));
                const TrackSide& l = station.Side(TrackSideIndex::Left);
                const TrackSide& r = station.Side(TrackSideIndex::Right);
                sol::state_view lua(st);
                sol::table t = lua.create_table();
                t["legal_left"] = l.legal;
                t["legal_right"] = r.legal;
                t["drivable_left"] = l.drivable;
                t["drivable_right"] = r.drivable;
                t["wall_left"] = WallValue(lua, l.wall);
                t["wall_right"] = WallValue(lua, r.wall);
                t["kerb_left"] = KerbTable(lua, l.kerb);
                t["kerb_right"] = KerbTable(lua, r.kerb);
                return t;
            })
        .Function("corner_at", "(s: number) -> sector4.TrackCorner?", "The corner containing s; nil on a straight.",
            [&ctx](double s, sol::this_state st) {
                const TrackCorner* c = RequireTrack(ctx, "sector4.track.corner_at").CornerAt(RequireS(s, "sector4.track.corner_at"));
                return c ? sol::make_object(st, CornerTable(st, *c)) : sol::make_object(st, sol::lua_nil);
            })
        .Function("next_corner", "(s: number) -> sector4.TrackCorner?",
            "The corner containing s, else the next one (wrapping to turn 1); nil without corners.",
            [&ctx](double s, sol::this_state st) {
                const TrackCorner* c = RequireTrack(ctx, "sector4.track.next_corner").NextCorner(RequireS(s, "sector4.track.next_corner"));
                return c ? sol::make_object(st, CornerTable(st, *c)) : sol::make_object(st, sol::lua_nil);
            })
        .Function("corners", "() -> sector4.TrackCorner[]", "Every corner in lap order.",
            [&ctx](sol::this_state st) {
                sol::state_view lua(st);
                sol::table t = lua.create_table();
                int i = 1;
                for (const TrackCorner& c : RequireTrack(ctx, "sector4.track.corners").Corners())
                    t[i++] = CornerTable(lua, c);
                return t;
            })
        .Function("in_pit_lane", "(position: fox.Vec3) -> boolean",
            "On the pit lane rather than the circuit (false when the track has none).",
            [&ctx](const ScriptVec3& p) { return RequireTrack(ctx, "sector4.track.in_pit_lane").InPitLane(ToFloat3(p)); })
        .Function("racing_lines", "(vehicle: string) -> \"computing\"|\"ready\"|\"failed\", string?",
            "Starts planning the racing lines of a vehicle definition (vehicle.json path) on\n"
            "this track, or reports how far it got: \"computing\" while the car's envelope is\n"
            "measured and the lines are solved (seconds; cached in Cache/AI for the next run),\n"
            "\"failed\" with the reason as a second value.",
            [&ctx](const std::string& vehicle) {
                RequireTrack(ctx, "sector4.track.racing_lines");
                switch (FindRace(ctx)->RequestLines(vehicle))
                {
                case RacingLinePlanner::State::Ready:
                    return std::make_tuple(std::string("ready"), sol::optional<std::string>());
                case RacingLinePlanner::State::Failed:
                    return std::make_tuple(std::string("failed"),
                                           sol::optional<std::string>(FindRace(ctx)->GetLines().GetError(vehicle)));
                default:
                    return std::make_tuple(std::string("computing"), sol::optional<std::string>());
                }
            })
        .Function("racing_line", "(vehicle: string, name: string, s: number) -> sector4.RacingLinePoint?",
            "A planned line at s: \"optimal\" (minimum lap time), \"geometric\" (minimum\n"
            "curvature) or \"tight\" (curvature traded against distance). nil until\n"
            "racing_lines(vehicle) is \"ready\" or for an unknown name.",
            [&ctx](const std::string& vehicle, const std::string& name, double s, sol::this_state st) {
                const TrackNav& track = RequireTrack(ctx, "sector4.track.racing_line");
                const auto set = FindRace(ctx)->GetLines().Get(vehicle);
                const RacingLine* line = set ? set->Find(name) : nullptr;
                if (!line)
                    return sol::make_object(st, sol::lua_nil);
                const float ws = RequireS(s, "sector4.track.racing_line");
                sol::table r = sol::state_view(st).create_table();
                r["lateral"] = line->LateralAt(track.Main(), ws);
                r["speed"] = line->SpeedAt(track.Main(), ws);
                return sol::make_object(st, r);
            })
        .Function("racing_line_lap_time", "(vehicle: string, name: string) -> number?",
            "Lap time of a planned line's speed profile, seconds; nil until ready.",
            [&ctx](const std::string& vehicle, const std::string& name, sol::this_state st) {
                RequireTrack(ctx, "sector4.track.racing_line_lap_time");
                const auto set = FindRace(ctx)->GetLines().Get(vehicle);
                const RacingLine* line = set ? set->Find(name) : nullptr;
                return line ? sol::make_object(st, line->lapTime) : sol::make_object(st, sol::lua_nil);
            })
        .Function("reference", "(name: string, s: number) -> sector4.TrackReference?",
            "A reference line from the track file (imported tracks have \"fastest\", \"fast\",\n"
            "\"block\", \"left\" and \"right\"); nil when the file has no such line.",
            [&ctx](const std::string& name, double s, sol::this_state st) {
                const TrackNav& track = RequireTrack(ctx, "sector4.track.reference");
                const TrackReferenceLine* line = track.Line(name);
                if (!line)
                    return sol::make_object(st, sol::lua_nil);
                const TrackPath& main = track.Main();
                const float ws = main.Wrap(RequireS(s, "sector4.track.reference"));
                const int i = main.SegmentAt(ws);
                const int j = (i + 1) % static_cast<int>(main.Stations().size());
                const float a = main.Stations()[i].s;
                float span = main.Stations()[j].s - a;
                if (span <= 0.0f)
                    span += main.Length();
                const float t = span > 0.0f ? (ws - a) / span : 0.0f;
                sol::table r = sol::state_view(st).create_table();
                r["lateral"] = line->lateral[i] + (line->lateral[j] - line->lateral[i]) * t;
                if (!line->speed.empty())
                    r["speed"] = line->speed[i] + (line->speed[j] - line->speed[i]) * t;
                return sol::make_object(st, r);
            });
}

} // namespace Sector4
