#include "AI/AIDriver.h"
#include "AI/RacingLine.h"
#include "AI/TrackNav.h"
#include "AI/Traffic.h"
#include "AI/VehicleEnvelope.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Physics/Vehicle/Vehicle.h"
#include "Engine/Physics/Vehicle/VehicleDesc.h"
#include "Track/RacingLineAssist.h"
#include <algorithm>
#include <memory>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

using namespace DirectX;

namespace {

void Require(bool value, const char* message)
{
    if (value)
        return;
    std::printf("FAILED: %s\n", message);
    std::exit(1);
}

constexpr const char* k_vehiclePath = "Assets/Vehicles/Porsche911GT3R/vehicle.json";
constexpr float k_pi = 3.14159265f;

SE::VehicleDesc LoadPorsche()
{
    SE::VehicleDesc desc;
    std::string error;
    Require(SE::LoadVehicleDesc(k_vehiclePath, desc, &error), error.c_str());
    return desc;
}

float Seconds(std::chrono::steady_clock::time_point since)
{
    return std::chrono::duration<float>(std::chrono::steady_clock::now() - since).count();
}

// Stadium: two straights of `straight` m joined by half circles of `radius`,
// driven clockwise seen from above (right-hand corners), legal half width w.
Sector4::TrackNav Stadium(float straight, float radius, float halfWidth)
{
    Sector4::TrackSource source;
    source.name = "stadium";
    auto& points = source.main.points;
    const float step = 4.0f;
    // Start mid first straight heading +Z at x = -radius, the loop turning right (toward +X).
    for (float z = 0.0f; z < straight * 0.5f; z += step)
        points.push_back({ -radius, 0.0f, z });
    for (float a = 0.0f; a < k_pi; a += step / radius)
        points.push_back({ -radius * cosf(a), 0.0f, straight * 0.5f + radius * sinf(a) });
    for (float z = straight * 0.5f; z > -straight * 0.5f; z -= step)
        points.push_back({ radius, 0.0f, z });
    for (float a = 0.0f; a < k_pi; a += step / radius)
        points.push_back({ radius * cosf(a), 0.0f, -straight * 0.5f - radius * sinf(a) });
    for (float z = -straight * 0.5f; z < 0.0f; z += step)
        points.push_back({ -radius, 0.0f, z });
    source.main.widths.assign(points.size(), { halfWidth, halfWidth, halfWidth + 3.0f, halfWidth + 3.0f, 1.0e4f, 1.0e4f });
    Sector4::TrackNav nav;
    std::string error;
    Require(nav.Build(source, &error), error.c_str());
    return nav;
}

struct Segment
{
    float length;  // straight, m (0 for an arc)
    float radius;  // arc, m
    float degrees; // arc turn, + = right
};

// A closed circuit from straights and arcs, driven from (x0, 0, 0) heading +Z.
Sector4::TrackNav Circuit(const char* name, const std::vector<Segment>& segments, float x0, float halfWidth)
{
    Sector4::TrackSource source;
    source.name = name;
    auto& points = source.main.points;
    float x = x0, z = 0.0f, heading = 0.0f;
    const float step = 2.0f;
    for (const Segment& segment : segments)
    {
        const float length = segment.length > 0.0f ? segment.length : segment.radius * fabsf(segment.degrees) * k_pi / 180.0f;
        const float turn = segment.length > 0.0f ? 0.0f : (segment.degrees > 0.0f ? 1.0f : -1.0f) / segment.radius;
        for (float d = 0.0f; d < length - 1e-3f;)
        {
            points.push_back({ x, 0.0f, z });
            const float h = (std::min)(step, length - d);
            const float mid = heading + 0.5f * turn * h;
            x += sinf(mid) * h;
            z += cosf(mid) * h;
            heading += turn * h;
            d += h;
        }
    }
    Require(fabsf(x - x0) < 0.5f && fabsf(z) < 0.5f, "the circuit closes");
    source.main.widths.assign(points.size(), { halfWidth, halfWidth, halfWidth + 3.0f, halfWidth + 3.0f, 1.0e4f, 1.0e4f });
    Sector4::TrackNav nav;
    std::string error;
    Require(nav.Build(source, &error), error.c_str());
    return nav;
}

// The 300 x 80 m stadium with an S-bend in its back straight (left 35, right
// 70, left 35 degrees on R 30: the road steps 11 m sideways and back, more
// than its width).
Sector4::TrackNav ChicaneCircuit(float halfWidth)
{
    const float chicane = 4.0f * 30.0f * sinf(35.0f * k_pi / 180.0f); // forward extent of the S
    return Circuit("chicane",
                   { { 150.0f, 0.0f, 0.0f }, { 0.0f, 40.0f, 180.0f }, { 60.0f, 0.0f, 0.0f },
                     { 0.0f, 30.0f, -35.0f }, { 0.0f, 30.0f, 70.0f }, { 0.0f, 30.0f, -35.0f },
                     { 240.0f - chicane, 0.0f, 0.0f }, { 0.0f, 40.0f, 180.0f }, { 150.0f, 0.0f, 0.0f } },
                   -40.0f, halfWidth);
}

// Fast esses on the front straight: two S-bends of 25 degree arcs on R 120
// (left-right-left, then right-left-right; the road swings 22 m sideways and
// back) at the cornering limit around 190 km/h, between two R 80 hairpins.
Sector4::TrackNav EssesCircuit(float halfWidth)
{
    const float s = 4.0f * 120.0f * sinf(25.0f * k_pi / 180.0f); // forward extent of one S
    const float back = 300.0f + 2.0f * s + 200.0f;
    return Circuit("esses",
                   { { 300.0f, 0.0f, 0.0f },
                     { 0.0f, 120.0f, -25.0f }, { 0.0f, 120.0f, 50.0f }, { 0.0f, 120.0f, -25.0f },
                     { 0.0f, 120.0f, 25.0f }, { 0.0f, 120.0f, -50.0f }, { 0.0f, 120.0f, 25.0f },
                     { 200.0f, 0.0f, 0.0f }, { 0.0f, 80.0f, 180.0f }, { back, 0.0f, 0.0f }, { 0.0f, 80.0f, 180.0f } },
                   -80.0f, halfWidth);
}

const Sector4::VehicleEnvelope& Envelope()
{
    static Sector4::VehicleEnvelope envelope;
    static bool measured = false;
    if (!measured)
    {
        std::string error;
        const auto start = std::chrono::steady_clock::now();
        Require(Sector4::MeasureVehicleEnvelope(LoadPorsche(), envelope, &error), error.c_str());
        std::printf("  measured in %.1f s: top %.1f km/h, half track %.2f, half width %.2f, load exponent %.2f\n",
                    Seconds(start), envelope.topSpeed * 3.6f, envelope.halfTrack, envelope.halfWidth,
                    envelope.loadExponent);
        measured = true;
    }
    return envelope;
}

// The measured envelope matches the car's own launch, braking and skidpad
// results (VehicleTests): 0-100 ~4.1 s, 100-0 ~23 m, 1.56 g at 92 km/h on
// R 40, 1.86 g at 219 km/h on R 200, top speed ~285 km/h.
void TestEnvelope()
{
    const std::atomic<bool> cancel{ true };
    Sector4::VehicleEnvelope none;
    const auto cancelled = std::chrono::steady_clock::now();
    Require(!Sector4::MeasureVehicleEnvelope(LoadPorsche(), none, nullptr, &cancel) && Seconds(cancelled) < 1.0f,
            "a cancelled measurement ends at once");
    const Sector4::VehicleEnvelope& e = Envelope();
    for (float kmh : { 30.0f, 60.0f, 100.0f, 150.0f, 200.0f, 250.0f })
        std::printf("  %3.0f km/h: lateral %.2f g, accel %.2f g, brake %.2f g\n", kmh, e.Lateral(kmh / 3.6f) / 9.81f,
                    e.Accel(kmh / 3.6f) / 9.81f, e.Brake(kmh / 3.6f) / 9.81f);
    Require(e.topSpeed * 3.6f > 270.0f && e.topSpeed * 3.6f < 295.0f, "top speed as in the launch test");
    Require(fabsf(e.Lateral(92.0f / 3.6f) / 9.81f - 1.56f) < 0.12f, "lateral limit at 92 km/h matches the R 40 skidpad");
    Require(fabsf(e.Lateral(219.0f / 3.6f) / 9.81f - 1.86f) < 0.15f, "lateral limit at 219 km/h matches the R 200 skidpad");
    Require(e.Lateral(250.0f / 3.6f) > e.Lateral(60.0f / 3.6f) + 3.0f, "downforce raises the limit with speed");
    Require(e.Accel(30.0f / 3.6f) > 6.0f && e.Accel(250.0f / 3.6f) < 1.5f, "traction-limited launch, drag-limited top end");
    // 100-0 from the curve: integrate v dv / a.
    float distance = 0.0f;
    for (float v = 0.05f; v < 100.0f / 3.6f; v += 0.1f)
        distance += v * 0.1f / e.Brake(v);
    std::printf("  100-0 from the envelope: %.1f m\n", distance);
    Require(distance > 20.0f && distance < 27.0f, "braking curve matches the 100-0 test");
}

// Constant-radius corner: the speed limit is sqrt(lateral(v) R).
void TestSpeedProfileOnCircle()
{
    const Sector4::VehicleEnvelope& e = Envelope();
    Sector4::TrackSource source;
    source.name = "circle";
    const float radius = 100.0f;
    for (int i = 0; i < 200; ++i)
    {
        const float a = 2.0f * k_pi * i / 200.0f;
        source.main.points.push_back({ -radius * cosf(a), 0.0f, radius * sinf(a) });
    }
    Sector4::TrackNav nav;
    Require(nav.Build(source), "circle builds");
    std::vector<float> speed;
    std::vector<Sector4::LinePhase> phase;
    const std::vector<float> centre(nav.Main().Stations().size(), 0.0f);
    const float lap = Sector4::ComputeSpeedProfile(nav.Main(), centre, e, &speed, &phase);
    for (Sector4::LinePhase p : phase)
        Require(p == Sector4::LinePhase::Partial, "a circle holds the corner's speed on partial throttle all the way round");
    float v = 30.0f;
    for (int i = 0; i < 20; ++i)
        v = sqrtf(e.Lateral(v) * radius);
    std::printf("  R %.0f m: %.1f km/h (expected %.1f), lap %.2f s (expected %.2f)\n", radius, speed[10] * 3.6f,
                v * 3.6f, lap, 2.0f * k_pi * radius / v);
    for (float s : speed)
        Require(fabsf(s - v) < 0.02f * v, "constant speed at the lateral limit round a circle");
    Require(fabsf(lap - 2.0f * k_pi * radius / v) < 0.02f * lap, "lap time is the circumference over that speed");
}

// By grip and upset, not vibration: a painted kerb and a 4 cm ridged rumble
// strip ride (the tire envelops the ridges), an 8 cm ridged kerb only gets
// clipped, a tall sausage kerb throws the car and is avoided.
void TestKerbClassification()
{
    const SE::VehicleDesc desc = LoadPorsche();
    SE::SurfaceProperties flat;
    flat.type = SE::SurfaceType::Kerb;
    flat.grip = 0.98f;
    flat.bumpAmplitude = 0.0002f;
    flat.bumpWavelength = 0.5f;
    flat.legal = false;
    SE::SurfaceProperties ridge = flat;
    ridge.bumpAmplitude = 0.04f;
    ridge.bumpWavelength = 0.2f;
    struct Case { const char* name; SE::SurfaceProperties surface; float height; Sector4::KerbUse expected; };
    const Case cases[] = { { "painted", flat, 0.01f, Sector4::KerbUse::Ride },
                           { "ridged", ridge, 0.04f, Sector4::KerbUse::Ride },
                           { "tall", ridge, 0.08f, Sector4::KerbUse::Touch },
                           { "sausage", flat, 0.12f, Sector4::KerbUse::Avoid } };
    for (const Case& c : cases)
    {
        const Sector4::KerbResponse r = Sector4::AssessKerb(desc, c.surface, c.height, 0.8f);
        std::printf("  %-8s load x%.2f, shake %.0f N, airborne %.3f s, yaw %.3f rad/s, grip x%.2f -> %s\n", c.name, r.maxLoadRatio,
                    r.loadShake, r.airborne, r.maxYawRate, r.gripRatio, Sector4::KerbUseName(r.use));
        Require(r.use == c.expected, "kerb classified as expected");
    }
}

// On a stadium the geometric line swings out-in-out with the apex mid-corner;
// the optimal line is the fastest of the three and the tight line the shortest.
void TestStadiumLines()
{
    const Sector4::VehicleEnvelope& e = Envelope();
    const Sector4::TrackNav nav = Stadium(300.0f, 40.0f, 6.0f);
    const Sector4::TrackPath& main = nav.Main();
    SE::SurfaceTable surfaces;
    Sector4::RacingLineSet set;
    std::string error;
    const auto start = std::chrono::steady_clock::now();
    Require(Sector4::ComputeRacingLines(nav, surfaces, LoadPorsche(), e, {}, set, &error), error.c_str());
    std::printf("  solved in %.1f s\n", Seconds(start));
    const std::vector<float> centre(main.Stations().size(), 0.0f);
    const float centreLap = Sector4::ComputeSpeedProfile(main, centre, e);
    const Sector4::RacingLine* optimal = set.Find("optimal");
    const Sector4::RacingLine* geometric = set.Find("geometric");
    const Sector4::RacingLine* tight = set.Find("tight");
    Require(optimal && geometric && tight, "three lines");
    const auto length = [&](const Sector4::RacingLine& line) {
        float total = 0.0f;
        const auto& st = main.Stations();
        for (size_t i = 0; i < st.size(); ++i)
        {
            const XMFLOAT3 a = main.Point(st[i].s, line.lateral[i]);
            const size_t j = (i + 1) % st.size();
            const XMFLOAT3 b = main.Point(st[j].s, line.lateral[j]);
            total += sqrtf((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
        }
        return total;
    };
    std::printf("  lap: centre %.2f s, geometric %.2f s (%.0f m), tight %.2f s (%.0f m), optimal %.2f s (%.0f m)\n",
                centreLap, geometric->lapTime, length(*geometric), tight->lapTime, length(*tight), optimal->lapTime,
                length(*optimal));
    Require(geometric->lapTime < centreLap - 0.3f, "the geometric line beats the centreline");
    Require(optimal->lapTime <= geometric->lapTime && optimal->lapTime <= tight->lapTime, "optimal is the fastest");
    Require(length(*tight) < length(*geometric), "the tight line is shorter");

    // First corner: from s = 150 (straight end) over the half circle (~126 m).
    const float cornerStart = 150.0f, cornerLength = k_pi * 40.0f;
    const float apexS = cornerStart + 0.5f * cornerLength;
    const float inside = set.upper[main.SegmentAt(apexS)];
    const float entry = geometric->LateralAt(main, cornerStart - 20.0f);
    const float apex = geometric->LateralAt(main, apexS);
    const float exitLateral = geometric->LateralAt(main, cornerStart + cornerLength + 20.0f);
    std::printf("  geometric: entry %.2f, apex %.2f (inside bound %.2f), exit %.2f\n", entry, apex, inside, exitLateral);
    Require(entry < -2.0f && exitLateral < -2.0f, "outside (left) before and after a right-hander");
    Require(apex > inside - 0.3f, "clips the inside at the apex");

    // The optimal line's apex is later than mid-corner: find where it is closest to the inside.
    float bestS = 0.0f, bestN = -1e9f;
    for (float s = cornerStart; s < cornerStart + cornerLength; s += 1.0f)
        if (optimal->LateralAt(main, s) > bestN)
        {
            bestN = optimal->LateralAt(main, s);
            bestS = s;
        }
    std::printf("  optimal apex at %.0f%% of the corner, min speed %.1f km/h\n",
                100.0f * (bestS - cornerStart) / cornerLength, optimal->SpeedAt(main, bestS) * 3.6f);

    // Driving phases: brake at the end of the straight, hold the corner's
    // speed on partial throttle mid-corner, full throttle down the next straight.
    const auto phaseAt = [&](float s) { return optimal->phase[main.SegmentAt(s)]; };
    std::printf("  phases: straight end %s, mid-corner %s, exit %s, mid-straight %s\n",
                Sector4::LinePhaseName(phaseAt(cornerStart - 10.0f)), Sector4::LinePhaseName(phaseAt(apexS)),
                Sector4::LinePhaseName(phaseAt(cornerStart + cornerLength + 20.0f)),
                Sector4::LinePhaseName(phaseAt(cornerStart + cornerLength + 75.0f)));
    Require(phaseAt(cornerStart - 10.0f) == Sector4::LinePhase::Brake, "brakes at the end of the straight");
    Require(phaseAt(apexS) == Sector4::LinePhase::Partial, "holds the corner's speed on partial throttle at the apex");
    Require(phaseAt(cornerStart + cornerLength + 20.0f) == Sector4::LinePhase::Throttle, "accelerates out of the corner");
    Require(phaseAt(cornerStart + cornerLength + 75.0f) == Sector4::LinePhase::Throttle, "accelerates down the straight");

    // Side-by-side lanes: neighbours a car's width plus clearance apart at
    // every station (where k cars fit), each fastest within its band.
    const auto& st = main.Stations();
    const float slot = 2.0f * e.halfWidth + Sector4::RacingLineOptions{}.laneClearance;
    for (int k = 2; k <= 3; ++k)
    {
        std::printf("  %d wide:", k);
        for (int lane = 0; lane < k; ++lane)
        {
            const Sector4::RacingLine* line = set.Lane(k, lane);
            Require(line != nullptr, "every lane is planned");
            std::printf(" lane %d %.2f s", lane, line->lapTime);
            if (lane == 0)
                continue;
            const Sector4::RacingLine* left = set.Lane(k, lane - 1);
            float closest = 1e9f;
            for (size_t i = 0; i < st.size(); ++i)
                closest = (std::min)(closest, line->lateral[i] - left->lateral[i]);
            Require(closest > slot - 0.05f, "neighbouring lanes keep a car's width apart");
        }
        std::printf("\n");
    }
    Require(set.Lane(2, 1)->lapTime < optimal->lapTime * 1.1f && set.Lane(2, 0)->lapTime < optimal->lapTime * 1.1f,
            "a lane is the optimal line shifted a car's width: within 10% of its pace");
    // Two-wide lanes hug the optimal line (average well within one car width
    // + clearance, and entering corners side by side rather than jumping across
    // to the opposite edge).
    for (int lane = 0; lane < 2; ++lane)
    {
        const Sector4::RacingLine* line = set.Lane(2, lane);
        float avgDelta = 0.0f;
        for (size_t i = 0; i < st.size(); ++i)
            avgDelta += fabsf(line->lateral[i] - optimal->lateral[i]) / static_cast<float>(st.size());
        const float entryDelta = fabsf(line->LateralAt(main, cornerStart - 20.0f) - optimal->LateralAt(main, cornerStart - 20.0f));
        std::printf("  lane2_%d |lat - optimal| avg=%.2f m, entry=%.2f m (slot %.2f m)\n", lane, avgDelta, entryDelta, slot);
        Require(avgDelta <= slot + 0.5f && entryDelta <= slot + 1.8f, "two-wide lane stays side by side with optimal");
    }

    // Cover lines: inside (right) through the braking zone of each corner,
    // a car's width from the inside bound, costing little over the optimal line.
    for (int number = 1; number <= 2; ++number)
    {
        const Sector4::RacingLine* cover = set.Cover(number);
        Require(cover != nullptr, "each braked corner has a cover line");
        const float brakeS = number == 1 ? cornerStart - 10.0f : cornerStart + cornerLength + 300.0f - 10.0f;
        const float lateral = cover->LateralAt(main, brakeS);
        const float bound = set.upper[main.SegmentAt(brakeS)];
        std::printf("  cover T%d: %.2f s (+%.2f), lateral %.2f at the braking point (inside bound %.2f), apex %.2f\n",
                    number, cover->lapTime, cover->lapTime - optimal->lapTime, lateral, bound,
                    cover->LateralAt(main, brakeS + 10.0f + 0.6f * cornerLength));
        Require(lateral > bound - 2.0f * e.halfWidth - Sector4::RacingLineOptions{}.laneClearance - 0.05f, "covers the inside under braking");
        Require(cover->lapTime < optimal->lapTime + 0.4f, "a cover costs little");
    }

    const std::string path = (std::filesystem::temp_directory_path() / "FoxRacingLineTests" / "lines.json").string();
    set.key = "test-key";
    Sector4::SaveRacingLines(path, set);
    Sector4::RacingLineSet loaded;
    Require(Sector4::LoadRacingLines(path, "test-key", main.Stations().size(), loaded), "lines load");
    Require(loaded.lines.size() == set.lines.size() && fabsf(loaded.Find("optimal")->lapTime - optimal->lapTime) < 1e-4f &&
                loaded.Find("optimal")->phase == optimal->phase,
            "lines round-trip");
    for (size_t i = 0; i < set.lines.size(); ++i)
        Require(loaded.lines[i].lateral == set.lines[i].lateral && loaded.lines[i].speed == set.lines[i].speed,
                "a cached line drives like the one just solved");
    Require(!Sector4::LoadRacingLines(path, "other-key", main.Stations().size(), loaded), "a stale key is rejected");
}

// The AI driver takes the car round a circuit from a standing start on its
// own physics: timed laps close to the planned lap time, on the line, inside
// the track limits.
struct DriveResult
{
    float planned = 0.0f;
    std::vector<float> laps;
    std::vector<float> lineErrors; // max off the line per timed lap
    float maxLineError = 0.0f;
    float maxLateral = 0.0f;
    float maxBetaDeg = 0.0f;
    bool recovered = false;        // was recovering at some point (and drove on)
    int mistakes = 0;
};

// `mistake` is queued as the first timed lap starts (optional explicit `corner` number).
DriveResult DriveLaps(Sector4::TrackNav circuit, const Sector4::DriverProfile& profile,
                      Sector4::DriverMistake mistake = Sector4::DriverMistake::None, float severity = 0.0f,
                      int corner = 0, int* armedCornerOut = nullptr)
{
    const Sector4::VehicleEnvelope& e = Envelope();
    auto nav = std::make_shared<Sector4::TrackNav>(std::move(circuit));
    const Sector4::TrackPath& main = nav->Main();
    auto set = std::make_shared<Sector4::RacingLineSet>();
    std::string error;
    Require(Sector4::ComputeRacingLines(*nav, SE::SurfaceTable(), LoadPorsche(), e, {}, *set, &error), error.c_str());
    const Sector4::RacingLine* optimal = set->Optimal();
    Require(optimal != nullptr, "an optimal line");

    SE::PhysicsWorld world;
    world.AddStaticBox(SE::OBB::FromAABB({ -1500.0f, -1.0f, -1500.0f }, { 1500.0f, 0.0f, 1500.0f }), 1.0f, 0.0f);
    SE::TransformComponent transform;
    SE::RigidBodyComponent body;
    SE::Vehicle car;
    const float startS = 5.0f;
    const Sector4::TrackStation start = main.Sample(startS);
    transform.position = main.Point(startS, optimal->LateralAt(main, startS));
    transform.eulerDeg = { 0.0f, atan2f(start.forward.x, start.forward.z) * 180.0f / k_pi, 0.0f };
    Require(car.Init(world, LoadPorsche(), &transform, &body, &error), error.c_str());
    Sector4::AIDriver driver(nav, profile);
    driver.SetLines(set);
    car.SetController(&driver);

    constexpr float k_dt = 1.0f / 120.0f;
    DriveResult result;
    result.planned = optimal->lapTime;
    float time = 0.0f, lapLineError = 0.0f;
    bool queued = false;
    while (time < 8.0f * optimal->lapTime && result.laps.size() < 3)
    {
        world.Step(k_dt);
        time += k_dt;
        const Sector4::DriverState& state = driver.State();
        Require(state.status == Sector4::DriverStatus::Driving || state.status == Sector4::DriverStatus::Recovering,
                "keeps driving");
        result.recovered = result.recovered || state.status == Sector4::DriverStatus::Recovering;
        if (state.timing)
        {
            if (!queued && mistake != Sector4::DriverMistake::None)
                Require(driver.QueueMistake(mistake, severity, corner), "the mistake is queued");
            queued = true;
            if (armedCornerOut && *armedCornerOut == 0 && state.mistakeCorner > 0)
                *armedCornerOut = state.mistakeCorner;
            lapLineError = (std::max)(lapLineError, fabsf(state.lineError));
            result.maxLateral = (std::max)(result.maxLateral, fabsf(state.lateral));
            const auto bs = world.GetBodyState(car.GetBody());
            const XMVECTOR lv = XMVector3InverseRotate(XMLoadFloat3(&bs.linearVelocity), XMLoadFloat4(&bs.rotation));
            const float vFwd = XMVectorGetZ(lv), vLat = XMVectorGetX(lv);
            if (hypotf(vFwd, vLat) > 5.0f)
                result.maxBetaDeg = (std::max)(result.maxBetaDeg, fabsf(atan2f(vLat, (std::max)(fabsf(vFwd), 0.5f))) * 180.0f / k_pi);
        }
        if (state.laps > static_cast<int>(result.laps.size()))
        {
            result.laps.push_back(state.lastLap);
            result.lineErrors.push_back(lapLineError);
            result.maxLineError = (std::max)(result.maxLineError, lapLineError);
            lapLineError = 0.0f;
        }
    }
    result.mistakes = driver.State().mistakes;
    car.SetController(nullptr);
    std::printf("    planned %.2f s; laps", result.planned);
    for (float lap : result.laps)
        std::printf(" %.2f", lap);
    std::printf(" s; max off the line");
    for (float lineError : result.lineErrors)
        std::printf(" %.2f", lineError);
    std::printf(" m; max off the centre %.2f m; max |beta| %.1f deg%s\n",
                result.maxLateral, result.maxBetaDeg, result.recovered ? "; recovered" : "");
    return result;
}

void RequireClean(const DriveResult& result, float halfWidth)
{
    Require(result.laps.size() == 3, "three timed laps");
    for (float lap : result.laps)
        Require(fabsf(lap - result.planned) < 0.03f * result.planned, "laps within 3% of the plan");
    Require(result.maxLineError < 1.0f, "follows the line within 1 m");
    Require(result.maxLateral < halfWidth, "stays inside the track limits");
    Require(!result.recovered, "never needs to recover");
}

void TestDriver()
{
    constexpr float k_halfWidth = 6.0f;
    std::printf("  chicane circuit:\n");
    RequireClean(DriveLaps(ChicaneCircuit(k_halfWidth), {}), k_halfWidth);
    std::printf("  esses circuit:\n");
    RequireClean(DriveLaps(EssesCircuit(k_halfWidth), {}), k_halfWidth);
}

// Personality: a driver weak in slow corners loses time there and only there;
// smooth and aggressive inputs both stay clean.
void TestPersonality()
{
    constexpr float k_halfWidth = 6.0f;
    std::printf("  default:\n");
    const DriveResult base = DriveLaps(ChicaneCircuit(k_halfWidth), {});
    std::printf("  weak in slow corners:\n");
    Sector4::DriverProfile weak;
    weak.corners.slow = 0.85f;
    const DriveResult slow = DriveLaps(ChicaneCircuit(k_halfWidth), weak);
    Require(slow.laps.size() == 3 && !slow.recovered && slow.maxLineError < 1.0f, "a weaker driver stays clean");
    Require(slow.laps.back() > base.laps.back() * 1.01f, "weak in slow corners: slower");
    std::printf("  aggressive:\n");
    Sector4::DriverProfile aggressive;
    aggressive.smoothness = 0.0f;
    const DriveResult quick = DriveLaps(ChicaneCircuit(k_halfWidth), aggressive);
    RequireClean(quick, k_halfWidth);
    std::printf("  smooth:\n");
    Sector4::DriverProfile smooth;
    smooth.smoothness = 1.0f;
    const DriveResult calm = DriveLaps(ChicaneCircuit(k_halfWidth), smooth);
    RequireClean(calm, k_halfWidth);
    std::printf("  inconsistent:\n");
    Sector4::DriverProfile varied;
    varied.consistency = 0.0f;
    varied.seed = 7;
    const DriveResult laps = DriveLaps(ChicaneCircuit(k_halfWidth), varied);
    Require(laps.laps.size() == 3 && !laps.recovered, "an inconsistent driver drives on");
    const float minLap = (std::min)({ laps.laps[0], laps.laps[1], laps.laps[2] });
    const float maxLap = (std::max)({ laps.laps[0], laps.laps[1], laps.laps[2] });
    Require(maxLap - minLap > 0.05f, "lap times vary");
}

// Mistakes: subtle time-loss mistakes cost lap time while staying cleanly on
// track; moderate limit-handling mistakes err realistically without flying into
// barriers; explicit corner targeting picks the requested corner.
void TestMistakes()
{
    constexpr float k_halfWidth = 6.0f;

    // 1. Everyday time-loss mistakes: cost lap time cleanly, never crash or leave track.
    const struct { Sector4::DriverMistake kind; int corner; } subtle[] = {
        { Sector4::DriverMistake::EarlyBrake,   0 }, // picks T1 automatically
        { Sector4::DriverMistake::MissedApex,   0 }, // picks T1 automatically
        { Sector4::DriverMistake::HesitantExit, 2 }, // exit of chicane onto straight
    };
    for (const auto& s : subtle)
    {
        int armed = 0;
        std::printf("  %s (sev 0.50, req T%d, clean time loss):\n", Sector4::DriverMistakeName(s.kind), s.corner);
        const DriveResult result = DriveLaps(ChicaneCircuit(k_halfWidth), {}, s.kind, 0.50f, s.corner, &armed);
        Require(result.laps.size() == 3, "drives on after subtle mistake");
        Require(result.mistakes == 1, "subtle mistake made once");
        Require(armed == (s.corner > 0 ? s.corner : 1), "arms on expected corner");
        Require(result.laps[0] > result.laps[2] + 0.05f, "subtle mistake costs lap time");
        Require(!result.recovered, "subtle mistake never causes a spin");
        Require(result.maxLateral < k_halfWidth + 0.5f, "subtle mistake stays on track");
        Require(result.lineErrors[2] < 1.0f, "clean again afterwards");
    }

    // 2. Limit-handling mistakes: moderate severity stays recoverable, high severity + low/no TC spins.
    struct MistakeCase
    {
        Sector4::DriverMistake kind;
        float severity;
        float minOffLine;
        float maxOffLine;
        int tcLevel;
        int corner;
        float minBetaDeg;
        bool expectRecover;
    };
    const MistakeCase cases[] = {
        { Sector4::DriverMistake::LateBrake,      0.50f, 1.0f,  7.0f, -1, 0,  0.0f, false },
        { Sector4::DriverMistake::Wide,           0.50f, 1.0f,  7.0f, -1, 0,  0.0f, false },
        { Sector4::DriverMistake::OverTrailBrake, 0.50f, 0.0f,  7.0f, -1, 0,  0.0f, false },
        { Sector4::DriverMistake::LiftOff,        0.50f, 0.6f,  8.5f, -1, 0,  3.0f, false },
        { Sector4::DriverMistake::PowerOversteer, 0.60f, 0.8f,  8.0f,  1, 0,  6.0f, false },
        { Sector4::DriverMistake::PowerOversteer, 0.95f, 2.0f, 20.0f,  0, 0, 35.0f, true  },
        { Sector4::DriverMistake::OffLine,        0.50f, 0.8f,  6.0f, -1, 0,  0.0f, false },
        { Sector4::DriverMistake::LateBrake,      0.50f, 1.0f,  7.0f, -1, 5,  0.0f, false },
    };
    float tc1CleanLap = 0.0f;
    for (const auto& c : cases)
    {
        int armed = 0;
        std::printf("  %s (sev %.2f, tc %d, req T%d):\n", Sector4::DriverMistakeName(c.kind), c.severity, c.tcLevel, c.corner);
        Sector4::DriverProfile profile;
        profile.tractionControl = c.tcLevel;
        const DriveResult result = DriveLaps(ChicaneCircuit(k_halfWidth), profile, c.kind, c.severity, c.corner, &armed);
        Require(result.laps.size() == 3, "drives on after mistake");
        Require(result.mistakes == 1, "mistake made once");
        Require(armed == (c.corner > 0 ? c.corner : 1), "arms on expected corner");
        Require(result.lineErrors[0] > c.minOffLine && result.lineErrors[0] < c.maxOffLine, "mistake error in bounds");
        std::printf("    lap time lost: %.3f s\n", result.laps[0] - result.laps[2]);
        Require(result.laps[0] > result.laps[2] - 0.02f, "a mistake gains no more than clean laps differ by");
        Require(result.lineErrors[2] < 1.0f, "clean again afterwards");
        Require(result.maxBetaDeg >= c.minBetaDeg, "slip angle reaches expected floor");
        Require(!c.expectRecover || result.recovered, "high-severity spin needs recovering");
        if (c.kind == Sector4::DriverMistake::PowerOversteer && c.tcLevel == 1)
            tc1CleanLap = result.laps[2];
    }

    // 3. Difficulty trade-off: high TC prevents power-on slide at the cost of clean-lap pace.
    std::printf("  power_oversteer with max TC (10):\n");
    Sector4::DriverProfile safeProfile;
    safeProfile.tractionControl = 10;
    const DriveResult safe = DriveLaps(ChicaneCircuit(k_halfWidth), safeProfile, Sector4::DriverMistake::PowerOversteer, 0.85f);
    Require(safe.laps.size() == 3, "high-TC driver finishes all laps");
    Require(!safe.recovered && safe.maxBetaDeg < 5.0f && safe.lineErrors[0] < 1.5f,
            "high TC prevents a power-on exit spin");
    Require(safe.laps[2] > tc1CleanLap + 1.0f, "high TC handholding costs clean-lap pace vs low TC");
}

// Traffic: several cars on one circuit, each an AI driver or parked with the
// brakes on, sharing one Traffic. Car-to-car contacts are counted.
struct TrafficCarSetup
{
    float startS = 5.0f;
    bool parked = false;
    float lateral = 0.0f;           // m right of the line (parked or absolute: centreline)
    bool absolute = false;
    Sector4::DriverProfile profile;
};

struct TrafficCarResult
{
    std::vector<float> laps;
    float minGap = 1.0e9f;          // m of clear road to the car ahead in its path, while it had one
    bool followed = false, passed = false;
    bool attacked = false, alongside = false, overtook = false;
    float passS = -1.0f;
    bool covered = false, conceded = false, blocked = false, squeezed = false;
    bool cutback = false, outside = false, inside = false;
    float wake = 0.0f, diveOffset = 0.0f;
    int firstCornerSides = 3;       // fewest cars side by side with it from the first corner's turn-in to its apex (first lap)
    float laneShare = 1.0f;         // lowest target speed over its lane's planned speed while side by side and held back, no car ahead in its path
    float offTrack = 0.0f;          // m furthest its centre went past the legal edge
    int commits = 0, overtakes = 0; // attack moves started, cars passed (from behind to a car length ahead)
    bool recovered = false;
};

class Parked final : public SE::VehicleController
{
public:
    void Drive(SE::Vehicle&, const SE::PhysicsWorld&, float, SE::VehicleInput& input) override
    {
        input = { 0.0f, 1.0f, 0.0f, 1.0f };
    }
};

// Car-to-car contacts: every one, and the hits among them (closing faster
// than k_rubSpeed along the contact normal; slower is rubbing, which racing allows).
class CarContacts final : public SE::PhysicsStepListener
{
public:
    static constexpr float k_rubSpeed = 1.5f; // m/s
    std::vector<SE::BodyHandle> bodies;
    int count = 0, hits = 0;
    float hardest = 0.0f;
    void OnPhysicsStep(SE::PhysicsWorld&, float) override {}
    void OnPhysicsContact(SE::PhysicsWorld&, const SE::PhysicsContact& contact) override
    {
        const auto isCar = [this](SE::BodyHandle b) { return std::find(bodies.begin(), bodies.end(), b) != bodies.end(); };
        if (!isCar(contact.bodyA) || !isCar(contact.bodyB))
            return;
        ++count;
        const auto& v = contact.relativeVelocity;
        const auto& n = contact.normal;
        const float closing = fabsf(v.x * n.x + v.y * n.y + v.z * n.z);
        hardest = (std::max)(hardest, closing);
        if (closing > k_rubSpeed)
            ++hits;
    }
};

// Runs until car 0 has driven `laps` timed laps (or 6 planned laps of time).
// `contactsOut` gets the hits (rubbing is not counted).
std::vector<TrafficCarResult> DriveTraffic(Sector4::TrackNav circuit, const std::vector<TrafficCarSetup>& setups,
                                           int laps, int* contactsOut)
{
    const Sector4::VehicleEnvelope& e = Envelope();
    auto nav = std::make_shared<Sector4::TrackNav>(std::move(circuit));
    const Sector4::TrackPath& main = nav->Main();
    auto set = std::make_shared<Sector4::RacingLineSet>();
    std::string error;
    Require(Sector4::ComputeRacingLines(*nav, SE::SurfaceTable(), LoadPorsche(), e, {}, *set, &error), error.c_str());
    const Sector4::RacingLine* optimal = set->Optimal();
    Require(optimal != nullptr, "an optimal line");

    SE::PhysicsWorld world;
    world.AddStaticBox(SE::OBB::FromAABB({ -1500.0f, -1.0f, -1500.0f }, { 1500.0f, 0.0f, 1500.0f }), 1.0f, 0.0f);
    auto traffic = std::make_shared<Sector4::Traffic>(nav);
    const size_t n = setups.size();
    std::vector<SE::TransformComponent> transforms(n);
    std::vector<SE::RigidBodyComponent> bodies(n);
    std::vector<std::unique_ptr<SE::Vehicle>> cars;
    std::vector<std::unique_ptr<Sector4::AIDriver>> drivers;
    Parked parked;
    CarContacts contacts;
    std::vector<const SE::Vehicle*> trafficCars;
    for (size_t i = 0; i < n; ++i)
    {
        const TrafficCarSetup& setup = setups[i];
        const Sector4::TrackStation start = main.Sample(setup.startS);
        const float line = setup.parked || setup.absolute ? 0.0f : optimal->LateralAt(main, setup.startS);
        transforms[i].position = main.Point(setup.startS, line + setup.lateral);
        transforms[i].eulerDeg = { 0.0f, atan2f(start.forward.x, start.forward.z) * 180.0f / k_pi, 0.0f };
        cars.push_back(std::make_unique<SE::Vehicle>());
        Require(cars.back()->Init(world, LoadPorsche(), &transforms[i], &bodies[i], &error), error.c_str());
        contacts.bodies.push_back(cars.back()->GetBody());
        trafficCars.push_back(cars.back().get());
        if (setup.parked)
        {
            drivers.push_back(nullptr);
            cars.back()->SetController(&parked);
            continue;
        }
        drivers.push_back(std::make_unique<Sector4::AIDriver>(nav, setup.profile));
        drivers.back()->SetLines(set);
        drivers.back()->SetTraffic(traffic);
        cars.back()->SetController(drivers.back().get());
    }
    traffic->SetVehicles(trafficCars);
    world.AddStepListener(&contacts);

    constexpr float k_dt = 1.0f / 120.0f;
    std::vector<TrafficCarResult> results(n);
    // Distance driven along the track (unwrapped) and who is ahead of whom by
    // more than a car length (+1), within one (0) or behind (-1).
    std::vector<float> progress(n), lastS(n);
    for (size_t i = 0; i < n; ++i)
        lastS[i] = progress[i] = setups[i].startS;
    std::vector<std::vector<int>> order(n, std::vector<int>(n, 0));
    std::vector<Sector4::RaceMove> lastMove(n, Sector4::RaceMove::None);
    const Sector4::TrackCorner* first = nav->Corners().empty() ? nullptr : &nav->Corners().front();
    float time = 0.0f;
    while (time < 6.0f * optimal->lapTime && static_cast<int>(results[0].laps.size()) < laps)
    {
        world.Step(k_dt);
        time += k_dt;
        for (size_t i = 0; i < n; ++i)
        {
            if (!drivers[i])
                continue;
            const Sector4::DriverState& state = drivers[i]->State();
            progress[i] += main.Delta(lastS[i], state.s);
            lastS[i] = state.s;
        }
        for (size_t i = 0; i < n; ++i)
        {
            if (!drivers[i])
                continue;
            const Sector4::DriverState& state = drivers[i]->State();
            auto& result = results[i];
            result.wake = (std::max)(result.wake, cars[i]->GetTelemetry().wake);
            const Sector4::RacePlan& race = state.race;
            const bool attack = race.move == Sector4::RaceMove::Inside || race.move == Sector4::RaceMove::Outside ||
                                race.move == Sector4::RaceMove::Cutback || race.move == Sector4::RaceMove::Divebomb;
            const bool attacking = lastMove[i] == Sector4::RaceMove::Inside || lastMove[i] == Sector4::RaceMove::Outside ||
                                   lastMove[i] == Sector4::RaceMove::Cutback || lastMove[i] == Sector4::RaceMove::Divebomb;
            if (attack && !attacking)
                ++result.commits;
            lastMove[i] = race.move;
            for (size_t j = 0; j < n; ++j)
            {
                if (j == i || !drivers[j])
                    continue;
                const float ahead = progress[i] - progress[j];
                const int now = ahead > 5.0f ? 1 : (ahead < -5.0f ? -1 : 0);
                if (now == 1 && order[i][j] == -1)
                    ++result.overtakes;
                if (now != 0)
                    order[i][j] = now;
            }
            if (first && progress[i] < main.Length() && main.Delta(first->start, state.s) >= 0.0f &&
                main.Delta(state.s, first->apex) >= 0.0f)
                result.firstCornerSides = (std::min)(result.firstCornerSides, race.sideBySide);
            // Held back (the target below the car's speed) under its lane's
            // plan, with no car ahead in its path.
            if (race.sideBySide >= 2 && state.gap < 0.0f && state.targetSpeed < cars[i]->GetTelemetry().speed)
                if (const Sector4::RacingLine* lane = set->Find(race.line))
                {
                    result.laneShare = (std::min)(result.laneShare, state.targetSpeed / (std::max)(lane->SpeedAt(main, state.s), 1.0f));
                }
            const Sector4::TrackStation station = main.Sample(state.s);
            result.offTrack = (std::max)({ result.offTrack, state.lateral - station.Side(Sector4::TrackSideIndex::Right).legal,
                                           -state.lateral - station.Side(Sector4::TrackSideIndex::Left).legal });
            result.recovered |= state.status == Sector4::DriverStatus::Recovering;
            result.attacked |= race.move == Sector4::RaceMove::Attack && race.chance > 0.0f;
            result.alongside |= result.attacked && state.traffic == Sector4::DriverTraffic::Alongside;
            result.covered |= race.move == Sector4::RaceMove::Cover && race.lateral > 0.5f;
            result.conceded |= race.move == Sector4::RaceMove::Concede;
            result.blocked |= race.move == Sector4::RaceMove::LateBlock;
            result.squeezed |= race.squeezing;
            result.inside |= race.move == Sector4::RaceMove::Inside && race.brakeOffset > 0.0f;
            result.outside |= race.move == Sector4::RaceMove::Outside && race.lateral < -0.5f;
            result.cutback |= race.move == Sector4::RaceMove::Cutback && race.lateral > 0.5f;
            if (race.move == Sector4::RaceMove::Divebomb)
                result.diveOffset = (std::max)(result.diveOffset, race.brakeOffset);
            if (n == 2 && i == 0 && drivers[1] && result.alongside && !result.overtook &&
                main.Delta(drivers[1]->State().s, state.s) > 6.0f)
            {
                result.overtook = true;
                result.passS = state.s;
            }
            Require(state.status == Sector4::DriverStatus::Driving || state.status == Sector4::DriverStatus::Recovering,
                    "keeps driving in traffic");
            if (state.gap >= 0.0f)
                results[i].minGap = (std::min)(results[i].minGap, state.gap);
            results[i].followed = results[i].followed || state.traffic == Sector4::DriverTraffic::Following;
            results[i].passed = results[i].passed || state.traffic == Sector4::DriverTraffic::Passing;
            if (state.laps > static_cast<int>(results[i].laps.size()))
                results[i].laps.push_back(state.lastLap);
        }
    }
    world.RemoveStepListener(&contacts);
    for (auto& car : cars)
        car->SetController(nullptr);
    *contactsOut = contacts.hits;
    std::printf("    planned %.2f s; %d car contacts, %d hits (hardest %.1f m/s)\n", optimal->lapTime, contacts.count,
                contacts.hits, contacts.hardest);
    for (size_t i = 0; i < n; ++i)
    {
        if (!drivers[i])
            continue;
        std::printf("    car %zu: laps", i);
        for (float lap : results[i].laps)
            std::printf(" %.2f", lap);
        std::printf(" s; min gap %.2f m%s%s; moves %d, overtakes %d; side by side at T1 %d; lane share %.2f; off %.2f m%s\n",
                    results[i].minGap < 1.0e8f ? results[i].minGap : -1.0f, results[i].followed ? "; followed" : "",
                    results[i].passed ? "; passed" : "", results[i].commits, results[i].overtakes,
                    results[i].firstCornerSides, results[i].laneShare, results[i].offTrack,
                    results[i].recovered ? "; recovered" : "");
    }
    return results;
}

void TestTraffic()
{
    constexpr float k_halfWidth = 6.0f;
    int contacts = 0;

    // A full-grip car starts 40 m behind a slower one: it catches it and
    // follows without touching when it has no appetite for a pass.
    std::printf("  following a slower car:\n");
    Sector4::DriverProfile slow;
    slow.grip = 0.85f;
    slow.braking = 0.85f;
    std::vector<TrafficCarSetup> follow(2);
    follow[0].startS = 5.0f;
    follow[0].profile.aggression = 0.0f;
    follow[1].startS = 45.0f;
    follow[1].profile = slow;
    follow[1].profile.aggression = 0.0f;
    const auto followed = DriveTraffic(ChicaneCircuit(k_halfWidth), follow, 3, &contacts);
    Require(contacts == 0, "the cars never touch");
    Require(followed[0].laps.size() == 3, "the follower drives its laps");
    Require(followed[0].followed, "the follower closes up and follows");
    Require(followed[0].minGap > 0.5f, "the follower keeps clear road to the car ahead");
    Require(!followed[1].laps.empty() && fabsf(followed[0].laps.back() - followed[1].laps.back()) < 0.5f,
            "stuck behind it, the follower laps at the slower car's pace");

    // A car stopped on the line on the straight after the chicane (and one at
    // the centre of the first straight): the driver goes round both, every lap.
    std::printf("  passing stopped cars:\n");
    std::vector<TrafficCarSetup> stopped(3);
    stopped[0].startS = 5.0f;
    stopped[1].startS = 480.0f;
    stopped[1].parked = true;
    stopped[2].startS = 90.0f;
    stopped[2].parked = true;
    {
        // Put the parked cars where the line runs, so they are in the way.
        Sector4::TrackNav probe = ChicaneCircuit(k_halfWidth);
        auto set = std::make_shared<Sector4::RacingLineSet>();
        std::string error;
        Require(Sector4::ComputeRacingLines(probe, SE::SurfaceTable(), LoadPorsche(), Envelope(), {}, *set, &error),
                error.c_str());
        stopped[1].lateral = set->Optimal()->LateralAt(probe.Main(), stopped[1].startS);
        stopped[2].lateral = set->Optimal()->LateralAt(probe.Main(), stopped[2].startS);
    }
    const auto passed = DriveTraffic(ChicaneCircuit(k_halfWidth), stopped, 3, &contacts);
    Require(contacts == 0, "the driver never touches the stopped cars");
    Require(passed[0].laps.size() == 3, "the driver laps past the stopped cars");
    Require(passed[0].passed, "the driver passes them");
}

void TestRacecraft()
{
    int contacts = 0;
    std::vector<TrafficCarSetup> pair(2);
    auto& challenger = pair[0].profile;
    auto& leader = pair[1].profile;
    std::printf("  slipstream on equal pace:\n");
    pair[0].startS = 2800.0f; // just out of the last turn; 1.58 km to the next
    pair[1].startS = 2818.0f;
    leader.aggression = 0.0f;
    challenger.aggression = 1.0f;
    const auto tow = DriveTraffic(Stadium(1600.0f, 60.0f, 6.0f), pair, 1, &contacts);
    std::printf("    peak wake %.2f, clear at s=%.1f m\n", tow[0].wake, tow[0].passS);
    // The first corner runs from s = 800 to 988: with no speed cap behind the
    // leader the challenger runs alongside it down the straight (neither lifts)
    // and the pair take the corner side by side, without contact.
    Require(tow[0].wake > 0.5f && tow[0].alongside && contacts == 0,
            "equal-pace cars: draw alongside in the tow down the straight and share the first corner");

    pair[0].startS = 5.0f;
    challenger.aggression = 0.9f;
    pair[1].startS = 45.0f;
    leader.aggression = 0.55f;
    leader.grip = leader.braking = 0.85f;
    leader.defence = 0.0f;
    std::printf("  against a yielding driver:\n");
    const auto race = DriveTraffic(ChicaneCircuit(6.0f), pair, 1, &contacts);
    Require(race[0].wake > 0.1f && race[0].overtook && race[1].conceded, "uses the tow and clears a moving rival");
    Require(contacts == 0 && !race[0].squeezed && race[0].diveOffset == 0.0f, "clean overtake without contact");

    std::printf("  contested hairpins:\n");
    leader.defence = 1.0f;
    const auto fight = DriveTraffic(ChicaneCircuit(6.0f), pair, 3, &contacts);
    Require(fight[1].covered && !fight[1].blocked, "covers the inside before braking");
    Require(contacts == 0 && fight[0].overtook, "clears a much slower defending rival without touching");

    // Equal cars, the leader defending: they race wheel to wheel without
    // hitting each other, and the attacker only commits to moves that it
    // predicts to complete.
    std::printf("  equal-pace defender:\n");
    {
        std::vector<TrafficCarSetup> equal(2);
        equal[0].startS = 5.0f;
        equal[0].profile.aggression = 0.9f;
        equal[1].startS = 18.0f;
        equal[1].profile.defence = 1.0f;
        const auto held = DriveTraffic(ChicaneCircuit(6.0f), equal, 3, &contacts);
        Require(contacts == 0, "an equal-pace duel without hits");
        Require(held[0].overtakes * 2 >= held[0].commits, "most committed moves complete");
        Require(held[1].laps.size() >= 2 && held[1].laps[1] < 23.03f + 2.5f, "racing each other, both keep racing pace");
    }

    std::printf("  low adherence:\n");
    leader.aggression = 1.0f;
    leader.adherence = 0.0f;
    const auto block = DriveTraffic(ChicaneCircuit(6.0f), pair, 1, &contacts);
    Require(block[1].blocked, "an aggressive defender blocks late");
    challenger.adherence = 0.0f;
    leader.defence = 0.0f;
    const auto dive = DriveTraffic(ChicaneCircuit(6.0f), pair, 1, &contacts);
    Require(dive[0].diveOffset <= 0.0f, "a divebomb brakes no later than its own line allows");

    std::printf("  overlapping starts:\n");
    pair[1].startS = pair[0].startS + 1.0f;
    pair[1].lateral = 3.3f;
    challenger = {};
    const auto squeeze = DriveTraffic(ChicaneCircuit(6.0f), pair, 1, &contacts);
    Require(squeeze[1].squeezed && !squeeze[0].squeezed, "only the aggressive leader squeezes");
    leader.squeeze = 0.0f;
    const auto room = DriveTraffic(ChicaneCircuit(6.0f), pair, 1, &contacts);
    Require(!room[1].squeezed, "squeezing can be disabled independently");

    std::printf("  five-car standing start:\n");
    std::vector<TrafficCarSetup> train(5);
    for (int i = 0; i < 5; ++i)
    {
        train[i].startS = 5.0f + 12.0f * i;
        train[i].profile.grip = 1.0f - 0.02f * i;
    }
    const auto pack = DriveTraffic(ChicaneCircuit(6.0f), train, 2, &contacts);
    int commits = 0, overtakes = 0;
    for (const auto& car : pack)
    {
        commits += car.commits;
        overtakes += car.overtakes;
    }
    std::printf("    %d moves, %d overtakes\n", commits, overtakes);
    Require(contacts == 0 && pack[0].laps.size() == 2, "a pack races without hitting each other");
    // Defenders cover the inside wherever it is open, so an attack into a covered
    // inside fails: two failed commits in a pack are the cost of fighting for it.
    Require(commits <= 2 * overtakes + 2, "committed moves in a pack mostly complete");

    // Three equal cars abreast on their three-wide lanes 300 m before a
    // hairpin: they brake and turn in side by side, each in its lane at its
    // lane's speed (nobody lifts much for the others), and stay on the track.
    std::printf("  three wide:\n");
    const Sector4::TrackNav wide = Stadium(600.0f, 40.0f, 6.0f);
    auto lines = std::make_shared<Sector4::RacingLineSet>();
    std::string error;
    Require(Sector4::ComputeRacingLines(wide, SE::SurfaceTable(), LoadPorsche(), Envelope(), {}, *lines, &error),
            error.c_str());
    std::vector<TrafficCarSetup> abreast(3);
    for (int i = 0; i < 3; ++i)
    {
        abreast[i].startS = 5.0f;
        abreast[i].absolute = true;
        abreast[i].lateral = lines->Lane(3, i)->LateralAt(wide.Main(), abreast[i].startS);
    }
    const auto three = DriveTraffic(wide, abreast, 1, &contacts);
    for (const auto& car : three)
    {
        Require(car.firstCornerSides == 3, "three wide from turn-in to the apex");
        Require(car.laneShare > 0.8f, "side by side, nobody lifts far below its lane's speed");
        Require(car.offTrack < 0.5f && !car.recovered, "nobody is pushed off the track");
    }

    // Wide track (16 m corridor): overtaking stays side by side with optimal
    // without jumping to the far side or overshooting under braking, and a
    // moderate-aggression car > 1 s back does not commit premature overtakes.
    std::printf("  wide track clean overtake:\n");
    {
        std::vector<TrafficCarSetup> widePair(2);
        widePair[0].startS = 5.0f;
        widePair[0].profile.aggression = 0.9f;
        widePair[1].startS = 35.0f;
        widePair[1].profile.grip = widePair[1].profile.braking = 0.88f;
        widePair[1].profile.defence = 0.7f;
        const auto res = DriveTraffic(ChicaneCircuit(8.0f), widePair, 2, &contacts);
        Require(contacts == 0, "wide-track overtake without contact");
        Require(res[0].overtakes >= 1 && res[0].offTrack < 0.5f && !res[0].recovered,
                "wide-track attacker completes pass cleanly on track");
        Require(res[1].offTrack < 0.5f && !res[1].recovered,
                "wide-track defender stays cleanly on track");
    }
    std::printf("  no overtake from > 1 s back on normal corners:\n");
    {
        std::vector<TrafficCarSetup> farPair(2);
        farPair[0].startS = 5.0f;
        farPair[0].profile.aggression = 0.55f;
        farPair[1].startS = 100.0f; // > 1.5 s ahead on ChicaneCircuit
        farPair[1].profile.aggression = 0.55f;
        const auto res = DriveTraffic(ChicaneCircuit(6.0f), farPair, 1, &contacts);
        Require(contacts == 0 && res[0].commits == 0, "does not commit an overtake from > 1 s back");
    }
}


// Loads a real FoxTrack JSON flattened to y = 0 (keeping its exact 2D layout,
// curvature, corners and probed widths) for physics testing on a flat plane.
Sector4::TrackNav LoadFlatTrack(const char* path)
{
    Sector4::TrackSource src;
    std::string error;
    Require(Sector4::TrackNav::ReadSource(path, src, &error), error.c_str());
    for (XMFLOAT3& p : src.main.points)
        p.y = 0.0f;
    src.main.right.clear();
    src.main.up.clear();
    src.pitLane.reset();
    Sector4::TrackNav nav;
    Require(nav.Build(src, &error), error.c_str());
    return nav;
}

void TestRealTracks()
{
    constexpr const char* k_sebring = FOX_TEST_FIXTURE_ROOT "/Assets/Tracks/sebring.json";
    constexpr const char* k_roadAtlanta = FOX_TEST_FIXTURE_ROOT "/Assets/Tracks/roadatlanta.json";
    const Sector4::VehicleEnvelope& e = Envelope();
    const SE::VehicleDesc porsche = LoadPorsche();
    const auto runTrack = [&](const char* label, const char* trackPath, const std::vector<TrafficCarSetup>& setups,
                              float maxTime, bool checkSideBySide) {
        std::printf("  %s:\n", label);
        auto nav = std::make_shared<Sector4::TrackNav>(LoadFlatTrack(trackPath));
        const Sector4::TrackPath& main = nav->Main();
        auto set = std::make_shared<Sector4::RacingLineSet>();
        std::string error;
        Sector4::RacingLineOptions opt;
        opt.maxEvaluations = 25000;
        opt.coverEvaluations = 8000;
        Require(Sector4::ComputeRacingLines(*nav, SE::SurfaceTable(), porsche, e, opt, *set, &error), error.c_str());
        const Sector4::RacingLine* optimal = set->Optimal();
        Require(optimal != nullptr, "real track optimal line");

        SE::PhysicsWorld world;
        world.AddStaticBox(SE::OBB::FromAABB({ -5000.0f, -1.0f, -5000.0f }, { 5000.0f, 0.0f, 5000.0f }), 1.0f, 0.0f);
        auto traffic = std::make_shared<Sector4::Traffic>(nav);
        const size_t n = setups.size();
        std::vector<SE::TransformComponent> transforms(n);
        std::vector<SE::RigidBodyComponent> bodies(n);
        std::vector<std::unique_ptr<SE::Vehicle>> cars;
        std::vector<std::unique_ptr<Sector4::AIDriver>> drivers;
        CarContacts contacts;
        std::vector<const SE::Vehicle*> trafficCars;
        for (size_t i = 0; i < n; ++i)
        {
            const TrafficCarSetup& setup = setups[i];
            const Sector4::TrackStation start = main.Sample(setup.startS);
            const float line = setup.absolute ? 0.0f : optimal->LateralAt(main, setup.startS);
            transforms[i].position = main.Point(setup.startS, line + setup.lateral);
            transforms[i].eulerDeg = { 0.0f, atan2f(start.forward.x, start.forward.z) * 180.0f / k_pi, 0.0f };
            cars.push_back(std::make_unique<SE::Vehicle>());
            Require(cars.back()->Init(world, porsche, &transforms[i], &bodies[i], &error), error.c_str());
            contacts.bodies.push_back(cars.back()->GetBody());
            trafficCars.push_back(cars.back().get());
            drivers.push_back(std::make_unique<Sector4::AIDriver>(nav, setup.profile));
            drivers.back()->SetLines(set);
            drivers.back()->SetTraffic(traffic);
            cars.back()->SetController(drivers.back().get());
        }
        traffic->SetVehicles(trafficCars);
        world.AddStepListener(&contacts);

        constexpr float k_dt = 1.0f / 120.0f;
        std::vector<float> sideTime(n, 0.0f), maxOff(n, 0.0f), minLaneShare(n, 1.0f);
        std::vector<int> overtakes(n, 0), recoveries(n, 0);
        std::vector<float> progress(n), lastS(n);
        for (size_t i = 0; i < n; ++i)
            lastS[i] = progress[i] = setups[i].startS;
        std::vector<std::vector<int>> order(n, std::vector<int>(n, 0));
        for (float t = 0.0f; t < maxTime; t += k_dt)
        {
            world.Step(k_dt);
            for (size_t i = 0; i < n; ++i)
            {
                const Sector4::DriverState& st = drivers[i]->State();
                progress[i] += main.Delta(lastS[i], st.s);
                lastS[i] = st.s;
                if (st.race.sideBySide >= 2)
                    sideTime[i] += k_dt;
                if (st.status == Sector4::DriverStatus::Recovering)
                    ++recoveries[i];
                const Sector4::TrackStation station = main.Sample(st.s);
                maxOff[i] = (std::max)({ maxOff[i], st.lateral - station.Side(Sector4::TrackSideIndex::Right).legal,
                                         -st.lateral - station.Side(Sector4::TrackSideIndex::Left).legal });
                if (st.race.sideBySide >= 2 && st.gap < 0.0f && st.targetSpeed < cars[i]->GetTelemetry().speed)
                    if (const Sector4::RacingLine* lane = set->Find(st.race.line))
                        minLaneShare[i] = (std::min)(minLaneShare[i],
                                                     st.targetSpeed / (std::max)(lane->SpeedAt(main, st.s), 1.0f));
                Require(st.status == Sector4::DriverStatus::Driving || st.status == Sector4::DriverStatus::Recovering,
                        "keeps driving on real track");
            }
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j < n; ++j)
                {
                    if (i == j)
                        continue;
                    const float ahead = progress[i] - progress[j];
                    const int now = ahead > 5.0f ? 1 : (ahead < -5.0f ? -1 : 0);
                    if (now == 1 && order[i][j] == -1)
                        ++overtakes[i];
                    if (now != 0)
                        order[i][j] = now;
                }
        }
        world.RemoveStepListener(&contacts);
        for (auto& car : cars)
            car->SetController(nullptr);
        std::printf("    planned %.2f s; %d contacts, %d hits (hardest %.1f m/s)\n", optimal->lapTime, contacts.count,
                    contacts.hits, contacts.hardest);
        for (size_t i = 0; i < n; ++i)
            std::printf("    car %zu: dist %.0f m; side %.1f s; overtakes %d; lane share %.2f; off %.2f m%s\n", i,
                        progress[i] - setups[i].startS, sideTime[i], overtakes[i], minLaneShare[i], maxOff[i],
                        recoveries[i] > 0 ? "; RECOVERED" : "");
        Require(contacts.hits == 0, "no hard hits on real track");
        if (checkSideBySide)
            Require(sideTime[0] > 3.0f && sideTime[1] > 3.0f, "sustains the side-by-side battle");
    };

    // Sebring: 2-wide side-by-side battle from the start/finish straight through T1-T7.
    {
        std::vector<TrafficCarSetup> s2(2);
        s2[0].startS = 20.0f;
        s2[0].lateral = -1.3f;
        s2[0].profile.aggression = 0.8f;
        s2[1].startS = 21.0f;
        s2[1].lateral = 1.3f;
        s2[1].profile.aggression = 0.8f;
        runTrack("Sebring 2-wide battle (45 s)", k_sebring, s2, 45.0f, true);
    }

    // Sebring: Sunset Bend (T17 under the bridge) 2-wide side-by-side battle.
    {
        std::vector<TrafficCarSetup> t17(2);
        t17[0].startS = 5150.0f;
        t17[0].lateral = 0.0f;
        t17[0].profile.aggression = 0.8f;
        t17[1].startS = 5152.0f;
        t17[1].lateral = 2.5f;
        t17[1].profile.aggression = 0.8f;
        runTrack("Sebring T17 Sunset Bend 2-wide (25 s)", k_sebring, t17, 25.0f, true);
    }

    // Sebring: 4-car pack race with staggered pace and defence.
    {
        std::vector<TrafficCarSetup> s4(4);
        for (int i = 0; i < 4; ++i)
        {
            s4[i].startS = 20.0f + 12.0f * i;
            s4[i].lateral = (i % 2 == 0) ? -1.4f : 1.4f;
            s4[i].profile.grip = 1.0f - 0.025f * i;
            s4[i].profile.braking = 1.0f - 0.02f * i;
            s4[i].profile.aggression = 0.85f;
            s4[i].profile.defence = 0.7f;
        }
        runTrack("Sebring 4-car pack (60 s)", k_sebring, s4, 60.0f, false);
    }

    // Road Atlanta: long back straight slipstream & braking into T10a chicane.
    {
        std::vector<TrafficCarSetup> ra(2);
        ra[0].startS = 2350.0f; // exiting T7 onto the long back straight
        ra[0].profile.aggression = 0.9f;
        ra[1].startS = 2375.0f;
        ra[1].profile.grip = ra[1].profile.braking = 0.90f;
        ra[1].profile.defence = 0.75f;
        runTrack("Road Atlanta back straight + T10a (40 s)", k_roadAtlanta, ra, 40.0f, false);
    }
}

// The line assist on the stadium's straight: a car on the plan never sees red
// where it is, and flat out into the corner, slower or faster than the plan, the
// chevron at the car turns yellow where full braking still makes the corner.
void TestAssist()
{
    const Sector4::VehicleEnvelope& e = Envelope();
    const Sector4::TrackNav nav = Stadium(600.0f, 40.0f, 6.0f);
    const int n = static_cast<int>(nav.Main().Stations().size());
    const float ds = nav.Main().Spacing();
    Sector4::SpeedProfileScale scale;
    scale.braking = 0.92f;
    const std::vector<float> centre(n, 0.0f);
    std::vector<float> speed;
    Sector4::ComputeSpeedProfile(nav.Main(), centre, e, &speed, nullptr, scale);
    const std::vector<float> ceiling = Sector4::ComputeSpeedCeiling(nav.Main(), centre, e, scale);
    for (int i = 0; i < n; ++i)
        Require(Sector4::RacingLineAssist::Urgency(speed[i], ceiling[i]) <= 0.51f, "the plan's own speed is never too fast");

    int top = 0;
    for (int i = 1; i < n; ++i)
        if (speed[i] > speed[top])
            top = i;
    int corner = top;
    while (speed[(corner + 1) % n] < speed[corner % n] - 1e-3f)
        ++corner;
    const float cornerSpeed = speed[corner % n];
    Require(Sector4::RacingLineAssist::Urgency(speed[top], cornerSpeed) == 1.0f, "from the straight the corner is red");
    Require(fabsf(Sector4::RacingLineAssist::Urgency(cornerSpeed, ceiling[corner % n]) - 0.5f) < 0.1f,
            "yellow once slowed to its speed");
    Require(Sector4::RacingLineAssist::Urgency(0.9f * cornerSpeed, ceiling[corner % n]) == 0.0f, "green when slower");

    const int from = top - static_cast<int>(150.0f / ds);
    float brakeAt[3] = {};
    const float offset[3] = { -12.0f, 0.0f, 8.0f };
    for (int c = 0; c < 3; ++c)
    {
        int i = from;
        float v = speed[(from + n) % n] + offset[c];
        for (; Sector4::RacingLineAssist::Urgency(v, ceiling[(i + n) % n]) < 0.5f; ++i)
            v = sqrtf(v * v + 2.0f * ds * e.Accel(v));
        brakeAt[c] = (corner - i) * ds;
        float needed = 0.0f;
        for (float u = v; u > cornerSpeed; u -= 0.05f)
            needed += u * 0.05f / e.Brake(u);
        std::printf("  %+3.0f km/h: yellow at the car %.0f m before the corner's speed, full braking needs %.0f m\n",
                    offset[c] * 3.6f, brakeAt[c], needed);
        Require(needed < brakeAt[c] && needed > 0.75f * brakeAt[c], "the colour turns where full braking makes the corner");
    }
    Require(brakeAt[0] < brakeAt[1] - 5.0f && brakeAt[2] > brakeAt[1] + 5.0f, "a slower car brakes later, a faster one earlier");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--traffic")
    {
        TestTraffic();
        TestRacecraft();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--tracks")
    {
        TestRealTracks();
        return 0;
    }
    std::printf("envelope:\n");
    TestEnvelope();
    std::printf("speed profile:\n");
    TestSpeedProfileOnCircle();
    std::printf("kerbs:\n");
    TestKerbClassification();
    std::printf("line assist:\n");
    TestAssist();
    std::printf("stadium:\n");
    TestStadiumLines();
    std::printf("driver:\n");
    TestDriver();
    std::printf("personality:\n");
    TestPersonality();
    std::printf("mistakes:\n");
    TestMistakes();
    std::printf("traffic:\n");
    TestTraffic();
    TestRacecraft();
    std::printf("RacingLineTests: all groups passed\n");
    return 0;
}
