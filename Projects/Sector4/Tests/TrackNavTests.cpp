#include "AI/TrackNav.h"
#include "Engine/Physics/PhysicsWorld.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace DirectX;

namespace {

constexpr float k_pi = 3.14159265f;

void Require(bool value, const char* message)
{
    if (!value)
    {
        std::printf("FAIL: %s\n", message);
        std::exit(1);
    }
}

// Builds a centreline in the X/Z plane, a point every metre.
class Turtle
{
public:
    std::vector<XMFLOAT3> points { { 0.0f, 0.0f, 0.0f } };
    XMFLOAT3 position { 0.0f, 0.0f, 0.0f };
    XMFLOAT3 forward { 1.0f, 0.0f, 0.0f };

    void Straight(float length)
    {
        const int steps = static_cast<int>(std::ceil(length));
        for (int i = 0; i < steps; ++i)
            Advance(length / steps);
    }

    // degrees > 0 turns right, < 0 left.
    void Arc(float degrees, float radius)
    {
        const float angle = fabsf(degrees) * k_pi / 180.0f;
        const int steps = (std::max)(2, static_cast<int>(std::ceil(angle * radius)));
        const float turn = (degrees > 0.0f ? 1.0f : -1.0f) * angle / steps;
        for (int i = 0; i < steps; ++i)
        {
            Rotate(0.5f * turn);
            Advance(angle * radius / steps);
            Rotate(0.5f * turn);
        }
    }

    void Close() { points.pop_back(); } // the last point repeats the first

private:
    void Advance(float d)
    {
        position = { position.x + forward.x * d, position.y, position.z + forward.z * d };
        points.push_back(position);
    }
    void Rotate(float a) // right of forward in the engine's left-handed space is (f.z, 0, -f.x)
    {
        const XMFLOAT3 right { forward.z, 0.0f, -forward.x };
        forward = { forward.x * cosf(a) + right.x * sinf(a), 0.0f, forward.z * cosf(a) + right.z * sinf(a) };
    }
};

bool Near(float a, float b, float tolerance) { return fabsf(a - b) <= tolerance; }

// A rectangle of right-hand corners (medium, slow, hairpin, slow) with a
// left-right-left chicane on the start straight.
Sector4::TrackSource TestCircuit()
{
    Turtle top;
    top.Straight(60.0f);
    top.Arc(-30.0f, 30.0f);
    top.Arc(60.0f, 30.0f);
    top.Arc(-30.0f, 30.0f);
    top.Straight(60.0f);
    const float advance = top.position.x, shift = top.position.z;

    Turtle t = top;
    const float b = 100.0f;
    t.Arc(90.0f, 100.0f);
    t.Straight(b);
    t.Arc(90.0f, 45.0f);
    t.Straight(advance + 100.0f - 15.0f);  // closes x: top + 100 - 45 - bottom - 15 + 45 = 0
    t.Arc(90.0f, 15.0f);
    t.Straight(b + 100.0f - 15.0f + shift); // closes z: shift - 100 - b - 45 + 15 + left + 45 = 0
    t.Arc(90.0f, 45.0f);
    Require(Near(t.position.x, 0.0f, 0.05f) && Near(t.position.z, 0.0f, 0.05f), "test circuit closes");
    t.Close();
    Sector4::TrackSource source;
    source.name = "Test circuit";
    source.main.points = t.points;
    return source;
}

void TestStationsAndCorners()
{
    Sector4::TrackNav nav;
    std::string error;
    Require(nav.Build(TestCircuit(), &error), error.c_str());
    const Sector4::TrackPath& main = nav.Main();
    std::printf("  length %.1f m, %zu stations, spacing %.3f m\n", main.Length(), main.Stations().size(), main.Spacing());
    Require(main.Closed() && Near(main.Spacing(), Sector4::TrackNav::k_stationSpacing, 0.05f), "stations every ~2 m on a loop");
    for (const Sector4::TrackStation& st : main.Stations())
        Require(Near(XMVectorGetX(XMVector3Dot(XMLoadFloat3(&st.forward), XMLoadFloat3(&st.right))), 0.0f, 1.0e-4f) &&
                st.up.y > 0.999f, "station frames are orthonormal with up = +Y on flat ground");

    const auto& corners = nav.Corners();
    for (const Sector4::TrackCorner& c : corners)
        std::printf("  T%d %-7s %-5s s %.0f..%.0f apex %.0f r %.1f angle %.0f%s\n", c.number,
                    Sector4::CornerTypeName(c.type), c.direction > 0 ? "right" : "left", c.start, c.end, c.apex,
                    c.radius, c.angle * 180.0f / k_pi, c.chicane ? " chicane" : "");
    Require(corners.size() == 7, "three chicane parts and four rectangle corners");
    Require(corners[0].direction < 0 && corners[1].direction > 0 && corners[2].direction < 0 &&
            corners[0].chicane && corners[1].chicane && corners[2].chicane, "chicane alternates left/right");
    Require(corners[3].type == Sector4::CornerType::Medium && Near(corners[3].radius, 100.0f, 8.0f) &&
            Near(corners[3].angle, 0.5f * k_pi, 0.1f) && !corners[3].chicane, "100 m corner is medium");
    Require(corners[4].type == Sector4::CornerType::Slow && Near(corners[4].radius, 45.0f, 4.0f), "45 m corner is slow");
    Require(corners[5].type == Sector4::CornerType::Slow && Near(corners[5].radius, 15.0f, 2.0f),
            "a 90 deg corner is slow however tight");
    Require(corners[6].type == Sector4::CornerType::Slow && corners[6].direction > 0, "last corner is slow and right");
    Require(main.Sample(corners[3].apex).curvature > 0.0f, "right turns have positive curvature");

    Require(Near(corners[5].apex, 0.5f * (corners[5].start + corners[5].end), 2.0f),
            "a constant-radius corner's apex is its middle");

    // A stadium: two 180 deg turns of 20 m radius are hairpins.
    Turtle stadium;
    stadium.Straight(200.0f);
    stadium.Arc(180.0f, 20.0f);
    stadium.Straight(200.0f);
    stadium.Arc(180.0f, 20.0f);
    stadium.Close();
    Sector4::TrackSource stadiumSource;
    stadiumSource.main.points = stadium.points;
    Sector4::TrackNav oval;
    Require(oval.Build(stadiumSource), "stadium builds");
    Require(oval.Corners().size() == 2 && oval.Corners()[0].type == Sector4::CornerType::Hairpin &&
            oval.Corners()[1].type == Sector4::CornerType::Hairpin && Near(oval.Corners()[0].angle, k_pi, 0.1f) &&
            !oval.Corners()[0].chicane, "180 deg turns are hairpins, same-direction neighbours no chicane");
    Require(nav.CornerAt(corners[4].apex) == &corners[4] && nav.CornerAt(30.0f) == nullptr, "corner lookup by s");
    Require(nav.CornerAt(2.0f) == &corners[6], "the last corner's exit wraps past the start line");
    Require(nav.NextCorner(30.0f) == &corners[0] && nav.NextCorner(corners[6].end + 1.0f) == &corners[0],
            "next corner wraps to turn 1");
}

void TestProjection()
{
    Sector4::TrackNav nav;
    Require(nav.Build(TestCircuit()), "build");
    const Sector4::TrackPath& main = nav.Main();
    float worstS = 0.0f, worstN = 0.0f, worstH = 0.0f;
    int hinted = 0;
    for (int i = 0; i < 2000; ++i)
    {
        const float s = main.Length() * (i + 0.37f) / 2000.0f;
        const float lateral = -8.0f + 16.0f * ((i * 7919) % 1000) / 1000.0f;
        const XMFLOAT3 p = main.Point(s, lateral, 0.3f);
        const Sector4::TrackProjection global = main.Project(p);
        const Sector4::TrackProjection local = main.Project(p, (main.SegmentAt(s) + (i % 7) - 3 + static_cast<int>(main.Stations().size())) %
                                                              static_cast<int>(main.Stations().size()));
        worstS = (std::max)(worstS, fabsf(main.Delta(s, global.s)));
        worstN = (std::max)(worstN, fabsf(global.lateral - lateral));
        worstH = (std::max)(worstH, fabsf(global.height - 0.3f));
        hinted += Near(local.s, global.s, 1.0e-3f) && Near(local.lateral, global.lateral, 1.0e-3f);
    }
    std::printf("  round trip: |ds| %.4f m, |dn| %.4f m, |dh| %.4f m; hinted agree %d/2000\n", worstS, worstN, worstH, hinted);
    Require(worstS < 0.02f && worstN < 0.02f && worstH < 0.02f, "Project inverts Point within 2 cm (8 m off the line in a hairpin)");
    Require(hinted == 2000, "hinted and global projections agree");
    Require(Near(main.Delta(main.Length() - 1.0f, 1.0f), 2.0f, 1.0e-3f) && Near(main.Wrap(-1.0f), main.Length() - 1.0f, 1.0e-3f),
            "s wraps across the start line");
}

Sector4::TrackSource ProbeCircuit()
{
    Turtle t;
    t.Straight(300.0f);
    t.Arc(90.0f, 50.0f);
    t.Straight(100.0f);
    t.Arc(90.0f, 50.0f);
    t.Straight(300.0f);
    t.Arc(90.0f, 50.0f);
    t.Straight(100.0f);
    t.Arc(90.0f, 50.0f);
    t.Close();
    Sector4::TrackSource source;
    source.main.points = t.points;
    return source;
}

void AddStrip(SE::PhysicsWorld& world, float z0, float z1, float top, SE::SurfaceId surface)
{
    world.AddStaticBox(SE::OBB::FromAABB({ -20.0f, top - 0.5f, z0 }, { 320.0f, top, z1 }), 0.8f, 0.0f, surface);
}

void TestProbe()
{
    SE::SurfaceTable table;
    SE::SurfaceProperties road, kerb, grass;
    kerb.type = SE::SurfaceType::Kerb;
    kerb.legal = false;
    grass.type = SE::SurfaceType::Grass;
    grass.legal = false;
    table.Set("probe_road", road);
    table.Set("probe_kerb", kerb);
    table.Set("probe_grass", grass);
    const SE::SurfaceId roadId = SE::InternSurface("probe_road"), kerbId = SE::InternSurface("probe_kerb"),
                        grassId = SE::InternSurface("probe_grass");

    // The start straight runs along +X; its left (+Z): 6 m road, kerb to 7.2,
    // grass to a 1 m wall at 20. Right (-Z): road to 6, kerb to 7, grass to 25, then nothing.
    SE::PhysicsWorld world;
    AddStrip(world, -6.0f, 6.0f, 0.0f, roadId);
    AddStrip(world, 6.0f, 7.2f, 0.02f, kerbId);
    AddStrip(world, -7.0f, -6.0f, 0.02f, kerbId);
    AddStrip(world, 7.2f, 20.0f, 0.0f, grassId);
    AddStrip(world, -25.0f, -7.0f, 0.0f, grassId);
    AddStrip(world, 20.0f, 21.0f, 1.0f, SE::k_defaultSurface);
    // A 6 m paved access road leaves the left side at x 150..156, over the kerb
    // and grass up to the wall.
    world.AddStaticBox(SE::OBB::FromAABB({ 150.0f, -0.49f, 6.0f }, { 156.0f, 0.03f, 60.0f }), 0.8f, 0.0f, roadId);

    Sector4::TrackNav nav;
    Require(nav.Build(ProbeCircuit()), "build");
    const Sector4::TrackProbeStats stats = nav.Probe(world, table);
    std::printf("  probed %d stations in %.3f s, %d without ground\n", stats.stations, stats.seconds, stats.missingGround);
    Require(nav.Probed() && stats.missingGround > 0, "stations off the strips keep their hints");
    int checked = 0;
    for (const Sector4::TrackStation& st : nav.Main().Stations())
    {
        if (st.s < 60.0f || st.s > 240.0f) // the envelope tapers toward where the strips end
            continue;
        const Sector4::TrackSide& left = st.Side(Sector4::TrackSideIndex::Left);
        const Sector4::TrackSide& right = st.Side(Sector4::TrackSideIndex::Right);
        if (st.s > 140.0f && st.s < 166.0f)
        {
            // The access road: the edges bulge a little instead of following it.
            Require(left.legal < 8.5f && left.legal > 5.9f && right.legal < 6.1f, "a side road clips to a small bump");
            continue;
        }
        if (checked++ == 0)
            std::printf("  s %.0f: left legal %.2f kerb %.2f..%.2f drivable %.2f wall %.2f | "
                        "right legal %.2f kerb %.2f..%.2f drivable %.2f wall %.0f\n",
                        st.s, left.legal, left.kerb.inner, left.kerb.outer, left.drivable, left.wall,
                        right.legal, right.kerb.inner, right.kerb.outer, right.drivable, right.wall);
        Require(Near(left.legal, 6.0f, 0.05f) && Near(right.legal, 6.0f, 0.05f), "legal edges at the road's edges");
        Require(left.kerb.Present() && Near(left.kerb.outer, 7.2f, 0.05f) && left.kerb.surface == kerbId &&
                right.kerb.Present() && Near(right.kerb.outer, 7.0f, 0.05f), "kerb bands and their surface");
        Require(Near(left.kerb.height, 0.02f, 0.005f) && Near(right.kerb.height, 0.02f, 0.005f),
                "kerb height above the road");
        Require(Near(left.drivable, 20.0f, 0.05f) && Near(left.wall, 20.0f, 0.05f), "left ends at the wall");
        Require(Near(right.drivable, 25.0f, 0.05f) && right.wall >= Sector4::TrackSide::k_noWall,
                "right ends where the ground does, with no wall");
    }
    Require(checked > 70, "start straight stations checked");
}

void TestLoadAndLines()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "FoxTrackNavTests";
    fs::create_directories(dir);
    const Sector4::TrackSource circuit = ProbeCircuit();
    const auto write = [&](const std::string& name, const std::string& body) {
        std::ofstream(dir / name) << body;
        return (dir / name).string();
    };
    std::string points = "[", lateral = "[", speed = "[";
    for (size_t i = 0; i < circuit.main.points.size(); ++i)
    {
        const XMFLOAT3& p = circuit.main.points[i];
        points += (i ? "," : "") + std::string("[") + std::to_string(p.x) + "," + std::to_string(p.y) + "," + std::to_string(p.z) + "]";
        lateral += (i ? ",-2" : "-2");
        speed += (i ? ",50" : "50");
    }
    points += "]";
    lateral += "]";
    speed += "]";
    // Pit lane: 4 m right of the start straight from x 50 to 250.
    const std::string pit = R"("pitLane": { "points": [[50, 0, -4], [150, 0, -4], [250, 0, -4]] })";
    const std::string good = write("good.json", R"({ "format": "FoxTrack", "version": 1, "name": "Probe", "main": { "points": )" +
                                   points + " }, " + pit + R"(, "lines": { "fastest": { "lateral": )" + lateral +
                                   R"(, "speed": )" + speed + " } } }");
    Sector4::TrackNav nav;
    std::string error;
    Require(nav.Load(good, &error), error.c_str());
    const Sector4::TrackReferenceLine* line = nav.Line("fastest");
    Require(nav.Name() == "Probe" && line && line->lateral.size() == nav.Main().Stations().size() &&
            Near(line->lateral[10], -2.0f, 1.0e-4f) && Near(line->speed[10], 50.0f, 1.0e-4f),
            "reference line resampled per station");
    Require(nav.PitLane() && Near(nav.PitLeave(), 50.0f, 0.1f) && Near(nav.PitJoin(), 250.0f, 0.1f) &&
            Near(nav.PitLane()->Length(), 200.0f, 0.1f) && !nav.PitLane()->Closed(),
            "pit lane leaves and joins the main loop where it projects");

    const auto expectError = [&](const std::string& body, const char* key) {
        Sector4::TrackNav bad;
        std::string message;
        const bool loaded = bad.Load(write("bad.json", body), &message);
        std::printf("  %s\n", message.c_str());
        Require(!loaded && message.find(key) != std::string::npos, "invalid track file is rejected with its key");
    };
    expectError(R"({ "format": 123, "version": 1, "main": { "points": [] } })", "format");
    expectError(R"({ "format": "FoxTrack", "version": 2, "main": { "points": [] } })", "version");
    expectError(R"({ "format": "FoxTrack", "version": 1, "main": { "points": [[0,0,0],[1,0,0],[1,0,1]] } })", "main.points");
    expectError(R"({ "format": "FoxTrack", "version": 1, "main": { "points": )" + points + R"(, "right": [[1,0,0]] } })",
                "main.right");
    expectError(R"({ "format": "FoxTrack", "version": 1, "main": { "points": )" + points +
                R"( }, "lines": { "x": { "lateral": [1, 2] } } })", "lines.x.lateral");
    expectError(R"({ "format": "FoxTrack", "version": 1, "main": { "points": )" + points + R"( }, "extra": 1 })", "extra");
    expectError(R"({ "format": "FoxTrack", "version": 1, "main": { "points": )" + points +
                R"( }, "pitLane": { "points": [[0,0,0],[0,0,0]] } })", "pitLane");

    // SurfaceTable::Load rejects non-string format without throwing.
    {
        SE::SurfaceTable badSurface;
        std::string message;
        Require(!badSurface.Load(write("bad_surface.json", R"({ "format": 123, "version": 1, "surfaces": {} })"), &message) &&
                message.find("format") != std::string::npos, "non-string surface format is rejected");
    }

    // 4-station closed track (shorter than the curvature window).
    {
        Sector4::TrackSource tiny;
        tiny.main.points = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 }, { 0, 0, 1 } };
        Sector4::TrackNav tinyNav;
        Require(tinyNav.Build(tiny, &error) && tinyNav.Main().Stations().size() == 4, "4-station closed track builds");
    }

    // Build validates array lengths and pit lane directly.
    {
        Sector4::TrackSource bad = circuit;
        bad.main.right = { { 1, 0, 0 } };
        Require(!nav.Build(bad, &error) && error.find("main.right") != std::string::npos, "Build rejects mismatched right");
        bad = circuit;
        bad.pitLane = Sector4::TrackSourcePath { { { 0, 0, 0 } } };
        Require(!nav.Build(bad, &error) && error.find("pitLane") != std::string::npos, "Build rejects 1-point pitLane");
        bad = circuit;
        bad.lines.push_back({ "x", { 0.0f }, {} });
        Require(!nav.Build(bad, &error) && error.find("lines.x.lateral") != std::string::npos, "Build rejects mismatched line");
    }

    // Same-direction double-apex corner split across origin (s = 0) wrap-merges.
    {
        Turtle t;
        t.Straight(12.0f);
        t.Arc(90.0f, 30.0f);
        t.Straight(100.0f);
        t.Arc(90.0f, 30.0f);
        t.Straight(24.0f);
        t.Arc(90.0f, 30.0f);
        t.Straight(100.0f);
        t.Arc(90.0f, 30.0f);
        t.Straight(12.0f);
        t.Close();
        Sector4::TrackSource src;
        src.main.points = t.points;
        Sector4::TrackNav wrapNav;
        Require(wrapNav.Build(src, &error) && wrapNav.Corners().size() == 2,
                "same-direction corners separated by a short straight across origin wrap-merge");
    }
    fs::remove_all(dir);
}

} // namespace

int main()
{
    std::puts("stations and corners:"); TestStationsAndCorners();
    std::puts("projection:");          TestProjection();
    std::puts("probe:");               TestProbe();
    std::puts("load and lines:");      TestLoadAndLines();
    std::puts("TrackNavTests: all groups passed");
    return 0;
}
