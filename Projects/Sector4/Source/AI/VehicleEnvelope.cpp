#include "AI/VehicleEnvelope.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include "Engine/Core/CacheFile.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Physics/Vehicle/Vehicle.h"
#include "Engine/Physics/Vehicle/VehicleDesc.h"

using namespace DirectX;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace Sector4 {

namespace {

constexpr float k_dt = 1.0f / 120.0f;
constexpr float k_g = 9.81f;

// One car needs no help, and several cars are measured at once.
PhysicsWorld::Settings SingleThreaded()
{
    PhysicsWorld::Settings settings;
    settings.workerThreads = 0;
    return settings;
}

bool IsCancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(std::memory_order_relaxed); }

// A car on its own flat floor.
struct Rig
{
    PhysicsWorld       world{ SingleThreaded() };
    TransformComponent transform;
    RigidBodyComponent body;
    Vehicle            car;
    float              mass = 0.0f;
    float              loadFactor = 1.0f; // normal load in g: > 1 presses the car down as a dip would
    const std::atomic<bool>* cancel = nullptr; // time stands still once set: every loop here ends by its own clock

    bool Init(const VehicleDesc& desc, const std::function<void(PhysicsWorld&)>& ground, float x, float yawDeg,
              std::shared_ptr<const SurfaceTable> surfaces, std::string* error)
    {
        ground(world);
        transform.position = { x, 0.0f, 0.0f };
        transform.eulerDeg = { 0.0f, yawDeg, 0.0f };
        if (!car.Init(world, desc, &transform, &body, error))
            return false;
        car.SetSurfaces(std::move(surfaces));
        mass = desc.chassis.mass;
        return true;
    }
    void Step(const VehicleInput& input)
    {
        if (IsCancelled(cancel))
            return;
        car.SetInput(input);
        if (loadFactor != 1.0f)
        {
            const PhysicsWorld::BodyState state = world.GetBodyState(car.GetBody());
            world.AddForceAtPoint(car.GetBody(), { 0.0f, -(loadFactor - 1.0f) * mass * k_g, 0.0f }, state.centerOfMass);
        }
        world.Step(k_dt);
    }
    float Speed() const { return car.GetTelemetry().speed; }
};

void FlatFloor(PhysicsWorld& world)
{
    world.AddStaticBox(OBB::FromAABB({ -4000.0f, -1.0f, -4000.0f }, { 4000.0f, 0.0f, 4000.0f }), 1.0f, 0.0f);
}

// Long enough for the launch to top speed, the coast-down and the run back up (+Z).
void StraightStrip(PhysicsWorld& world)
{
    world.AddStaticBox(OBB::FromAABB({ -100.0f, -1.0f, -500.0f }, { 100.0f, 0.0f, 30000.0f }), 1.0f, 0.0f);
}

// Body-local yaw rate (+ = turning right) and sideslip angle.
void YawAndSlip(const PhysicsWorld::BodyState& state, float& yawRate, float& slip)
{
    const XMVECTOR rotation = XMLoadFloat4(&state.rotation);
    const XMVECTOR w = XMVector3InverseRotate(XMLoadFloat3(&state.angularVelocity), rotation);
    const XMVECTOR v = XMVector3InverseRotate(XMLoadFloat3(&state.linearVelocity), rotation);
    yawRate = XMVectorGetY(w);
    slip = atan2f(XMVectorGetX(v), (std::max)(fabsf(XMVectorGetZ(v)), 0.5f));
}

float HoldSpeedThrottle(float speed, float target) { return std::clamp((target - speed) * 0.7f + 0.5f, 0.0f, 1.0f); }

// Full throttle from rest: time at each grid speed, then full brakes from the
// top speed down: deceleration at each grid speed.
bool MeasureStraight(const VehicleDesc& desc, VehicleEnvelope& out, std::string* error, const std::atomic<bool>* cancel)
{
    Rig rig;
    rig.cancel = cancel;
    if (!rig.Init(desc, StraightStrip, 0.0f, 0.0f, nullptr, error))
        return false;
    for (int i = 0; i < 60; ++i)
        rig.Step({});

    constexpr float step = VehicleEnvelope::k_speedStep;
    std::vector<float> upTimes; // time the car first reaches k * step
    VehicleInput full;
    full.throttle = 1.0f;
    float t = 0.0f, top = 0.0f, lastGain = 0.0f;
    upTimes.push_back(0.0f);
    while (t < 150.0f && t - lastGain < 4.0f)
    {
        rig.Step(full);
        t += k_dt;
        const float v = rig.Speed();
        if (v > top + 0.25f)
        {
            top = v;
            lastGain = t;
        }
        while (v >= upTimes.size() * step)
            upTimes.push_back(t);
    }
    out.topSpeed = top;

    // Time the car falls below each grid speed under `input`, from the current speed;
    // -1 for the grid speeds above it.
    const auto slowDown = [&](const VehicleInput& input, float until, float limit) {
        std::vector<float> times(upTimes.size(), -1.0f);
        const int first = (std::min)(static_cast<int>(rig.Speed() / step), static_cast<int>(times.size()) - 1);
        float time = 0.0f;
        while (rig.Speed() > until && time < limit)
        {
            rig.Step(input);
            time += k_dt;
            const int k = static_cast<int>(rig.Speed() / step);
            for (int j = first; j > k; --j)
                if (times[j] < 0.0f)
                    times[j] = time;
        }
        return times;
    };
    // Lifted off from the top speed (drag, rolling resistance, engine braking),
    // then back up to it for the braking run.
    const std::vector<float> coastTimes = slowDown(VehicleInput{}, 4.0f * step, 120.0f);
    for (float time = 0.0f; rig.Speed() < top - 1.0f && time < 90.0f; time += k_dt)
        rig.Step(full);
    VehicleInput brake;
    brake.brake = 1.0f;
    const std::vector<float> downTimes = slowDown(brake, 0.5f * step, 60.0f);

    const int measured = static_cast<int>(upTimes.size()); // grid speeds reached: 0 .. measured-1
    if (measured < 4)
        return error ? (*error = "the car does not accelerate", false) : false;
    const int count = measured + 2; // a little past the top speed
    out.accel.assign(count, 0.0f);
    out.brake.assign(count, 0.0f);
    out.coast.assign(count, 0.0f);
    // Central difference of the falling times around grid speed k; -1 when not measured.
    const auto decel = [&](const std::vector<float>& times, int k) {
        const int lo = (std::max)(k - 1, 1), hi = (std::min)(k + 1, measured - 1);
        if (hi > lo && times[lo] > 0.0f && times[hi] > 0.0f)
            return (hi - lo) * step / (std::max)(times[lo] - times[hi], 1e-3f);
        return -1.0f;
    };
    for (int k = 0; k < measured; ++k)
    {
        const int a = (std::max)(k - 1, 0), b = (std::min)(k + 1, measured - 1);
        out.accel[k] = (b - a) * step / (std::max)(upTimes[b] - upTimes[a], 1e-3f);
        out.brake[k] = decel(downTimes, k);
        if (out.brake[k] < 0.0f) // above the speed the braking run started at
            out.brake[k] = k > 0 ? out.brake[k - 1] : 0.0f;
        out.coast[k] = decel(coastTimes, k);
    }
    out.brake[0] = out.brake[1];
    // The coast-down stops above walking pace: hold its slowest measured value below.
    int firstCoast = 0;
    while (firstCoast < measured && out.coast[firstCoast] < 0.0f)
        ++firstCoast;
    if (firstCoast == measured)
        return error ? (*error = "the coast-down was not measured", false) : false;
    for (int k = 0; k < firstCoast; ++k)
        out.coast[k] = out.coast[firstCoast];
    for (int k = firstCoast + 1; k < measured; ++k)
        if (out.coast[k] < 0.0f)
            out.coast[k] = out.coast[k - 1];
    // Above the measured top speed the car slows itself (drag): extrapolate.
    const float slope = out.accel[measured - 1] - out.accel[measured - 2];
    for (int k = measured; k < count; ++k)
    {
        out.accel[k] = (std::max)(out.accel[k - 1] + (std::min)(slope, -0.2f), -4.0f);
        out.brake[k] = out.brake[measured - 1];
        out.coast[k] = out.coast[measured - 1];
    }
    return true;
}

// Tire-induced cornering drag along the velocity vector: each tire's lateral
// force acts perpendicular to the tire heading, not the velocity, so its
// projection against velocity retards the car by sum(|Fy| sin|alpha|) / m.
float InducedCorneringDrag(const Vehicle& car, const PhysicsWorld::BodyState& state)
{
    const XMVECTOR vel = XMLoadFloat3(&state.linearVelocity);
    const float vMag = XMVectorGetX(XMVector3Length(vel));
    if (vMag < 1.0f)
        return 0.0f;
    const XMVECTOR vHat = XMVectorScale(vel, 1.0f / vMag);
    const XMVECTOR rot = XMLoadFloat4(&state.rotation);
    const XMVECTOR fwd = XMVector3Rotate(XMVectorSet(0, 0, 1, 0), rot);
    const XMVECTOR right = XMVector3Rotate(XMVectorSet(1, 0, 0, 0), rot);
    const VehicleTelemetry& tm = car.GetTelemetry();
    float dragForce = 0.0f;
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const WheelTelemetry& wt = tm.wheels[w];
        if (!wt.contact || wt.load <= 0.0f)
            continue;
        const float cs = cosf(wt.steerAngle), sn = sinf(wt.steerAngle);
        const XMVECTOR wLat = XMVectorSubtract(XMVectorScale(right, cs), XMVectorScale(fwd, sn));
        const XMVECTOR n = XMLoadFloat3(&wt.contactNormal);
        const XMVECTOR wl = XMVector3Normalize(XMVectorSubtract(wLat, XMVectorScale(n, XMVectorGetX(XMVector3Dot(wLat, n)))));
        dragForce -= XMVectorGetX(XMVector3Dot(wl, vHat)) * wt.lateralForce;
    }
    return (std::max)(dragForce / car.GetDesc().chassis.mass, 0.0f);
}

// Peak steady cornering acceleration at a speed: the target lateral
// acceleration ramps up while steering tracks the matching yaw rate, until
// the car can no longer follow. Cornering drag can outrun the engine, so the
// peak is reported with the speed it was reached at (atSpeed), along with the
// tire-induced cornering drag measured at that peak.
float MeasureLateral(const VehicleDesc& desc, float speed, float& atSpeed, std::string* error,
                     const std::atomic<bool>* cancel, float loadFactor = 1.0f, float* cornerDragOut = nullptr)
{
    Rig rig;
    rig.cancel = cancel;
    if (!rig.Init(desc, FlatFloor, 0.0f, 0.0f, nullptr, error))
        return -1.0f;
    for (int i = 0; i < 60; ++i)
        rig.Step({});
    VehicleInput input;
    input.throttle = 1.0f;
    for (float t = 0.0f; rig.Speed() < speed && t < 90.0f; t += k_dt)
        rig.Step(input);
    if (rig.Speed() < 0.9f * speed)
    {
        if (error)
            *error = "the car does not reach its skidpad speed";
        return -1.0f;
    }
    // Pressed down only once rolling: traction control holds some cars at a standstill under it.
    rig.loadFactor = loadFactor;
    for (float t = 0.0f; t < 1.0f; t += k_dt)
    {
        input.throttle = HoldSpeedThrottle(rig.Speed(), speed);
        rig.Step(input);
    }

    const float wheelbase = fabsf(desc.wheels[VehicleDesc::FrontLeft].center.z - desc.wheels[VehicleDesc::RearLeft].center.z);
    const float maxSteer = desc.front.maxSteerAngleDeg * (XM_PI / 180.0f);
    constexpr float k_rate = 3.0f;     // m/s^2 per second
    constexpr float k_kp = 0.6f, k_ki = 2.5f;
    constexpr float k_filter = 0.4f;   // s
    float target = 0.6f * k_g;
    atSpeed = speed;
    float integral = 0.0f, filtered = 0.0f, filteredDrag = 0.0f, best = 0.0f, dragAtBest = 0.0f, sinceGain = 0.0f;
    for (float t = 0.0f; t < 30.0f && target < 4.0f * k_g; t += k_dt)
    {
        const float v = (std::max)(rig.Speed(), 1.0f);
        const auto state = rig.world.GetBodyState(rig.car.GetBody());
        float yawRate = 0.0f, slip = 0.0f;
        YawAndSlip(state, yawRate, slip);
        const float yawTarget = target / v;
        const float e = (yawTarget - yawRate) * v / k_g; // in g of lateral acceleration
        integral = std::clamp(integral + e * k_dt, -1.0f, 1.0f);
        const float delta = wheelbase * yawTarget / v + wheelbase / (v * v) * k_g * (k_kp * e + k_ki * integral);
        input.steer = std::clamp(delta / maxSteer, -1.0f, 1.0f);
        input.throttle = HoldSpeedThrottle(v, speed);
        input.brake = std::clamp((v - speed - 1.0f) * 0.3f, 0.0f, 1.0f);
        rig.Step(input);
        target += k_rate * k_dt;

        // The response lags the ramp; the car has reached its limit once its
        // lateral acceleration stops growing for a second.
        filtered += (rig.car.GetTelemetry().acceleration.x - filtered) * (k_dt / k_filter);
        filteredDrag += (InducedCorneringDrag(rig.car, rig.world.GetBodyState(rig.car.GetBody())) - filteredDrag) *
                        (k_dt / k_filter);
        if (fabsf(slip) < 0.15f && filtered > best + 0.05f)
        {
            best = filtered;
            dragAtBest = filteredDrag;
            atSpeed = rig.Speed();
            sinceGain = 0.0f;
        }
        else
            sinceGain += k_dt;
        if (sinceGain > 1.0f || fabsf(slip) > 0.2f)
            break;
    }
    if (cornerDragOut)
        *cornerDragOut = best > 1.0f ? dragAtBest / best : 0.0f;
    return best;
}

uint64_t Fnv1a(const std::string& bytes, uint64_t hash = 1469598103934665603ull)
{
    for (unsigned char c : bytes)
    {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    return hash;
}

} // namespace

float VehicleEnvelope::TractionShare() const
{
    float share = 0.0f;
    for (size_t k = 0; k < accel.size() && k * k_speedStep < 25.0f; ++k)
        if (Lateral(k * k_speedStep) > 0.0f)
            share = (std::max)(share, accel[k] / Lateral(k * k_speedStep));
    return std::clamp(share, 0.1f, 1.0f);
}

float VehicleEnvelope::Curve(const std::vector<float>& curve, float speed)
{
    if (curve.empty())
        return 0.0f;
    const float x = (std::max)(speed, 0.0f) / k_speedStep;
    const int i = static_cast<int>(x);
    if (i >= static_cast<int>(curve.size()) - 1)
        return curve.back();
    const float f = x - static_cast<float>(i);
    return curve[i] + (curve[i + 1] - curve[i]) * f;
}

const char* KerbUseName(KerbUse use)
{
    switch (use)
    {
    case KerbUse::Ride: return "ride";
    case KerbUse::Touch: return "touch";
    case KerbUse::Avoid: return "avoid";
    }
    return "ride";
}

bool MeasureVehicleEnvelope(const VehicleDesc& desc, VehicleEnvelope& out, std::string* error,
                            const std::atomic<bool>* cancel)
{
    out = {};
    float halfTrack = 0.0f;
    for (const auto& w : desc.wheels)
        halfTrack += fabsf(w.center.x) * 0.25f;
    out.halfTrack = halfTrack;
    out.tireHalfWidth = 0.5f * (std::max)(desc.wheels[0].width, desc.wheels[2].width);
    float minZ = 0.0f, maxZ = 0.0f, halfWidth = halfTrack + out.tireHalfWidth;
    for (const auto& p : desc.chassis.hullPoints)
    {
        halfWidth = (std::max)(halfWidth, fabsf(p.x));
        minZ = (std::min)(minZ, p.z);
        maxZ = (std::max)(maxZ, p.z);
    }
    out.halfWidth = halfWidth;
    out.length = maxZ > minZ ? maxZ - minZ : 4.5f;

    if (!MeasureStraight(desc, out, error, cancel))
        return false;

    // Lateral limit at a set of speeds, then on the grid. Skip speeds where
    // full steering lock cannot even turn tightly enough to saturate the tires
    // (a steering-lock-limited sample would under-report MechanicalLateral()).
    const float wheelbase = fabsf(0.5f * (desc.wheels[VehicleDesc::FrontLeft].center.z + desc.wheels[VehicleDesc::FrontRight].center.z) -
                                  0.5f * (desc.wheels[VehicleDesc::RearLeft].center.z + desc.wheels[VehicleDesc::RearRight].center.z));
    const float maxSteer = XMConvertToRadians((std::max)(desc.front.maxSteerAngleDeg, 1.0f));
    const float minGripSpeed = sqrtf(2.5f * k_g * wheelbase / (std::max)(tanf(maxSteer), 0.1f));
    std::vector<std::pair<float, float>> samples;
    float dragSum = 0.0f;
    int dragCount = 0;
    for (float v : { 10.0f, 15.0f, 20.0f, 25.0f, 30.0f, 37.5f, 45.0f, 55.0f, 65.0f, 75.0f, 85.0f })
    {
        if (v < minGripSpeed)
            continue;
        if (v > out.topSpeed - 3.0f)
            break;
        float at = v, dragRatio = 0.0f;
        const float a = MeasureLateral(desc, v, at, error, cancel, 1.0f, &dragRatio);
        if (a < 0.0f)
            return false;
        samples.push_back({ at, a });
        if (at >= 20.0f && dragRatio > 0.0f)
        {
            dragSum += dragRatio;
            ++dragCount;
        }
    }
    out.cornerDrag = dragCount > 0 ? std::clamp(dragSum / static_cast<float>(dragCount), 0.0f, 0.25f) : 0.0f;
    std::sort(samples.begin(), samples.end());
    if (samples.size() < 2)
        return error ? (*error = "too slow to measure cornering", false) : false;

    // How the grip without downforce grows with normal load (a dip, a
    // compression): the 20 m/s skidpad (slow enough for little downforce, the
    // circle wide enough that the steering lock does not limit it) again with
    // the car pressed down to k_loadProbe g. 1 = grip in proportion to load;
    // tire load sensitivity and the suspension's travel make it less.
    {
        constexpr float k_loadProbe = 1.5f, k_probeSpeed = 20.0f;
        const auto probe = std::min_element(samples.begin(), samples.end(), [&](const auto& a, const auto& b) {
            return fabsf(a.first - k_probeSpeed) < fabsf(b.first - k_probeSpeed);
        });
        float at = probe->first;
        const float pressed = MeasureLateral(desc, probe->first, at, error, cancel, k_loadProbe);
        if (pressed < 0.0f)
            return false;
        out.loadExponent = std::clamp(logf((std::max)(pressed, 0.1f) / probe->second) / logf(k_loadProbe), 0.3f, 1.2f);
    }
    out.lateral.resize(out.accel.size());
    for (size_t k = 0; k < out.lateral.size(); ++k)
    {
        const float v = static_cast<float>(k) * VehicleEnvelope::k_speedStep;
        if (v <= samples.front().first)
            out.lateral[k] = samples.front().second;
        else if (v >= samples.back().first)
        {
            // Downforce grows with v^2: extend the last two samples' trend.
            const auto& a = samples[samples.size() - 2];
            const auto& b = samples.back();
            const float slope = (b.second - a.second) / (b.first - a.first);
            out.lateral[k] = b.second + (std::max)(slope, 0.0f) * (v - b.first);
        }
        else
        {
            size_t j = 1;
            while (samples[j].first < v)
                ++j;
            const auto& a = samples[j - 1];
            const auto& b = samples[j];
            out.lateral[k] = a.second + (b.second - a.second) * (v - a.first) / (b.first - a.first);
        }
    }
    if (IsCancelled(cancel)) // part of it was not driven
        return error ? (*error = "cancelled", false) : false;
    return true;
}

KerbResponse AssessKerb(const VehicleDesc& desc, const SurfaceProperties& kerbSurface, float height, float width)
{
    constexpr float k_edge = 0.1f, k_x0 = -6.0f, k_speed = 100.0f / 3.6f;
    const float x1 = k_x0 - k_edge, x2 = x1 - (std::max)(width, 0.2f), x3 = x2 - k_edge;
    const SurfaceId road = InternSurface("ai_envelope_road");
    const SurfaceId kerb = InternSurface("ai_envelope_kerb");
    auto surfaces = std::make_shared<SurfaceTable>();
    surfaces->Set("ai_envelope_road", {});
    surfaces->Set("ai_envelope_kerb", kerbSurface);
    struct Strip { float xa, xb, ha, hb; SurfaceId surface; };
    const Strip strips[] = { { k_x0, 60.0f, 0.0f, 0.0f, road },  { x1, k_x0, height, 0.0f, kerb },
                             { x2, x1, height, height, kerb },   { x3, x2, 0.0f, height, kerb },
                             { -60.0f, x3, 0.0f, 0.0f, road } };
    const auto ground = [&](PhysicsWorld& world) {
        std::vector<XMFLOAT3> vertices;
        std::vector<uint32_t> indices;
        std::vector<SurfaceId> ids;
        for (const Strip& s : strips)
        {
            const uint32_t base = static_cast<uint32_t>(vertices.size());
            vertices.push_back({ s.xa, s.ha, -60.0f });
            vertices.push_back({ s.xb, s.hb, -60.0f });
            vertices.push_back({ s.xa, s.ha, 3000.0f });
            vertices.push_back({ s.xb, s.hb, 3000.0f });
            for (uint32_t i : { 0u, 2u, 1u, 1u, 2u, 3u })
                indices.push_back(base + i);
            ids.insert(ids.end(), 2, s.surface);
        }
        world.AddStaticMesh(PhysicsWorld::BuildStaticMeshCollider(vertices, indices, nullptr, ids), {}, {},
                            { 1.0f, 1.0f, 1.0f }, 1.0f);
    };

    KerbResponse result;
    Rig rig;
    if (!rig.Init(desc, ground, 8.0f, -3.0f, surfaces, nullptr))
    {
        result.use = KerbUse::Avoid;
        return result;
    }
    for (int i = 0; i < 60; ++i)
        rig.Step({});
    float staticLoad[VehicleDesc::WheelCount];
    float previousLoad[VehicleDesc::WheelCount] = {};
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        staticLoad[w] = (std::max)(rig.car.GetTelemetry().wheels[w].load, 1.0f);
    double shake = 0.0, roadGrip = 0.0, kerbGrip = 0.0;
    int samples = 0, roadSamples = 0, kerbSamples = 0;
    bool upToSpeed = false, passed = false;
    VehicleInput input;
    for (float t = 0.0f; t < 40.0f && !passed; t += k_dt)
    {
        input.throttle = HoldSpeedThrottle(rig.Speed(), k_speed);
        rig.Step(input);
        const float x = rig.transform.position.x;
        if (!upToSpeed)
        {
            upToSpeed = rig.Speed() >= k_speed - 1.5f;
            continue;
        }
        const bool onKerb = x < k_x0 + 1.2f && x > x3 - 1.2f;
        passed = x < x3 - 1.5f;
        const auto& tm = rig.car.GetTelemetry();
        if (!onKerb)
        {
            if (x > k_x0 + 1.2f)
                for (int w : { VehicleDesc::FrontLeft, VehicleDesc::RearLeft })
                {
                    roadGrip += tm.wheels[w].availableForce * tm.wheels[w].grip;
                    ++roadSamples;
                }
            continue;
        }
        const auto state = rig.world.GetBodyState(rig.car.GetBody());
        float yawRate = 0.0f, slip = 0.0f;
        YawAndSlip(state, yawRate, slip);
        result.maxYawRate = (std::max)(result.maxYawRate, fabsf(yawRate));
        bool off = false;
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        {
            result.maxLoadRatio = (std::max)(result.maxLoadRatio, tm.wheels[w].load / staticLoad[w]);
            off = off || tm.wheels[w].load <= 0.0f;
        }
        if (off)
            result.airborne += k_dt;
        for (int w : { VehicleDesc::FrontLeft, VehicleDesc::RearLeft })
        {
            if (samples > 0)
                shake += fabsf(tm.wheels[w].load - previousLoad[w]);
            previousLoad[w] = tm.wheels[w].load;
            if (tm.wheels[w].load <= 0.0f || tm.wheels[w].surface == kerb)
            {
                kerbGrip += tm.wheels[w].load > 0.0f ? tm.wheels[w].availableForce * tm.wheels[w].grip : 0.0f;
                ++kerbSamples;
            }
        }
        ++samples;
    }
    result.loadShake = samples > 1 ? static_cast<float>(shake / (2.0 * (samples - 1))) : 0.0f;
    if (roadSamples > 0 && kerbSamples > 0 && roadGrip > 0.0)
        result.gripRatio = static_cast<float>((kerbGrip / kerbSamples) / (roadGrip / roadSamples));
    result.use = passed ? ClassifyKerb(result) : KerbUse::Avoid;
    return result;
}

// By what the kerb costs the line: cornering grip lost, wheels in the air and
// the yaw it puts into the car. Vibration alone (load shake, peaks) is ridden.
KerbUse ClassifyKerb(const KerbResponse& r)
{
    if (r.airborne > 0.15f || r.maxYawRate > 0.1f || r.gripRatio < 0.7f)
        return KerbUse::Avoid;
    if (r.airborne > 0.06f || r.maxYawRate > 0.04f || r.gripRatio < 0.9f)
        return KerbUse::Touch;
    return KerbUse::Ride;
}

void SaveVehicleEnvelope(const std::string& path, const VehicleEnvelope& e, const std::string& key)
{
    json j;
    j["format"] = "FoxVehicleEnvelope";
    j["key"] = key;
    j["speedStep"] = VehicleEnvelope::k_speedStep;
    j["topSpeed"] = e.topSpeed;
    j["lateral"] = e.lateral;
    j["accel"] = e.accel;
    j["brake"] = e.brake;
    j["coast"] = e.coast;
    j["loadExponent"] = e.loadExponent;
    j["cornerDrag"] = e.cornerDrag;
    j["footprint"] = { { "halfTrack", e.halfTrack }, { "tireHalfWidth", e.tireHalfWidth },
                       { "halfWidth", e.halfWidth }, { "length", e.length } };
    WriteCacheFile(path, j.dump());
}

bool LoadVehicleEnvelope(const std::string& path, const std::string& key, VehicleEnvelope& out)
{
    std::string text;
    if (!ReadCacheFile(path, text))
        return false;
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || j.value("format", std::string()) != "FoxVehicleEnvelope" ||
        j.value("key", std::string()) != key || j.value("speedStep", 0.0f) != VehicleEnvelope::k_speedStep)
        return false;
    VehicleEnvelope e;
    const auto floats = [&](const char* name, std::vector<float>& v) {
        if (!j.contains(name) || !j[name].is_array())
            return false;
        for (const auto& x : j[name])
        {
            if (!x.is_number())
                return false;
            v.push_back(x.get<float>());
        }
        return true;
    };
    if (!floats("lateral", e.lateral) || !floats("accel", e.accel) || !floats("brake", e.brake) ||
        !floats("coast", e.coast) || !e.Valid() ||
        !j.contains("footprint") || !j["footprint"].is_object())
        return false;
    const json& f = j["footprint"];
    e.topSpeed = j.value("topSpeed", 0.0f);
    e.loadExponent = j.value("loadExponent", 1.0f);
    e.cornerDrag = j.value("cornerDrag", 0.0f);
    e.halfTrack = f.value("halfTrack", 0.8f);
    e.tireHalfWidth = f.value("tireHalfWidth", 0.15f);
    e.halfWidth = f.value("halfWidth", 1.0f);
    e.length = f.value("length", 4.5f);
    out = std::move(e);
    return true;
}

std::string VehicleDefinitionKey(const std::string& vehiclePath)
{
    std::string text;
    if (!ReadWholeFile(vehiclePath, text))
        return {};
    uint64_t hash = Fnv1a(text);
    const json j = json::parse(text, nullptr, false, /*ignore_comments=*/true);
    const fs::path dir = fs::path(vehiclePath).parent_path();
    for (const char* key : { "layout", "tires", "aero" })
    {
        std::string file;
        if (j.is_object() && j.contains(key) && j[key].is_string() && ReadWholeFile(dir / j[key].get<std::string>(), file))
            hash = Fnv1a(file, Fnv1a(key, hash));
    }
    char out[40];
    std::snprintf(out, sizeof(out), "%016llx-e%d", static_cast<unsigned long long>(hash), VehicleEnvelope::k_version);
    return out;
}

} // namespace Sector4
