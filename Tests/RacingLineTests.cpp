#include "Engine/AI/RacingLine.h"
#include "Engine/AI/TrackNav.h"
#include "Engine/AI/VehicleEnvelope.h"
#include "Engine/Physics/Vehicle/VehicleDesc.h"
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
SE::TrackNav Stadium(float straight, float radius, float halfWidth)
{
    SE::TrackSource source;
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
    SE::TrackNav nav;
    std::string error;
    Require(nav.Build(source, &error), error.c_str());
    return nav;
}

const SE::VehicleEnvelope& Envelope()
{
    static SE::VehicleEnvelope envelope;
    static bool measured = false;
    if (!measured)
    {
        std::string error;
        const auto start = std::chrono::steady_clock::now();
        Require(SE::MeasureVehicleEnvelope(LoadPorsche(), envelope, &error), error.c_str());
        std::printf("  measured in %.1f s: top %.1f km/h, half track %.2f, half width %.2f\n", Seconds(start),
                    envelope.topSpeed * 3.6f, envelope.halfTrack, envelope.halfWidth);
        measured = true;
    }
    return envelope;
}

// The measured envelope matches the car's own launch, braking and skidpad
// results (VehicleTests): 0-100 ~3.7 s, 100-0 ~23 m, 1.64 g at 94 km/h on
// R 40, 2.21 g at 238 km/h on R 200, top speed ~265 km/h.
void TestEnvelope()
{
    const SE::VehicleEnvelope& e = Envelope();
    for (float kmh : { 30.0f, 60.0f, 100.0f, 150.0f, 200.0f, 250.0f })
        std::printf("  %3.0f km/h: lateral %.2f g, accel %.2f g, brake %.2f g\n", kmh, e.Lateral(kmh / 3.6f) / 9.81f,
                    e.Accel(kmh / 3.6f) / 9.81f, e.Brake(kmh / 3.6f) / 9.81f);
    Require(e.topSpeed * 3.6f > 250.0f && e.topSpeed * 3.6f < 285.0f, "top speed as in the launch test");
    Require(fabsf(e.Lateral(94.0f / 3.6f) / 9.81f - 1.64f) < 0.12f, "lateral limit at 94 km/h matches the R 40 skidpad");
    Require(fabsf(e.Lateral(238.0f / 3.6f) / 9.81f - 2.21f) < 0.15f, "lateral limit at 238 km/h matches the R 200 skidpad");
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
    const SE::VehicleEnvelope& e = Envelope();
    SE::TrackSource source;
    source.name = "circle";
    const float radius = 100.0f;
    for (int i = 0; i < 200; ++i)
    {
        const float a = 2.0f * k_pi * i / 200.0f;
        source.main.points.push_back({ -radius * cosf(a), 0.0f, radius * sinf(a) });
    }
    SE::TrackNav nav;
    Require(nav.Build(source), "circle builds");
    std::vector<float> speed;
    std::vector<SE::LinePhase> phase;
    const std::vector<float> centre(nav.Main().Stations().size(), 0.0f);
    const float lap = SE::ComputeSpeedProfile(nav.Main(), centre, e, &speed, &phase);
    for (SE::LinePhase p : phase)
        Require(p == SE::LinePhase::Partial, "a circle holds the corner's speed on partial throttle all the way round");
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
    struct Case { const char* name; SE::SurfaceProperties surface; float height; SE::KerbUse expected; };
    const Case cases[] = { { "painted", flat, 0.01f, SE::KerbUse::Ride },
                           { "ridged", ridge, 0.04f, SE::KerbUse::Ride },
                           { "tall", ridge, 0.08f, SE::KerbUse::Touch },
                           { "sausage", flat, 0.12f, SE::KerbUse::Avoid } };
    for (const Case& c : cases)
    {
        const SE::KerbResponse r = SE::AssessKerb(desc, c.surface, c.height, 0.8f);
        std::printf("  %-8s load x%.2f, shake %.0f N, airborne %.3f s, yaw %.3f rad/s, grip x%.2f -> %s\n", c.name, r.maxLoadRatio,
                    r.loadShake, r.airborne, r.maxYawRate, r.gripRatio, SE::KerbUseName(r.use));
        Require(r.use == c.expected, "kerb classified as expected");
    }
}

// On a stadium the geometric line swings out-in-out with the apex mid-corner;
// the optimal line is the fastest of the three and the tight line the shortest.
void TestStadiumLines()
{
    const SE::VehicleEnvelope& e = Envelope();
    const SE::TrackNav nav = Stadium(300.0f, 40.0f, 6.0f);
    const SE::TrackPath& main = nav.Main();
    SE::SurfaceTable surfaces;
    SE::RacingLineSet set;
    std::string error;
    const auto start = std::chrono::steady_clock::now();
    Require(SE::ComputeRacingLines(main, surfaces, LoadPorsche(), e, {}, set, &error), error.c_str());
    std::printf("  solved in %.1f s\n", Seconds(start));
    const std::vector<float> centre(main.Stations().size(), 0.0f);
    const float centreLap = SE::ComputeSpeedProfile(main, centre, e);
    const SE::RacingLine* optimal = set.Find("optimal");
    const SE::RacingLine* geometric = set.Find("geometric");
    const SE::RacingLine* tight = set.Find("tight");
    Require(optimal && geometric && tight, "three lines");
    const auto length = [&](const SE::RacingLine& line) {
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
                SE::LinePhaseName(phaseAt(cornerStart - 10.0f)), SE::LinePhaseName(phaseAt(apexS)),
                SE::LinePhaseName(phaseAt(cornerStart + cornerLength + 20.0f)),
                SE::LinePhaseName(phaseAt(cornerStart + cornerLength + 75.0f)));
    Require(phaseAt(cornerStart - 10.0f) == SE::LinePhase::Brake, "brakes at the end of the straight");
    Require(phaseAt(apexS) == SE::LinePhase::Partial, "holds the corner's speed on partial throttle at the apex");
    Require(phaseAt(cornerStart + cornerLength + 20.0f) == SE::LinePhase::Throttle, "accelerates out of the corner");
    Require(phaseAt(cornerStart + cornerLength + 75.0f) == SE::LinePhase::Throttle, "accelerates down the straight");

    const std::string path = (std::filesystem::temp_directory_path() / "FoxRacingLineTests" / "lines.json").string();
    set.key = "test-key";
    Require(SE::SaveRacingLines(path, set), "lines save");
    SE::RacingLineSet loaded;
    Require(SE::LoadRacingLines(path, "test-key", main.Stations().size(), loaded), "lines load");
    Require(loaded.lines.size() == 3 && fabsf(loaded.Find("optimal")->lapTime - optimal->lapTime) < 1e-4f &&
                loaded.Find("optimal")->phase == optimal->phase,
            "lines round-trip");
    Require(!SE::LoadRacingLines(path, "other-key", main.Stations().size(), loaded), "a stale key is rejected");
}

} // namespace

int main()
{
    std::printf("envelope:\n");
    TestEnvelope();
    std::printf("speed profile:\n");
    TestSpeedProfileOnCircle();
    std::printf("kerbs:\n");
    TestKerbClassification();
    std::printf("stadium:\n");
    TestStadiumLines();
    std::printf("RacingLineTests: all groups passed\n");
    return 0;
}
