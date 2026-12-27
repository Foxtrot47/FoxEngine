#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Physics/Vehicle/AeroModel.h"
#include "Engine/Physics/Vehicle/TireModel.h"
#include "Engine/Physics/Vehicle/Vehicle.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <tuple>
#include <nlohmann/json.hpp>

using namespace DirectX;

namespace {
void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

constexpr const char* k_vehiclePath = "Assets/Vehicles/Porsche911GT3R/vehicle.json";
constexpr float k_dt = 1.0f / 120.0f;

struct TestTrack
{
    SE::PhysicsWorld       world;
    SE::TransformComponent transform;
    SE::RigidBodyComponent body;
    SE::Vehicle            car;

    TestTrack()
        : TestTrack([](SE::PhysicsWorld& w) {
              w.AddStaticBox(SE::OBB::FromAABB({ -2000.0f, -1.0f, -2000.0f }, { 2000.0f, 0.0f, 20000.0f }),
                             1.0f, 0.0f);
          })
    {
    }

    // ground adds the level collision; the car starts upright at (x, 0, 0)
    // heading yawDeg, with `surfaces` describing the ground's surface ids.
    TestTrack(const std::function<void(SE::PhysicsWorld&)>& ground, float yawDeg = 0.0f,
              std::shared_ptr<const SE::SurfaceTable> surfaces = nullptr, float x = 0.0f)
    {
        ground(world);
        transform.position = { x, 0.0f, 0.0f };
        transform.eulerDeg = { 0.0f, yawDeg, 0.0f };
        SE::VehicleDesc desc;
        std::string error;
        Require(SE::LoadVehicleDesc(k_vehiclePath, desc, &error), error.c_str());
        Require(car.Init(world, desc, &transform, &body, &error), error.c_str());
        car.SetSurfaces(std::move(surfaces));
    }

    void Run(float seconds, const SE::VehicleInput& input)
    {
        car.SetInput(input);
        for (float t = 0.0f; t < seconds; t += k_dt)
            world.Step(k_dt);
    }

    float SpeedKmh() const { return car.GetTelemetry().speed * 3.6f; }
};

float Planar(const XMFLOAT3& a, const XMFLOAT3& b)
{
    return sqrtf((a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z));
}

void TestSettlesAtDesignRideHeight()
{
    TestTrack track;
    track.Run(3.0f, {});
    const auto& tm = track.car.GetTelemetry();
    const auto& desc = track.car.GetDesc();
    for (int w = 0; w < SE::VehicleDesc::WheelCount; ++w)
    {
        Require(tm.wheels[w].contact, "all wheels on the ground at rest");
        const float droop = desc.AxleOf(w).suspension.droopTravel;
        std::printf("  wheel %d compression %.4f (design %.4f) load %.0f N\n", w,
                    tm.wheels[w].compression, droop, tm.wheels[w].load);
        Require(std::fabs(tm.wheels[w].compression - droop) < 0.005f,
                "static ride height within 5 mm of the modelled wheel position");
    }
    const float total = tm.wheels[0].load + tm.wheels[1].load + tm.wheels[2].load + tm.wheels[3].load;
    Require(std::fabs(total - desc.chassis.mass * 9.81f) < 0.01f * desc.chassis.mass * 9.81f,
            "wheel loads carry the car's weight");
    const float front = (tm.wheels[0].load + tm.wheels[1].load) / total;
    std::printf("  front weight share %.3f\n", front);
    Require(std::fabs(front - 0.465f) < 0.01f, "front/rear distribution follows the center of mass");
    Require(Planar(track.transform.position, { 0.0f, 0.0f, 0.0f }) < 0.01f, "parked car does not creep");
}

void TestLaunchAndTopSpeed()
{
    TestTrack track;
    track.Run(1.0f, {});
    SE::VehicleInput full;
    full.throttle = 1.0f;
    float t = 0.0f, t100 = -1.0f, t200 = -1.0f, topSpeed = 0.0f;
    track.car.SetInput(full);
    while (t < 60.0f)
    {
        track.world.Step(k_dt);
        t += k_dt;
        if (t100 < 0.0f && track.SpeedKmh() >= 100.0f) t100 = t;
        if (t200 < 0.0f && track.SpeedKmh() >= 200.0f) t200 = t;
        topSpeed = (std::max)(topSpeed, track.SpeedKmh());
    }
    const auto& tm = track.car.GetTelemetry();
    std::printf("  0-100 %.2f s, 0-200 %.2f s, top %.1f km/h in gear %d at %.0f rpm\n",
                t100, t200, topSpeed, tm.gear, tm.engineRpm);
    // Traction control is on; no launch control. Drag (Cd*A ~1.4 m^2) caps
    // the car below the gearing's 296 km/h on the 9400 rpm limiter in 6th.
    Require(t100 > 3.4f && t100 < 4.4f, "0-100 km/h within 3.4-4.4 s");
    Require(t200 > 9.5f && t200 < 12.0f, "0-200 km/h within 9.5-12 s");
    Require(tm.gear == 6, "top speed reached in 6th");
    Require(topSpeed > 270.0f && topSpeed < 295.0f, "drag-limited top speed in 6th, below the limiter");
    Require(std::fabs(track.transform.position.x) < 2.0f, "straight-line run stays straight");
}

void TestBrakingDistance()
{
    TestTrack track;
    track.Run(1.0f, {});
    SE::VehicleInput full;
    full.throttle = 1.0f;
    track.car.SetInput(full);
    while (track.SpeedKmh() < 100.0f)
        track.world.Step(k_dt);
    const XMFLOAT3 start = track.transform.position;
    SE::VehicleInput brake;
    brake.brake = 1.0f;
    track.Run(6.0f, brake);
    const float distance = Planar(track.transform.position, start);
    std::printf("  100-0 km/h in %.1f m, final %.2f km/h\n", distance, track.SpeedKmh());
    Require(std::fabs(track.SpeedKmh()) < 0.5f, "car stops under full braking");
    Require(distance > 20.0f && distance < 30.0f, "100-0 km/h within 20-30 m on slicks");
}

// Engine-space convention: +steer turns right, i.e. toward +X when heading +Z.
void TestSteadyStateCornering()
{
    TestTrack track;
    track.Run(1.0f, {});
    SE::VehicleInput input;
    input.throttle = 1.0f;
    track.car.SetInput(input);
    while (track.SpeedKmh() < 60.0f)
        track.world.Step(k_dt);
    float maxLateral = 0.0f;
    for (float t = 0.0f; t < 8.0f; t += k_dt)
    {
        input.throttle = std::clamp((60.0f - track.SpeedKmh()) * 0.1f + 0.2f, 0.0f, 1.0f);
        input.steer = 0.15f;
        track.car.SetInput(input);
        track.world.Step(k_dt);
        if (t > 4.0f)
            maxLateral = (std::max)(maxLateral, std::fabs(track.car.GetTelemetry().acceleration.x));
    }
    std::printf("  heading %.1f deg, x %.1f m, lateral accel %.2f g at %.1f km/h\n",
                track.transform.eulerDeg.y, track.transform.position.x, maxLateral / 9.81f,
                track.SpeedKmh());
    Require(track.transform.position.x > 5.0f, "positive steer turns toward +X (right)");
    Require(maxLateral > 2.0f && maxLateral < 1.6f * 9.81f, "cornering acceleration is plausible");
}

// A spun car slides sideways with no forward wheel speed; the low-speed tire
// damping must not treat that as standing still (it used to roll the car).
void TestSidewaysSlideStaysOnWheels()
{
    TestTrack track;
    track.Run(1.0f, {});
    track.body.velocity = { 25.0f, 0.0f, 0.0f }; // 90 km/h broadside, heading +Z
    float maxHeight = 0.0f, minUp = 1.0f;
    for (float t = 0.0f; t < 5.0f; t += k_dt)
    {
        track.world.Step(k_dt);
        const auto state = track.world.GetBodyState(track.car.GetBody());
        const XMVECTOR up = XMVector3Rotate(XMVectorSet(0, 1, 0, 0), XMLoadFloat4(&state.rotation));
        maxHeight = (std::max)(maxHeight, state.position.y);
        minUp = (std::min)(minUp, XMVectorGetY(up));
    }
    std::printf("  max height %.3f m, min up.y %.3f, final %.2f m/s\n", maxHeight, minUp,
                XMVectorGetX(XMVector3Length(XMLoadFloat3(&track.body.velocity))));
    Require(maxHeight < 0.05f, "a broadside slide does not lift the car");
    Require(minUp > 0.95f, "a broadside slide does not roll the car over");
}

const SE::VehicleDesc& PorscheDesc()
{
    static const SE::VehicleDesc desc = [] {
        SE::VehicleDesc d;
        std::string error;
        Require(SE::LoadVehicleDesc(k_vehiclePath, d, &error), error.c_str());
        return d;
    }();
    return desc;
}

// Peak slip at zero speed: (p0, p1, Lref) interpolated by load.
float ExpectedPeakSlip(const SE::TireAxisParams& axis, float load)
{
    return axis.peakSlip[0] + (axis.peakSlip[1] - axis.peakSlip[0]) * std::clamp(load / axis.peakSlip[2], 0.0f, 1.0f);
}

struct LateralPeak
{
    float sinAlpha = 0.0f;
    float force = 0.0f; // |Fy|
};

LateralPeak FindLateralPeak(const SE::TireModel& tire, float load, float camber)
{
    LateralPeak peak;
    for (float s = 0.0f; s < 0.4f; s += 1e-4f)
    {
        SE::TireInput in;
        in.slipAngle  = asinf(s);
        in.normalLoad = load;
        in.camber     = camber;
        const float force = std::fabs(tire.Evaluate(in).lateral);
        if (force > peak.force)
            peak = { s, force };
    }
    return peak;
}

// Slip of one curve sample once the curve is rescaled to peak at sp.
float CurveStepAsSlip(const SE::TireCurve& curve, float sp)
{
    const auto peak = std::max_element(curve.data.begin(), curve.data.end());
    const float peakX = curve.step * static_cast<float>(peak - curve.data.begin());
    return curve.step * sp / peakX;
}

void TestTirePeakSlip()
{
    const SE::TireParams& p = PorscheDesc().front.tire;
    const SE::TireModel tire(p);
    for (float load : { 2000.0f, 4000.0f, 6000.0f })
    {
        const LateralPeak peak = FindLateralPeak(tire, load, 0.0f);
        const float sp = ExpectedPeakSlip(p.lateral, load);
        std::printf("  %4.0f N: Fy peaks at sin(alpha) %.4f, sp(L) %.4f (%.2f deg)\n", load, peak.sinAlpha, sp,
                    asinf(sp) * 57.2958f);
        Require(std::fabs(peak.sinAlpha - sp) <= CurveStepAsSlip(p.lateralCurve, sp),
                "pure lateral force peaks at sin(alpha) = sp(L) within one curve step");
    }
}

void TestTireLoadSensitivity()
{
    const SE::TireParams& p = PorscheDesc().front.tire;
    const SE::TireModel tire(p);
    float mu[2] = {};
    const float loads[2] = { 2000.0f, 6000.0f };
    for (int i = 0; i < 2; ++i)
    {
        mu[i] = FindLateralPeak(tire, loads[i], 0.0f).force / loads[i];
        const float expected = p.lateral.mu * SE::TireLoadSensitivity(p.lateral.loadSens, loads[i]);
        std::printf("  %4.0f N: peak lateral mu %.3f (mu * g(F) = %.3f)\n", loads[i], mu[i], expected);
        Require(std::fabs(mu[i] / expected - 1.0f) < 0.01f, "peak lateral mu follows mu * g(F)");
    }
    Require(mu[1] < mu[0], "peak lateral mu falls with load");
}

void TestTireCamber()
{
    const SE::TireParams& p = PorscheDesc().front.tire;
    const SE::TireModel tire(p);
    // Positive slip angle: Fy acts toward -lateral, so negative camber leans into the force.
    const float peakRad = p.camberPeakDeg / 57.2958f;
    const float base   = FindLateralPeak(tire, 4000.0f, 0.0f).force;
    const float toward = FindLateralPeak(tire, 4000.0f, -peakRad).force;
    const float away   = FindLateralPeak(tire, 4000.0f, peakRad).force;
    std::printf("  camber %.1f deg toward the force x%.3f (gain %.3f), away x%.3f\n", p.camberPeakDeg,
                toward / base, p.camberLatGain, away / base);
    Require(std::fabs(toward / base - (1.0f + p.camberLatGain)) < 0.005f,
            "camber at its peak toward the force raises peak Fy by the gain");
    Require(std::fabs(away / base - (1.0f - p.camberLatGain)) < 0.005f && away < base,
            "camber at its peak leaning away from the force lowers peak Fy by the gain");
}

void TestTireCombinedSlip()
{
    const SE::TireParams& p = PorscheDesc().front.tire;
    const SE::TireModel tire(p);
    const float load = 4000.0f;
    SE::TireInput in;
    in.normalLoad = load;
    in.slipRatio  = tire.PeakSlipRatio(load, 0.0f);
    const float pure = tire.Evaluate(in).longitudinal;
    in.slipAngle = asinf(ExpectedPeakSlip(p.lateral, load));
    const float combined = tire.Evaluate(in).longitudinal;
    const float peak = p.longitudinal.mu * SE::TireLoadSensitivity(p.longitudinal.loadSens, load) * load;
    std::printf("  Fx at peak slip ratio %.3f: pure %.0f N (mu*g*F %.0f), with peak slip angle %.0f N\n",
                in.slipRatio, pure, peak, combined);
    Require(std::fabs(pure / peak - 1.0f) < 0.01f, "pure longitudinal force peaks at the peak slip ratio");
    Require(combined > 0.0f && combined < 0.9f * pure, "combined slip reduces the longitudinal force");
}

// A locked tire sliding at 60 deg to its heading: the force opposes the
// sliding velocity (Vx, Vy), i.e. lies along (slip ratio, tan alpha).
void TestTireSlidingForceDirection()
{
    const SE::TireModel tire(PorscheDesc().front.tire);
    SE::TireInput in;
    in.normalLoad = 4000.0f;
    in.slipRatio  = -1.0f;
    in.slipAngle  = 60.0f / 57.2958f;
    const SE::TireForces f = tire.Evaluate(in);
    const float forceDeg   = atan2f(-f.lateral, -f.longitudinal) * 57.2958f;
    const float slidingDeg = atan2f(tanf(in.slipAngle), -in.slipRatio) * 57.2958f;
    std::printf("  locked at 60 deg: force %.1f deg from the heading, sliding velocity %.1f deg\n",
                forceDeg, slidingDeg);
    Require(std::fabs(forceDeg - slidingDeg) < 5.0f, "a sliding tire's force opposes its sliding velocity");
}

constexpr float k_kmh = 1.0f / 3.6f;

SE::AeroInput StraightAero(const SE::AeroParams& p, float speed, float yawDeg = 0.0f)
{
    SE::AeroInput in;
    in.frontRideHeight = p.staticRideHeight[0];
    in.rearRideHeight  = p.staticRideHeight[1];
    const float yaw = yawDeg / 57.2958f;
    in.elementVelocity.fill({ speed * sinf(yaw), 0.0f, speed * cosf(yaw) });
    return in;
}

float Downforce(const SE::AeroForces& f) { return f.downforceFront + f.downforceRear; }

void TestAeroSpeedSquared()
{
    const SE::AeroParams& p = PorscheDesc().aero;
    const SE::AeroForces slow = SE::EvaluateAero(p, StraightAero(p, 100.0f * k_kmh));
    const SE::AeroForces fast = SE::EvaluateAero(p, StraightAero(p, 200.0f * k_kmh));
    const float q = 0.5f * p.airDensity * (200.0f * k_kmh) * (200.0f * k_kmh);
    std::printf("  static ride heights: Cl*A %.3f, Cd*A %.3f m^2, front balance %.1f%%; 200 km/h %.0f N\n",
                Downforce(fast) / q, fast.drag / q, 100.0f * fast.downforceFront / Downforce(fast), Downforce(fast));
    Require(Downforce(slow) > 0.0f && fast.drag > 0.0f, "the aero map makes downforce and drag");
    Require(std::fabs(Downforce(fast) / Downforce(slow) / 4.0f - 1.0f) < 0.01f &&
            std::fabs(fast.drag / slow.drag / 4.0f - 1.0f) < 0.01f, "aero forces scale with v^2");
}

void TestDrafting()
{
    const SE::AeroParams& p = PorscheDesc().aero;
    SE::AeroInput in = StraightAero(p, 60.0f);
    const auto clean = SE::EvaluateAero(p, in);
    const XMFLOAT3 velocity{ 0.0f, 0.0f, 60.0f };
    in.wake = SE::WakeStrength({ 0, 0, 10 }, velocity, velocity);
    const auto tow = SE::EvaluateAero(p, in);
    Require(tow.drag < 0.85f * clean.drag && tow.downforceFront < clean.downforceFront &&
            tow.downforceRear < clean.downforceRear, "a tow trades downforce for drag");
    const float distant = SE::WakeStrength({ 0, 0, 35 }, velocity, velocity);
    Require(distant > 0.0f && distant < in.wake, "the wake decays downstream");
    Require(SE::WakeStrength({ 0, 0, -10 }, velocity, velocity) == 0.0f &&
            SE::WakeStrength({ 3, 0, 10 }, velocity, velocity) == 0.0f &&
            SE::WakeStrength({ 0, 0, 10 }, {}, velocity) == 0.0f &&
            SE::WakeStrength({ 0, 0, 10 }, velocity, { 0, 0, -60 }) == 0.0f,
            "no wake ahead, out of line, behind a parked car or in oncoming traffic");
}

void TestAeroDiffuserStall()
{
    const SE::AeroParams& p = PorscheDesc().aero;
    SE::AeroInput in = StraightAero(p, 200.0f * k_kmh);
    in.frontRideHeight = in.rearRideHeight = 0.0f;
    SE::AeroParams noStall = p;
    noStall.diffuser.limits[0] = 0.0f;
    const float stalled = SE::EvaluateAero(p, in).elements[SE::AeroDiffuser].force.y;
    const float clean   = SE::EvaluateAero(noStall, in).elements[SE::AeroDiffuser].force.y;
    std::printf("  diffuser at zero ride height: %.1f N stalled vs %.1f N (stall share %.2f)\n", stalled, clean,
                p.diffuser.stall[1]);
    Require(clean != 0.0f && std::fabs(stalled / clean - (1.0f - p.diffuser.stall[1])) < 1e-4f,
            "the diffuser loses its stall share at zero ride height");
}

float LutValue(const SE::AeroParams::FrontWing& wing, float h)
{
    const float last = static_cast<float>(wing.heightLut.size() - 1);
    const float f = std::clamp((h - wing.heightRange[0]) / (wing.heightRange[1] - wing.heightRange[0]) * last, 0.0f, last);
    const size_t i = (std::min)(static_cast<size_t>(f), wing.heightLut.size() - 2);
    return wing.heightLut[i] + (wing.heightLut[i + 1] - wing.heightLut[i]) * (f - static_cast<float>(i));
}

void TestAeroFrontWingHeight()
{
    // Rake terms off so the wing lift is the LUT alone.
    SE::AeroParams p = PorscheDesc().aero;
    p.frontWing.rakeLift = {};
    const float speed = 200.0f * k_kmh;
    const float q = 0.5f * p.airDensity * speed * speed;
    const float t = (p.frontWing.center.z - p.rearAxleZ) / (p.frontAxleZ - p.rearAxleZ);
    for (float front : { 0.03f, 0.04f, 0.05f, 0.06f })
    {
        SE::AeroInput in = StraightAero(p, speed);
        in.frontRideHeight = front;
        const float h = in.rearRideHeight + (front - in.rearRideHeight) * t;
        const float force = SE::EvaluateAero(p, in).elements[SE::AeroFrontWing].force.y;
        const float expected = q * p.frontWing.lift * LutValue(p.frontWing, h);
        std::printf("  front ride height %.3f m (wing %.3f m): %.0f N, LUT %.0f N\n", front, h, force, expected);
        Require(std::fabs(force / expected - 1.0f) < 1e-3f, "front wing lift follows the height LUT");
    }
}

void TestAeroYaw()
{
    const SE::AeroParams& p = PorscheDesc().aero;
    const float speed = 200.0f * k_kmh;
    const SE::AeroForces straight = SE::EvaluateAero(p, StraightAero(p, speed));
    const SE::AeroForces yawed    = SE::EvaluateAero(p, StraightAero(p, speed, 20.0f));
    const float cos2 = cosf(20.0f / 57.2958f) * cosf(20.0f / 57.2958f);
    for (int e : { SE::AeroFrontWing, SE::AeroRearWing })
    {
        const SE::AeroParams::Yaw& yaw = e == SE::AeroFrontWing ? p.frontWing.yaw : p.rearWing.yaw;
        const float factor = yaw.peakMult * (1.0f - yaw.sideways * sinf((20.0f - yaw.peakDeg) / 57.2958f));
        const float ratio = yawed.elements[e].force.y / straight.elements[e].force.y;
        std::printf("  %s wing downforce at 20 deg yaw x%.3f (yaw factor %.3f x cos^2)\n",
                    e == SE::AeroFrontWing ? "front" : "rear", ratio, factor);
        Require(ratio < 1.0f && std::fabs(ratio / (factor * cos2) - 1.0f) < 0.005f, "yaw reduces wing downforce");
    }
}

nlohmann::json ReadJsonFile(const std::filesystem::path& path)
{
    std::ifstream file(path);
    return nlohmann::json::parse(file, nullptr, true, true);
}

void WriteJsonFile(const std::filesystem::path& path, const nlohmann::json& j)
{
    std::ofstream(path) << j.dump(2);
}

std::filesystem::path ScratchDir() { return std::filesystem::temp_directory_path() / "FoxVehicleTests"; }

// Loads a Porsche copy with one generated file edited.
bool LoadEdited(const char* file, const std::function<void(nlohmann::json&)>& edit, SE::VehicleDesc& desc,
                std::string& error)
{
    namespace fs = std::filesystem;
    const fs::path source = fs::absolute(k_vehiclePath).parent_path();
    const fs::path dir = ScratchDir();
    fs::create_directories(dir);
    nlohmann::json vehicle = ReadJsonFile(source / "vehicle.json");
    vehicle["layout"] = (source / vehicle.at("layout").get<std::string>()).generic_string();
    WriteJsonFile(dir / "vehicle.json", vehicle);
    for (const char* name : { "tires.json", "aero.json" })
    {
        nlohmann::json j = ReadJsonFile(source / name);
        if (std::string(name) == file)
            edit(j);
        WriteJsonFile(dir / name, j);
    }
    return SE::LoadVehicleDesc((dir / "vehicle.json").string(), desc, &error);
}

// Expects the edited copy to fail with an error naming the file and key.
void ExpectLoadError(const char* file, const std::function<void(nlohmann::json&)>& edit, const char* key)
{
    SE::VehicleDesc desc;
    std::string error;
    const bool loaded = LoadEdited(file, edit, desc, error);
    std::printf("  %s\n", error.c_str());
    Require(!loaded && error.find(file) != std::string::npos && error.find(key) != std::string::npos,
            "invalid generated file is rejected with its file and key");
}

void TestLoaderValidation()
{
    // Both shipped cars load (the Ferrari is CarSpawn.lua's default).
    SE::VehicleDesc ferrari;
    std::string error;
    Require(SE::LoadVehicleDesc("Assets/Vehicles/Ferrari488GTEEvo/vehicle.json", ferrari, &error), error.c_str());
    ExpectLoadError("tires.json", [](nlohmann::json& j) { j["front"]["lateral"]["extra"] = 1; },
                    "front.lateral.extra");
    ExpectLoadError("tires.json", [](nlohmann::json& j) { j["rear"]["longitudinal"]["brakingCurve"] = "Missing"; },
                    "rear.longitudinal.brakingCurve");
    ExpectLoadError("aero.json", [](nlohmann::json& j) { j["version"] = 2; }, "version");
    ExpectLoadError("aero.json", [](nlohmann::json& j) { j["diffuser"]["limits"] = { 0.01, 0.1 }; },
                    "diffuser.limits");
    ExpectLoadError("aero.json", [](nlohmann::json& j) { j["body"].erase("maxHeight"); }, "body.maxHeight");
    ExpectLoadError("tires.json", [](nlohmann::json& j) { j["front"]["verticalDamping"] = -1.0; },
                    "front.verticalDamping");
    // Tires exported before verticalDamping existed keep loading with the default.
    SE::VehicleDesc older;
    Require(LoadEdited("tires.json", [](nlohmann::json& j) {
                j["front"].erase("verticalDamping");
                j["rear"].erase("verticalDamping");
            }, older, error), error.c_str());
    Require(older.front.tire.verticalDamping == SE::TireParams{}.verticalDamping,
            "tires without verticalDamping use the default");
    std::filesystem::remove_all(ScratchDir());
}

// Throttle that holds a target speed.
float HoldSpeed(float speedKmh, float targetKmh)
{
    return std::clamp((targetKmh - speedKmh) * 0.2f + 0.5f, 0.0f, 1.0f);
}

void TestHeaveStop()
{
    // The front axle's compression past rest at 220 km/h, without and with a third-spring stop.
    const auto squat = [](float gap) {
        SE::PhysicsWorld world;
        SE::TransformComponent transform;
        SE::RigidBodyComponent body;
        SE::Vehicle car;
        world.AddStaticBox(SE::OBB::FromAABB({ -2000.0f, -1.0f, -2000.0f }, { 2000.0f, 0.0f, 20000.0f }), 1.0f, 0.0f);
        SE::VehicleDesc desc = PorscheDesc();
        desc.front.suspension.heaveStopGap = gap;
        std::string error;
        Require(car.Init(world, desc, &transform, &body, &error), error.c_str());
        SE::VehicleInput input;
        input.throttle = 1.0f;
        car.SetInput(input);
        for (float t = 0.0f; car.GetTelemetry().speed < 220.0f * k_kmh && t < 40.0f; t += k_dt)
            world.Step(k_dt);
        float sum = 0.0f;
        int samples = 0;
        for (float t = 0.0f; t < 4.0f; t += k_dt)
        {
            input.throttle = HoldSpeed(car.GetTelemetry().speed * 3.6f, 220.0f);
            car.SetInput(input);
            world.Step(k_dt);
            if (t < 2.0f)
                continue;
            const auto& wheels = car.GetTelemetry().wheels;
            sum += 0.5f * (wheels[0].compression + wheels[1].compression) - desc.front.suspension.droopTravel;
            ++samples;
        }
        return sum / static_cast<float>(samples);
    };
    const float gap = 0.0015f;
    const float free = squat(-1.0f), stopped = squat(gap);
    std::printf("  front squat at 220 km/h: %.1f mm free, %.1f mm on a %.1f mm stop\n", free * 1000.0f, stopped * 1000.0f,
                gap * 1000.0f);
    Require(free > gap + 0.002f, "downforce squats the front past the stop's gap");
    Require(stopped > gap && stopped < gap + 0.001f, "the heave stop holds the front axle at its gap");
}

void TestAeroSquatAtSpeed()
{
    TestTrack track;
    track.Run(1.0f, {});
    SE::VehicleInput input;
    input.throttle = 1.0f;
    track.car.SetInput(input);
    for (float t = 0.0f; track.SpeedKmh() < 250.0f && t < 40.0f; t += k_dt)
        track.world.Step(k_dt);
    Require(track.SpeedKmh() >= 250.0f, "the car reaches 250 km/h");

    const auto& tm = track.car.GetTelemetry();
    float loads = 0.0f, downforce = 0.0f, front = 0.0f, drag = 0.0f, rhFront = 0.0f, rhRear = 0.0f, speed = 0.0f;
    int samples = 0;
    for (float t = 0.0f; t < 6.0f; t += k_dt)
    {
        input.throttle = HoldSpeed(track.SpeedKmh(), 250.0f);
        track.Run(k_dt, input);
        if (t < 4.0f)
            continue;
        loads += tm.wheels[0].load + tm.wheels[1].load + tm.wheels[2].load + tm.wheels[3].load;
        downforce += tm.downforceFront + tm.downforceRear;
        front += tm.downforceFront;
        drag += tm.drag;
        rhFront += tm.rideHeightFront;
        rhRear += tm.rideHeightRear;
        speed += tm.speed;
        ++samples;
    }
    const float n = static_cast<float>(samples);
    loads /= n; downforce /= n; front /= n; drag /= n; rhFront /= n; rhRear /= n; speed /= n;
    const auto& desc = track.car.GetDesc();
    const float weight = desc.chassis.mass * 9.81f;
    const float q = 0.5f * desc.aero.airDensity * speed * speed;
    std::printf("  %.1f km/h: wheel loads - weight %.0f N, downforce %.0f N, drag %.0f N\n", speed * 3.6f,
                loads - weight, downforce, drag);
    std::printf("  Cl*A %.3f, Cd*A %.3f m^2, front balance %.1f%%, ride height front %.1f mm (static %.1f), "
                "rear %.1f mm (static %.1f)\n",
                downforce / q, drag / q, 100.0f * front / downforce, rhFront * 1000.0f,
                desc.aero.staticRideHeight[0] * 1000.0f, rhRear * 1000.0f, desc.aero.staticRideHeight[1] * 1000.0f);
    Require(std::fabs(loads - weight - downforce) < 0.03f * downforce, "wheel loads carry weight plus downforce");
    Require(rhFront < desc.aero.staticRideHeight[0] && rhRear < desc.aero.staticRideHeight[1],
            "downforce squats both axles below the static ride height");
}

struct SkidpadResult
{
    float lateralG = 0.0f;
    float speedKmh = 0.0f;
};

// Follows a right-hand circle while the target speed rises 1 km/h per second;
// returns the highest 1 s mean lateral acceleration reached within 1.5 m of
// the circle.
SkidpadResult Skidpad(float radius, float startKmh, float endKmh)
{
    TestTrack track;
    track.Run(1.0f, {});
    SE::VehicleInput input;
    input.throttle = 1.0f;
    track.car.SetInput(input);
    for (float t = 0.0f; track.SpeedKmh() < startKmh && t < 30.0f; t += k_dt)
        track.world.Step(k_dt);

    const auto& desc = track.car.GetDesc();
    const float wheelbase = desc.aero.frontAxleZ - desc.aero.rearAxleZ;
    const float maxSteer = desc.front.maxSteerAngleDeg / 57.2958f;
    const float cx = track.transform.position.x + radius, cz = track.transform.position.z;
    constexpr float k_rampKmhPerS = 1.0f, k_settle = 4.0f, k_average = 1.0f;
    SkidpadResult best;
    float lateral = 0.0f;
    for (float t = 0.0f; t < k_settle + (endKmh - startKmh) / k_rampKmhPerS; t += k_dt)
    {
        const SE::PhysicsWorld::BodyState state = track.world.GetBodyState(track.car.GetBody());
        const float dx = state.position.x - cx, dz = state.position.z - cz;
        const float dist = sqrtf(dx * dx + dz * dz);
        const float error = dist - radius; // > 0 outside the circle
        const float tangent = atan2f(dz / dist, -dx / dist);
        float courseError = tangent - atan2f(state.linearVelocity.x, state.linearVelocity.z);
        courseError = atan2f(sinf(courseError), cosf(courseError));
        if (std::fabs(error) > 6.0f)
            break; // lost the circle

        const float steer = atanf(wheelbase / radius) + 0.02f * error + 0.5f * courseError;
        const float target = startKmh + k_rampKmhPerS * (std::max)(t - k_settle, 0.0f);
        input.steer = std::clamp(steer / maxSteer, -1.0f, 1.0f);
        input.throttle = HoldSpeed(track.SpeedKmh(), target);
        track.Run(k_dt, input);
        lateral += (std::fabs(track.car.GetTelemetry().acceleration.x) - lateral) * k_dt / k_average;
        if (t > k_settle && std::fabs(error) < 1.5f && lateral / 9.81f > best.lateralG)
            best = { lateral / 9.81f, track.SpeedKmh() };
    }
    return best;
}

void TestWheelSpinOnAxis()
{
    TestTrack track;
    track.Run(1.0f, {});
    SE::VehicleInput drive;
    drive.throttle = 0.4f;
    drive.steer = 0.25f;
    track.car.SetInput(drive);
    const auto& desc = track.car.GetDesc();
    float maxAxisDrift = 0.0f;
    for (int step = 0; step < 360; ++step)
    {
        track.world.Step(k_dt);
        for (int w = 0; w < SE::VehicleDesc::WheelCount; ++w)
        {
            const XMMATRIX wheelM   = track.car.GetWheelLocalMatrix(w);
            const XMMATRIX spindleM = track.car.GetSpindleLocalMatrix(w);
            // Any point on the wheel's local X spin axis (e.g. outer rim face) must stay fixed
            // in the spindle frame regardless of spin angle — zero off-center orbit or wobble.
            const float sign = (w % 2 == 1) ? 1.0f : -1.0f;
            const XMVECTOR rimCenter = XMVectorSet(sign * 0.2f, 0.0f, 0.0f, 1.0f);
            const XMVECTOR pWheel   = XMVector3TransformCoord(rimCenter, wheelM);
            const XMVECTOR pSpindle = XMVector3TransformCoord(rimCenter, spindleM);
            const float drift = XMVectorGetX(XMVector3Length(XMVectorSubtract(pWheel, pSpindle)));
            maxAxisDrift = (std::max)(maxAxisDrift, drift);

            // Negative setup camber must lean the spindle's local +Y axis inboard (+X for left, -X for right)
            // independently of wheel spin.
            const XMVECTOR spindleUp = XMVector3TransformNormal(XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), spindleM);
            const float steer = track.car.GetTelemetry().wheels[w].steerAngle;
            const XMVECTOR unsteeredUp = XMVector3TransformNormal(spindleUp, XMMatrixRotationY(-steer));
            const float camberRad = XMConvertToRadians(desc.AxleOf(w).camberDeg);
            const float expectedX = -sign * sinf(-camberRad);
            Require(std::fabs(XMVectorGetX(unsteeredUp) - expectedX) < 1e-4f,
                    "visual setup camber leans wheel top inboard");
        }
    }
    std::printf("  max rim-axis drift over 3 s of rolling + steering: %.6f m\n", maxAxisDrift);
    Require(maxAxisDrift < 1e-5f, "wheel spins purely about its cambered spindle axis without wobble");
}

// Ground built from strips along +Z: each strip spans [x0, x1] at height h
// (linear across the strip from h0 to h1) and z in [z0, z1], with a surface.
struct Strip
{
    float x0, x1, h0, h1, z0, z1;
    SE::SurfaceId surface;
};

std::function<void(SE::PhysicsWorld&)> StripGround(std::vector<Strip> strips)
{
    return [strips = std::move(strips)](SE::PhysicsWorld& world) {
        std::vector<XMFLOAT3> vertices;
        std::vector<uint32_t> indices;
        std::vector<SE::SurfaceId> surfaces;
        for (const Strip& s : strips)
        {
            const uint32_t base = static_cast<uint32_t>(vertices.size());
            vertices.push_back({ s.x0, s.h0, s.z0 });
            vertices.push_back({ s.x1, s.h1, s.z0 });
            vertices.push_back({ s.x0, s.h0, s.z1 });
            vertices.push_back({ s.x1, s.h1, s.z1 });
            // Clockwise seen from above (+Y) in the engine's left-handed frame.
            for (uint32_t i : { 0u, 2u, 1u, 1u, 2u, 3u })
                indices.push_back(base + i);
            surfaces.insert(surfaces.end(), 2, s.surface);
        }
        std::string error;
        const auto collider = SE::PhysicsWorld::BuildStaticMeshCollider(vertices, indices, &error, surfaces);
        Require(collider != nullptr, error.c_str());
        world.AddStaticMesh(collider, {}, {}, { 1.0f, 1.0f, 1.0f }, 1.0f);
    };
}

// Coasting and braking on grass: low grip, rolling resistance and sink, and the
// wheels report the surface they run on.
void TestSurfaceGripAndResistance()
{
    const SE::SurfaceId road = SE::InternSurface("test_road");
    const SE::SurfaceId grass = SE::InternSurface("test_grass");
    auto surfaces = std::make_shared<SE::SurfaceTable>();
    SE::SurfaceProperties grassProperties;
    grassProperties.type = SE::SurfaceType::Grass;
    grassProperties.grip = 0.45f;
    grassProperties.rollingResistance = 0.086f; // LMU grass Resistance=3000 (import_lmu_track.py)
    grassProperties.sink = 0.03f;
    grassProperties.legal = false;
    surfaces->Set("test_road", {});
    surfaces->Set("test_grass", grassProperties);

    struct Run { float coastKmh, brakeMetres; SE::SurfaceId wheelSurface; };
    auto run = [&](SE::SurfaceId surface) {
        TestTrack track(StripGround({ { -50.0f, 50.0f, 0.0f, 0.0f, -50.0f, 5000.0f, surface } }), 0.0f, surfaces);
        track.Run(1.0f, {});
        SE::VehicleInput full;
        full.throttle = 1.0f;
        full.steer = 0.0f;
        track.car.SetInput(full);
        for (float t = 0.0f; track.SpeedKmh() < 100.0f && t < 30.0f; t += k_dt)
            track.world.Step(k_dt);
        Require(track.SpeedKmh() >= 100.0f, "the car reaches 100 km/h");
        track.car.SelectGear(0);
        track.Run(3.0f, {}); // coast in neutral
        Run result { track.SpeedKmh(), 0.0f, track.car.GetTelemetry().wheels[0].surface };
        track.car.SelectGear(1);
        const XMFLOAT3 start = track.transform.position;
        SE::VehicleInput brake;
        brake.brake = 1.0f;
        track.Run(12.0f, brake);
        result.brakeMetres = Planar(track.transform.position, start);
        return result;
    };
    const Run onRoad = run(road), onGrass = run(grass);
    std::printf("  road: %.1f km/h after 3 s coasting from 100, stops in %.1f m\n", onRoad.coastKmh, onRoad.brakeMetres);
    std::printf("  grass: %.1f km/h after 3 s coasting from 100, stops in %.1f m\n", onGrass.coastKmh, onGrass.brakeMetres);
    Require(onRoad.wheelSurface == road && onGrass.wheelSurface == grass, "wheels report the surface under them");
    Require(onGrass.coastKmh < onRoad.coastKmh - 6.0f, "grass rolling resistance slows a coasting car");
    Require(onGrass.brakeMetres > 1.4f * onRoad.brakeMetres, "low grass grip lengthens braking");
}

struct KerbCrossing
{
    float maxLoadRatio = 0.0f;   // highest wheel load / static load
    float loadShake    = 0.0f;   // mean step-to-step change of the left wheels' load around the kerb, N
    float airborne     = 0.0f;   // s with a wheel off the ground
    float maxYawRate   = 0.0f;   // rad/s
    float maxRollRate  = 0.0f;   // rad/s
};

// The car runs straight at 120 km/h, yawed 3 degrees toward a kerb 14 m to its
// left that its left wheels cross. kerbHeight shapes a raised kerb (sloped 0.1 m
// edges); surface supplies the procedural bumps.
KerbCrossing CrossKerb(float kerbHeight, float kerbWidth, SE::SurfaceId kerb,
                       const std::shared_ptr<const SE::SurfaceTable>& surfaces)
{
    constexpr float k_edge = 0.1f, k_x0 = -6.0f, k_road = 0.0f;
    const float x1 = k_x0 - k_edge, x2 = x1 - kerbWidth, x3 = x2 - k_edge;
    const SE::SurfaceId road = SE::InternSurface("test_road");
    TestTrack track(StripGround({
                        { k_x0, 50.0f, k_road, k_road, -50.0f, 3000.0f, road },
                        { x1, k_x0, kerbHeight, k_road, -50.0f, 3000.0f, kerb },
                        { x2, x1, kerbHeight, kerbHeight, -50.0f, 3000.0f, kerb },
                        { x3, x2, k_road, kerbHeight, -50.0f, 3000.0f, kerb },
                        { -50.0f, x3, k_road, k_road, -50.0f, 3000.0f, road } }),
                    -3.0f, surfaces, 8.0f);
    track.Run(0.5f, {});
    // Accelerate along the initial heading, then hold 120 km/h with the wheel straight.
    SE::VehicleInput input;
    float staticLoad[SE::VehicleDesc::WheelCount];
    for (int w = 0; w < SE::VehicleDesc::WheelCount; ++w)
        staticLoad[w] = track.car.GetTelemetry().wheels[w].load;
    KerbCrossing result;
    double shake = 0.0;
    float previousLoad[SE::VehicleDesc::WheelCount] = {};
    int samples = 0;
    bool passed = false, upToSpeed = false;
    for (float t = 0.0f; t < 40.0f && !passed; t += k_dt)
    {
        input.throttle = HoldSpeed(track.SpeedKmh(), 120.0f);
        track.Run(k_dt, input);
        const auto& tm = track.car.GetTelemetry();
        const float x = track.transform.position.x;
        if (!upToSpeed)
        {
            upToSpeed = track.SpeedKmh() >= 115.0f;
            Require(x > k_x0 + 2.0f, "the car is up to speed before the kerb");
            continue;
        }
        // From the front-left wheel reaching the kerb until the rear-left leaves it.
        const bool onKerb = x < k_x0 + 1.2f && x > x3 - 1.2f;
        passed = x < x3 - 1.5f;
        if (!onKerb)
            continue;
        const auto state = track.world.GetBodyState(track.car.GetBody());
        const XMVECTOR rotation = XMLoadFloat4(&state.rotation);
        const XMVECTOR local = XMVector3InverseRotate(XMLoadFloat3(&state.angularVelocity), rotation);
        result.maxYawRate = (std::max)(result.maxYawRate, std::fabs(XMVectorGetY(local)));
        result.maxRollRate = (std::max)(result.maxRollRate, std::fabs(XMVectorGetZ(local)));
        bool off = false;
        for (int w = 0; w < SE::VehicleDesc::WheelCount; ++w)
        {
            result.maxLoadRatio = (std::max)(result.maxLoadRatio, tm.wheels[w].load / staticLoad[w]);
            off = off || tm.wheels[w].load <= 0.0f;
        }
        if (off)
            result.airborne += k_dt;
        for (int w : { SE::VehicleDesc::FrontLeft, SE::VehicleDesc::RearLeft })
        {
            if (samples > 0)
                shake += std::fabs(tm.wheels[w].load - previousLoad[w]);
            previousLoad[w] = tm.wheels[w].load;
        }
        ++samples;
    }
    Require(passed && samples > 1, "the car crosses the kerb");
    result.loadShake = static_cast<float>(shake / (2.0 * (samples - 1)));
    return result;
}

// A flat painted kerb rides like the road; a ridged rumble strip shakes the
// wheel loads; a tall sausage kerb throws the car (load spikes, airborne
// wheels, yaw and roll kicks).
void TestKerbs()
{
    auto surfaces = std::make_shared<SE::SurfaceTable>();
    surfaces->Set("test_road", {});
    SE::SurfaceProperties flat;
    flat.type = SE::SurfaceType::Kerb;
    flat.grip = 0.98f;
    flat.bumpAmplitude = 0.0002f;
    flat.bumpWavelength = 0.5f;
    flat.legal = false;
    SE::SurfaceProperties ridge = flat;
    ridge.bumpAmplitude = 0.04f; // LMU RmblRidge
    ridge.bumpWavelength = 0.2f;
    surfaces->Set("test_kerb_flat", flat);
    surfaces->Set("test_kerb_ridge", ridge);
    surfaces->Set("test_kerb_sausage", flat);
    const KerbCrossing painted = CrossKerb(0.01f, 0.6f, SE::InternSurface("test_kerb_flat"), surfaces);
    const KerbCrossing ridged = CrossKerb(0.02f, 0.6f, SE::InternSurface("test_kerb_ridge"), surfaces);
    const KerbCrossing sausage = CrossKerb(0.12f, 0.25f, SE::InternSurface("test_kerb_sausage"), surfaces);
    for (auto [name, k] : { std::pair<const char*, KerbCrossing>{ "painted", painted },
                            { "ridged", ridged }, { "sausage", sausage } })
        std::printf("  %-8s max load x%.2f, left load shake %5.0f N/step, airborne %.3f s, yaw rate %.3f, "
                    "roll rate %.3f rad/s\n",
                    name, k.maxLoadRatio, k.loadShake, k.airborne, k.maxYawRate, k.maxRollRate);
    Require(painted.airborne == 0.0f && painted.maxLoadRatio < 1.6f, "a painted kerb rides like the road");
    Require(ridged.loadShake > 3.0f * painted.loadShake, "a ridged rumble strip shakes the wheel loads");
    Require(sausage.maxLoadRatio > 1.5f * painted.maxLoadRatio, "a sausage kerb spikes the wheel load");
    Require(sausage.maxRollRate > 3.0f * painted.maxRollRate, "a sausage kerb kicks the car into roll");
}

// Moving through gravel slows and shakes the car without beaching it; trying
// to launch at high RPM from a standstill digs the driven wheels in and beaches
// the car, while a gentle low-RPM pull-away creeps out.
void TestGravel()
{
    const SE::SurfaceId road = SE::InternSurface("test_road");
    const SE::SurfaceId gravel = SE::InternSurface("test_gravel");
    auto surfaces = std::make_shared<SE::SurfaceTable>();
    surfaces->Set("test_road", {});
    SE::SurfaceProperties gp;
    gp.type = SE::SurfaceType::Gravel;
    gp.grip = 0.61f;
    gp.rollingResistance = 0.222f;
    gp.bumpAmplitude = 0.1f;
    gp.bumpWavelength = 4.0f;
    gp.sink = 0.035f;
    gp.legal = false;
    surfaces->Set("test_gravel", gp);

    struct Cross { float entryKmh, exitKmh, z, loadShake, maxDig; };
    auto crossGravel = [&](float throttle, bool tc) {
        TestTrack track(StripGround({
            { -50.0f, 50.0f, 0.0f, 0.0f, -50.0f, 200.0f, road },
            { -50.0f, 50.0f, 0.0f, 0.0f, 200.0f, 250.0f, gravel },
            { -50.0f, 50.0f, 0.0f, 0.0f, 250.0f, 600.0f, road } }), 0.0f, surfaces);
        track.car.SetTractionControl(tc);
        track.Run(0.5f, {});
        SE::VehicleInput input;
        for (float t = 0.0f; track.transform.position.z < 200.0f && t < 15.0f; t += k_dt)
        {
            input.throttle = HoldSpeed(track.SpeedKmh(), 100.0f);
            track.Run(k_dt, input);
        }
        const float entryKmh = track.SpeedKmh();
        if (throttle == 0.0f)
            track.car.SelectGear(0);
        double shake = 0.0;
        float prevLoad[SE::VehicleDesc::WheelCount] = {};
        float maxDig = 0.0f;
        int samples = 0;
        input.throttle = throttle;
        for (float t = 0.0f; track.transform.position.z < 252.0f && t < 10.0f; t += k_dt)
        {
            track.Run(k_dt, input);
            const auto& tm = track.car.GetTelemetry();
            for (int w = 0; w < SE::VehicleDesc::WheelCount; ++w)
            {
                maxDig = (std::max)(maxDig, tm.wheels[w].digDepth);
                if (samples > 0)
                    shake += std::fabs(tm.wheels[w].load - prevLoad[w]);
                prevLoad[w] = tm.wheels[w].load;
            }
            ++samples;
        }
        const float loadShake = samples > 1 ? static_cast<float>(shake / (4.0 * (samples - 1))) : 0.0f;
        return Cross { entryKmh, track.SpeedKmh(), track.transform.position.z, loadShake, maxDig };
    };
    const Cross driven = crossGravel(1.0f, false);
    const Cross coast = crossGravel(0.0f, true);
    std::printf("  moving 50 m gravel (full, TC off): %.1f -> %.1f km/h, load shake %.0f N/step, max dig %.3f m\n",
                driven.entryKmh, driven.exitKmh, driven.loadShake, driven.maxDig);
    std::printf("  moving 50 m gravel (coasting):     %.1f -> %.1f km/h, load shake %.0f N/step, max dig %.3f m\n",
                coast.entryKmh, coast.exitKmh, coast.loadShake, coast.maxDig);
    Require(driven.z >= 250.0f && driven.exitKmh > 60.0f, "moving car drives cleanly through gravel");
    Require(coast.z >= 250.0f && coast.exitKmh < coast.entryKmh - 15.0f, "coasting through gravel scrubs substantial speed");
    Require(driven.loadShake > 150.0f, "gravel feels very bumpy");
    Require(driven.maxDig < 0.005f && coast.maxDig < 0.005f, "moving car does not dig into gravel");

    struct Launch { float speedKmh, distance, rearDig, rearLoad, peakRpm; };
    auto launchFromRest = [&](float throttle, bool tc) {
        TestTrack track(StripGround({ { -50.0f, 50.0f, 0.0f, 0.0f, -50.0f, 500.0f, gravel } }), 0.0f, surfaces);
        track.car.SetTractionControl(tc);
        track.Run(0.5f, {});
        const XMFLOAT3 start = track.transform.position;
        SE::VehicleInput input;
        input.throttle = throttle;
        float peakRpm = 0.0f;
        for (float t = 0.0f; t < 4.0f; t += k_dt)
        {
            track.Run(k_dt, input);
            peakRpm = (std::max)(peakRpm, track.car.GetTelemetry().engineRpm);
        }
        const auto& tm = track.car.GetTelemetry();
        return Launch {
            track.SpeedKmh(),
            Planar(track.transform.position, start),
            0.5f * (tm.wheels[2].digDepth + tm.wheels[3].digDepth),
            0.5f * (tm.wheels[2].load + tm.wheels[3].load),
            peakRpm
        };
    };
    const Launch gentle  = launchFromRest(0.42f, false);
    const Launch highRpm = launchFromRest(1.00f, false);
    const Launch tcFull  = launchFromRest(1.00f, true);
    std::printf("  stationary gentle (0.42, TC off): %.1f km/h, %.1f m, peak %.0f rpm, dig %.3f m, rear load %.0f N\n",
                gentle.speedKmh, gentle.distance, gentle.peakRpm, gentle.rearDig, gentle.rearLoad);
    std::printf("  stationary full   (1.00, TC off): %.1f km/h, %.1f m, peak %.0f rpm, dig %.3f m, rear load %.0f N\n",
                highRpm.speedKmh, highRpm.distance, highRpm.peakRpm, highRpm.rearDig, highRpm.rearLoad);
    std::printf("  stationary full   (1.00, TC on ): %.1f km/h, %.1f m, peak %.0f rpm, dig %.3f m, rear load %.0f N\n",
                tcFull.speedKmh, tcFull.distance, tcFull.peakRpm, tcFull.rearDig, tcFull.rearLoad);
    Require(gentle.speedKmh > 12.0f && gentle.distance > 7.0f && gentle.rearDig < 0.02f,
            "gentle low-RPM pull-away climbs out of gravel");
    Require(highRpm.rearDig > 0.08f && highRpm.speedKmh < 5.0f,
            "high-RPM stationary launch digs in and beaches the car");
}

void PrintRealLifeCheck()
{
    for (auto [radius, start, end] : { std::tuple<float, float, float>{ 40.0f, 60.0f, 130.0f },
                                       std::tuple<float, float, float>{ 200.0f, 160.0f, 260.0f } })
    {
        const SkidpadResult r = Skidpad(radius, start, end);
        std::printf("  skidpad R %.0f m: %.2f g at %.0f km/h\n", radius, r.lateralG, r.speedKmh);
    }

    TestTrack track;
    track.Run(1.0f, {});
    SE::VehicleInput input;
    input.throttle = 1.0f;
    track.car.SetInput(input);
    for (float t = 0.0f; track.SpeedKmh() < 200.0f && t < 30.0f; t += k_dt)
        track.world.Step(k_dt);
    const XMFLOAT3 start = track.transform.position;
    SE::VehicleInput brake;
    brake.brake = 1.0f;
    track.car.SetInput(brake);
    float t = 0.0f;
    for (; track.SpeedKmh() > 0.5f && t < 15.0f; t += k_dt)
        track.world.Step(k_dt);
    std::printf("  200-0 km/h braking: %.1f m in %.2f s\n", Planar(track.transform.position, start), t);
}
}

// Full lock and full throttle from rest with TC off and the automatic (the
// demo's default gearbox). Downshifts while the rear tires hook up used to pull
// the crank down to the slowing wheels (867 rpm, a stall mid-donut), and too
// little sliding friction let the slicks spin up in 3rd and 4th.
void TestDonutKeepsEngineRunning()
{
    TestTrack track;
    track.car.SetTractionControl(false);
    track.Run(1.0f, {});

    SE::VehicleInput input;
    input.throttle = 1.0f;
    input.steer = 1.0f;
    track.car.SetInput(input);

    float totalYaw = 0.0f;
    float prevYaw = track.transform.eulerDeg.y;
    float minRpm = 1e9f;
    int maxGear = 1;
    for (float t = 0.0f; t < 6.0f; t += k_dt)
    {
        track.world.Step(k_dt);
        float dy = track.transform.eulerDeg.y - prevYaw;
        while (dy > 180.0f) dy -= 360.0f;
        while (dy < -180.0f) dy += 360.0f;
        totalYaw += dy;
        prevYaw = track.transform.eulerDeg.y;
        const auto& tm = track.car.GetTelemetry();
        maxGear = (std::max)(maxGear, tm.gear);
        if (t > 1.5f)
            minRpm = (std::min)(minRpm, tm.engineRpm);
    }
    std::printf("  6 s full-lock donut (TC off, automatic): total yaw %.0f deg, min %.0f rpm, top gear %d\n",
                totalYaw, minRpm, maxGear);
    Require(totalYaw > 540.0f, "TC-off full-lock donut keeps rotating");
    Require(minRpm > track.car.GetDesc().engine.idleRpm, "engine stays above idle through the donut's shifts");
    Require(maxGear <= 2, "slicks cannot spin up in the higher gears from rest");
}

// Locked wheels slide at about 0.7-0.8 of peak friction on dry asphalt: longer
// stops than ABS braking, but not ice.
void TestLockedWheelBraking()
{
    float distance[2] = {};
    for (int abs = 0; abs < 2; ++abs)
    {
        TestTrack track;
        track.car.SetAbs(abs == 1);
        track.Run(1.0f, {});
        SE::VehicleInput full;
        full.throttle = 1.0f;
        track.car.SetInput(full);
        while (track.SpeedKmh() < 100.0f)
            track.world.Step(k_dt);
        const XMFLOAT3 start = track.transform.position;
        SE::VehicleInput brake;
        brake.brake = 1.0f;
        track.Run(6.0f, brake);
        distance[abs] = Planar(track.transform.position, start);
    }
    const float ratio = distance[0] / distance[1];
    std::printf("  100-0 km/h locked %.1f m, ABS %.1f m (x%.2f)\n", distance[0], distance[1], ratio);
    Require(ratio > 1.15f && ratio < 1.6f, "locked-wheel stop is 15-60% longer than with ABS");
}

// Tire smoke intensity stays zero during clean rolling, and rises strongly
// during brake lockup (ABS off), wheelspin/donut (TC off) and sideways sliding.
void TestTireSmokeTelemetry()
{
    // 1. Clean acceleration with TC on stays nearly smoke-free; ABS-off lockup smokes heavily.
    {
        TestTrack track;
        track.Run(1.0f, {});
        SE::VehicleInput accel;
        accel.throttle = 1.0f;
        track.car.SetInput(accel);
        float maxCleanSmoke = 0.0f;
        while (track.SpeedKmh() < 100.0f)
        {
            track.world.Step(k_dt);
            for (const auto& w : track.car.GetTelemetry().wheels)
                maxCleanSmoke = (std::max)(maxCleanSmoke, w.smokeIntensity);
        }

        track.car.SetAbs(false);
        SE::VehicleInput brake;
        brake.brake = 1.0f;
        track.car.SetInput(brake);
        float maxLockupSmoke = 0.0f;
        for (float t = 0.0f; t < 2.0f; t += k_dt)
        {
            track.world.Step(k_dt);
            for (const auto& w : track.car.GetTelemetry().wheels)
                maxLockupSmoke = (std::max)(maxLockupSmoke, w.smokeIntensity);
        }
        std::printf("  clean accel max smoke %.2f, ABS-off lockup max smoke %.2f\n",
                    maxCleanSmoke, maxLockupSmoke);
        Require(maxCleanSmoke < 0.25f, "clean TC-on acceleration stays mostly smoke-free");
        Require(maxLockupSmoke > 0.8f, "ABS-off brake lockup produces strong tire smoke");
    }

    // 2. Low-speed brake lockup produces much lighter smoke than a high-speed lockup.
    {
        TestTrack track;
        track.Run(1.0f, {});
        track.body.velocity = { 0.0f, 0.0f, 8.0f }; // ~29 km/h
        track.car.SetAbs(false);
        SE::VehicleInput brake;
        brake.brake = 1.0f;
        track.car.SetInput(brake);
        float maxLowSpeedSmoke = 0.0f;
        for (float t = 0.0f; t < 1.0f; t += k_dt)
        {
            track.world.Step(k_dt);
            for (const auto& w : track.car.GetTelemetry().wheels)
                maxLowSpeedSmoke = (std::max)(maxLowSpeedSmoke, w.smokeIntensity);
        }
        std::printf("  low-speed (29 km/h) lockup max smoke %.2f\n", maxLowSpeedSmoke);
        Require(maxLowSpeedSmoke > 0.03f && maxLowSpeedSmoke < 0.35f,
                "low-speed lockup produces noticeably lighter smoke than high-speed lockup");
    }

    // 3. Sideways slide produces strong lateral smoke.
    {
        TestTrack track;
        track.Run(1.0f, {});
        track.body.velocity = { 20.0f, 0.0f, 0.0f };
        float maxSlideSmoke = 0.0f;
        for (float t = 0.0f; t < 1.0f; t += k_dt)
        {
            track.world.Step(k_dt);
            for (const auto& w : track.car.GetTelemetry().wheels)
                maxSlideSmoke = (std::max)(maxSlideSmoke, w.smokeIntensity);
        }
        std::printf("  broadside slide max smoke %.2f\n", maxSlideSmoke);
        Require(maxSlideSmoke > 0.8f, "sideways slide produces strong tire smoke");
        for (const auto& w : track.car.GetTelemetry().wheels)
            Require(w.availableForce > 1000.0f, "a loaded wheel reports the force its tire can carry (drives the skid sound)");
    }
}

// Full throttle on corner exit with TC on stays composed, while TC off spins out.
void TestCornerExitTcPreventsSpin()
{
    auto runExit = [](bool tc) {
        TestTrack track;
        track.car.SetTractionControl(tc);
        track.Run(1.0f, {});
        SE::VehicleInput input;
        input.throttle = 1.0f;
        track.car.SetInput(input);
        for (float t = 0.0f; track.SpeedKmh() < 80.0f && t < 15.0f; t += k_dt)
            track.world.Step(k_dt);
        for (float t = 0.0f; t < 2.0f; t += k_dt)
        {
            input.steer = 0.28f * (std::min)(t / 0.5f, 1.0f);
            input.throttle = HoldSpeed(track.SpeedKmh(), 80.0f);
            track.Run(k_dt, input);
        }
        float maxBetaDeg = 0.0f;
        input.throttle = 1.0f;
        for (float t = 0.0f; t < 2.5f; t += k_dt)
        {
            track.Run(k_dt, input);
            const auto state = track.world.GetBodyState(track.car.GetBody());
            const XMVECTOR v = XMVector3InverseRotate(XMLoadFloat3(&state.linearVelocity),
                                                      XMLoadFloat4(&state.rotation));
            const float beta = std::fabs(atan2f(XMVectorGetX(v), (std::max)(std::fabs(XMVectorGetZ(v)), 0.5f))) * 57.2958f;
            maxBetaDeg = (std::max)(maxBetaDeg, beta);
        }
        return maxBetaDeg;
    };
    const float betaOn  = runExit(true);
    const float betaOff = runExit(false);
    std::printf("  80 km/h corner exit full throttle max |beta|: TC on %.1f deg, TC off %.1f deg\n",
                betaOn, betaOff);
    Require(betaOn < 10.0f, "TC keeps corner-exit sideslip controlled");
    Require(betaOff > 20.0f, "TC off spins the rear under full corner-exit throttle");
}

// A thumbstick through the gamepad steering: full lock at a standstill, a few
// degrees at speed, countersteer with the stick released in a slide, and
// straight again after reversing.
void TestGamepadSteering()
{
    SE::VehicleInput input;
    input.gamepadSteering = true;
    const auto wheelDeg = [](const TestTrack& t) {
        return t.car.GetSteeringWheel() * t.car.GetDesc().front.maxSteerAngleDeg;
    };
    {
        TestTrack track;
        const float lock = track.car.GetDesc().front.maxSteerAngleDeg;
        input.steer = 1.0f;
        track.Run(1.5f, input);
        Require(wheelDeg(track) > 0.99f * lock, "full stick at a standstill is full lock");
        input.steer = 0.0f;
        track.car.SetInput(input);
        track.car.Reset({ 0.0f, 0.0f, 0.0f }, 0.0f);
        Require(track.car.GetSteeringWheel() == 0.0f, "a reset centres the steering");
        input.throttle = 1.0f;
        track.car.SetInput(input);
        for (float t = 0.0f; track.SpeedKmh() < 160.0f && t < 20.0f; t += k_dt)
            track.world.Step(k_dt);
        input.throttle = 0.3f;
        input.steer = -1.0f;
        track.Run(1.0f, input);
        const float left = wheelDeg(track);
        std::printf("  full left stick at 160 km/h: %.1f of %.1f deg, %.2f g\n", left, lock,
                    track.car.GetTelemetry().acceleration.x / 9.81f);
        Require(left < -2.0f && left > -6.0f, "full stick at speed stays near the tires' peak slip");
        Require(track.car.GetTelemetry().acceleration.x < -1.3f * 9.81f, "and still corners hard");
        input.steer = 0.0f;
        track.Run(2.0f, input);
        Require(std::fabs(wheelDeg(track)) < 0.2f, "a released stick runs straight");
    }
    {
        // Sliding to the car's right (its tail stepped out in a left turn).
        TestTrack track;
        track.Run(1.0f, input);
        track.body.velocity = { 8.0f, 0.0f, 25.0f };
        track.Run(k_dt * 3.0f, input);
        std::printf("  released stick, sliding right: %.1f deg\n", wheelDeg(track));
        Require(wheelDeg(track) > 4.0f, "a released stick steers into the slide");
    }
    {
        TestTrack track;
        track.Run(1.0f, input);
        track.car.SelectGear(-1);
        input.throttle = 0.4f;
        input.steer = 1.0f;
        track.Run(2.0f, input);
        Require(track.SpeedKmh() < -3.0f, "the car reverses");
        input.steer = 0.0f;
        track.Run(2.0f, input);
        std::printf("  released stick in reverse at %.0f km/h: %.2f deg\n", track.SpeedKmh(), wheelDeg(track));
        Require(std::fabs(wheelDeg(track)) < 0.5f, "a released stick reverses straight");
    }
}

// GT3 traction control levels 0..10 trade safety against exit speed: higher
// levels keep sideslip tighter but hold back corner-exit acceleration.
void TestTractionControlLevels()
{
    struct ExitMetric { float maxBetaDeg; float endKmh; };
    auto runExit = [](int tcLevel, float steer, float settleSeconds, float unwindSeconds) {
        TestTrack track;
        track.car.SetTractionControlLevel(tcLevel);
        Require(track.car.GetTractionControlLevel() == tcLevel, "TC level stored");
        Require(track.car.IsTractionControlEnabled() == (tcLevel > 0), "TC enabled matches level > 0");
        track.Run(1.0f, {});
        SE::VehicleInput input;
        input.throttle = 1.0f;
        track.car.SetInput(input);
        for (float t = 0.0f; track.SpeedKmh() < 80.0f && t < 15.0f; t += k_dt)
            track.world.Step(k_dt);
        for (float t = 0.0f; t < settleSeconds; t += k_dt)
        {
            input.steer = steer * (std::min)(t / 0.5f, 1.0f);
            input.throttle = HoldSpeed(track.SpeedKmh(), 80.0f);
            track.Run(k_dt, input);
        }
        float maxBetaDeg = 0.0f;
        input.throttle = 1.0f;
        for (float t = 0.0f; t < 2.5f; t += k_dt)
        {
            input.steer = steer * (std::max)(1.0f - t / unwindSeconds, 0.0f);
            track.Run(k_dt, input);
            const auto state = track.world.GetBodyState(track.car.GetBody());
            const XMVECTOR v = XMVector3InverseRotate(XMLoadFloat3(&state.linearVelocity),
                                                      XMLoadFloat4(&state.rotation));
            const float beta = std::fabs(atan2f(XMVectorGetX(v), (std::max)(std::fabs(XMVectorGetZ(v)), 0.5f))) * 57.2958f;
            maxBetaDeg = (std::max)(maxBetaDeg, beta);
        }
        return ExitMetric { maxBetaDeg, track.SpeedKmh() };
    };

    const ExitMetric tc0  = runExit(0, 0.25f, 2.0f, 2.2f);
    const ExitMetric tc2  = runExit(2, 0.25f, 2.0f, 2.2f);
    const ExitMetric tc5  = runExit(5, 0.25f, 2.0f, 2.2f);
    const ExitMetric tc10 = runExit(10, 0.25f, 2.0f, 2.2f);
    std::printf("  abusive exit (steer 0.25): TC0 beta %.1f deg -> %.1f km/h | TC2 %.1f deg -> %.1f km/h | "
                "TC5 %.1f deg -> %.1f km/h | TC10 %.1f deg -> %.1f km/h\n",
                tc0.maxBetaDeg, tc0.endKmh, tc2.maxBetaDeg, tc2.endKmh,
                tc5.maxBetaDeg, tc5.endKmh, tc10.maxBetaDeg, tc10.endKmh);
    Require(tc0.maxBetaDeg > tc2.maxBetaDeg && tc2.maxBetaDeg > tc5.maxBetaDeg,
            "lower TC allows progressively larger corner-exit slip angle");
    Require(tc5.endKmh > tc10.endKmh + 5.0f, "max TC handholding noticeably slows corner exit vs balanced TC");

    const float cleanTc2  = runExit(2, 0.12f, 1.5f, 1.8f).endKmh;
    const float cleanTc5  = runExit(5, 0.12f, 1.5f, 1.8f).endKmh;
    const float cleanTc10 = runExit(10, 0.12f, 1.5f, 1.8f).endKmh;
    std::printf("  clean exit (steer 0.12): TC2 %.1f km/h | TC5 %.1f km/h | TC10 %.1f km/h\n",
                cleanTc2, cleanTc5, cleanTc10);
    Require(cleanTc2 > cleanTc10 + 3.0f && cleanTc5 > cleanTc10 + 3.0f,
            "higher TC handholding slows clean corner-exit acceleration");
}

// Braking over wavy bumps with ABS on avoids wheel lockup and keeps tires grounded.
void TestBumpAbsPreventsLockup()
{
    auto wavyGround = [](SE::PhysicsWorld& world) {
        std::vector<XMFLOAT3> verts;
        std::vector<uint32_t> indices;
        constexpr int k_nz = 400;
        for (int i = 0; i <= k_nz; ++i)
        {
            const float z = -50.0f + 900.0f * i / k_nz;
            const float fade = z > 180.0f ? std::clamp((z - 180.0f) / 20.0f, 0.0f, 1.0f) : 0.0f;
            const float y = fade * 0.015f * sinf(XM_2PI * (z - 180.0f) / 8.0f);
            verts.push_back({ -50.0f, y, z });
            verts.push_back({  50.0f, y, z });
        }
        for (int i = 0; i < k_nz; ++i)
        {
            const uint32_t b = static_cast<uint32_t>(i * 2);
            for (uint32_t k : { 0u, 2u, 1u, 1u, 2u, 3u })
                indices.push_back(b + k);
        }
        std::string error;
        const auto collider = SE::PhysicsWorld::BuildStaticMeshCollider(verts, indices, &error);
        Require(collider != nullptr, error.c_str());
        world.AddStaticMesh(collider, {}, {}, { 1.0f, 1.0f, 1.0f }, 1.0f);
    };
    TestTrack track(wavyGround);
    track.Run(0.5f, {});
    SE::VehicleInput input;
    for (float t = 0.0f; track.transform.position.z < 200.0f && t < 30.0f; t += k_dt)
    {
        input.throttle = HoldSpeed(track.SpeedKmh(), 160.0f);
        track.Run(k_dt, input);
    }
    input.throttle = 0.0f;
    input.brake = 1.0f;
    input.steer = 0.05f;
    float minSlip = 0.0f;
    int airSteps = 0, totalSteps = 0;
    for (float t = 0.0f; t < 2.0f && track.SpeedKmh() > 20.0f; t += k_dt)
    {
        track.Run(k_dt, input);
        const auto& tm = track.car.GetTelemetry();
        bool anyAir = false;
        for (int w = 0; w < SE::VehicleDesc::WheelCount; ++w)
        {
            minSlip = (std::min)(minSlip, tm.wheels[w].slipRatio);
            if (tm.wheels[w].load < 100.0f)
                anyAir = true;
        }
        if (anyAir)
            ++airSteps;
        ++totalSteps;
    }
    const float airPct = 100.0f * airSteps / (std::max)(totalSteps, 1);
    std::printf("  160 km/h braking over 15 mm bumps (ABS on): min slip %.2f, airborne %.1f%%\n",
                minSlip, airPct);
    Require(minSlip > -0.25f, "ABS prevents wheel lockup when braking over bumps");
    Require(airPct < 10.0f, "compliant wheel rates and two-stage dampers keep tires on bumpy road");
}

int main()
{
    std::puts("tire peak slip:");       TestTirePeakSlip();
    std::puts("tire load sensitivity:"); TestTireLoadSensitivity();
    std::puts("tire camber:");          TestTireCamber();
    std::puts("tire combined slip:");   TestTireCombinedSlip();
    std::puts("aero v^2:");             TestAeroSpeedSquared();
    std::puts("drafting:");             TestDrafting();
    std::puts("aero diffuser stall:");  TestAeroDiffuserStall();
    std::puts("aero front wing height:"); TestAeroFrontWingHeight();
    std::puts("aero yaw:");             TestAeroYaw();
    std::puts("loader validation:");    TestLoaderValidation();
    std::puts("settle:");     TestSettlesAtDesignRideHeight();
    std::puts("launch:");     TestLaunchAndTopSpeed();
    std::puts("braking:");    TestBrakingDistance();
    std::puts("cornering:");  TestSteadyStateCornering();
    std::puts("slide:");      TestSidewaysSlideStaysOnWheels();
    std::puts("aero squat:"); TestAeroSquatAtSpeed();
    std::puts("heave stop:"); TestHeaveStop();
    std::puts("wheel spin axis:"); TestWheelSpinOnAxis();
    std::puts("sliding force direction:"); TestTireSlidingForceDirection();
    std::puts("locked braking:"); TestLockedWheelBraking();
    std::puts("donut:"); TestDonutKeepsEngineRunning();
    std::puts("tire smoke:"); TestTireSmokeTelemetry();
    std::puts("surfaces:");   TestSurfaceGripAndResistance();
    std::puts("kerbs:");      TestKerbs();
    std::puts("gravel:");     TestGravel();
    std::puts("corner exit TC:"); TestCornerExitTcPreventsSpin();
    std::puts("gamepad steering:"); TestGamepadSteering();
    std::puts("TC levels:");    TestTractionControlLevels();
    std::puts("bump ABS:");   TestBumpAbsPreventsLockup();
    std::puts("real-life check (printed, not asserted):"); PrintRealLifeCheck();
    std::puts("VehicleTests: all groups passed");
    return 0;
}
