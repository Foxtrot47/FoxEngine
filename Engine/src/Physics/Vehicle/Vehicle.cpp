#include "Engine/Physics/Vehicle/Vehicle.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace SE {

using namespace DirectX;

namespace {

constexpr float k_rpmPerRad     = 60.0f / XM_2PI;
constexpr float k_lowSpeed      = 3.0f;  // m/s below which tire damping fades in
constexpr float k_dampingRatio  = 0.7f;  // low-speed tire damping vs critical
constexpr float k_maxSlip       = 5.0f;
constexpr float k_maxSlipRatio  = 30.0f;
constexpr float k_slipSpeedFloor = 1.0f; // m/s, slip-ratio denominator floor near standstill
constexpr float k_slopeEpsilon  = 1e-3f; // slip step for the tire force slope
constexpr float k_autoUpshiftHold   = 0.5f;  // s after an upshift before the automatic may shift again
constexpr float k_autoDownshiftHold = 0.16f; // s between rapid braking downshifts to stay in the rev band
constexpr float k_blipThrottle  = 0.82f; // throttle of the auto-blip that rev-matches a downshift
constexpr float k_blipSeconds   = 0.055f;
constexpr float k_shiftMarginRpm = 500.0f;
constexpr float k_kickdownMarginRpm = 1000.0f; // rev margin below upshift for downshifts under braking or full throttle
// Driver aids (multi-level GT3 TC and per-substep ABS): TC compares driven
// wheel speeds against yaw-compensated free-rolling reference speed using
// aim-slip thresholds tightened by lateral G and rear slip angle across
// levels 1..10 (lower = faster exits, higher = tighter intervention).
constexpr float k_tcRefSpeedFloor   = 1.5f;   // m/s floor in ECU slip-ratio denominator
constexpr float k_tcLatAccelRef     = 12.0f;  // m/s^2 (~1.22 g) full lateral-G tightening
constexpr float k_tcBaseSlipLo      = 0.16f;  // level 1 straight-line slip threshold
constexpr float k_tcBaseSlipHi      = 0.020f; // level 10 straight-line slip threshold
constexpr float k_tcSlipWindowLo    = 0.070f; // level 1 ramp width
constexpr float k_tcSlipWindowHi    = 0.025f; // level 10 ramp width
constexpr float k_tcLatAngleLo      = 0.28f;  // rad (~16 deg) level 1 rear slip angle trim
constexpr float k_tcLatAngleHi      = 0.061f; // rad (~3.5 deg) level 10 rear slip angle trim
constexpr float k_tcLatWindowLo     = 0.16f;  // rad level 1 ramp width
constexpr float k_tcLatWindowHi     = 0.06f;  // rad level 10 ramp width
constexpr float k_tcLatMinSpeed     = 3.0f;   // m/s: below, relaxed slip angle is no guide
constexpr float k_tcCutRateLo       = 45.0f;  // 1/s level 1 (smooth retard)
constexpr float k_tcCutRateHi       = 140.0f; // 1/s level 10 (aggressive cut)
constexpr float k_tcRecoverRateLo   = 28.0f;  // 1/s level 1 (snappy exit recovery)
constexpr float k_tcRecoverRateHi   = 10.0f;  // 1/s level 10 (conservative recovery)
constexpr float k_absLongStart      = 0.65f; // x peak braking slip
constexpr float k_absLongWindow     = 0.35f;
constexpr float k_absCombinedStart  = 0.82f; // combined (nx_brake, ny) utilization
constexpr float k_absCombinedWindow = 0.35f;
constexpr float k_absMinSpeed       = 1.5f;  // m/s below which ABS disengages
constexpr float k_absReleaseRate    = 200.0f; // 1/s
constexpr float k_absReapplyRate    = 30.0f;  // 1/s
// Tire smoke: sliding friction power (|F| x slide speed) heats the tread surface,
// which smokes from k_smokePowerStart and fully at k_smokePowerFull. Below
// k_smokeSlipStart x the combined peak slip most of the patch still grips.
constexpr float k_smokeSlipStart  = 1.2f;
constexpr float k_smokeSlipFull   = 2.5f;
constexpr float k_smokePowerStart = 6000.0f;  // W
constexpr float k_smokePowerFull  = 50000.0f; // W
constexpr float k_smokeHeatRise   = 0.25f;    // s
constexpr float k_smokeHeatFall   = 0.7f;     // s
// Contact grid: rows sample the tire's circle this far ahead/behind the hub
// (fraction of the free radius), lines span this fraction of the tire width.
constexpr float k_rowSpan       = 0.45f;
constexpr float k_lineSpan      = 0.7f;
constexpr float k_rayMargin     = 0.30f; // m below the free tire bottom (bumps, sink, dig, droop)
constexpr float k_teleportDistance = 0.5f; // m between predicted and actual pose that drops the history
constexpr float k_maxChassisAccel = 50.0f; // m/s^2, clamp of the chassis heave fed to the wheels
constexpr float k_resistanceFadeSpeed = 1.0f; // m/s below which rolling resistance fades out
// Loose surfaces (sink > 0): moving wheels plane higher over loose ground and
// compress soft bumps rather than bouncing off them as rigid rock. Stationary
// or very slow wheelspin on granular surfaces (gravel/dirt) excavates a rut
// (`digDepth`) until the chassis belly grounds out (beaching); rolling onto
// fresh ground climbs back out.
constexpr float k_sinkPlaneSpeed = 12.0f;  // m/s at which loose-surface sink halves
constexpr float k_looseBumpScale = 0.35f;  // soft-ground compliance on procedural bumps
// The tire envelops surface texture shorter than its contact: procedural bumps
// are averaged over the effective enveloping length, k_envelopeRatio x the
// patch length 2 sqrt(2 R deflection) (tandem-cam tire models), within limits.
constexpr float k_envelopeRatio  = 1.5f;
constexpr float k_minEnvelope    = 0.10f;  // m
constexpr float k_maxEnvelope    = 0.40f;  // m
constexpr int   k_patchSamples   = 7;
constexpr float k_digMaxSpeed    = 4.0f;   // m/s; above this a moving wheel rolls onto fresh gravel instead of digging
constexpr float k_digSpinStart   = 1.5f;   // m/s excess rim speed before the tire starts digging in
constexpr float k_digRate        = 0.035f; // m of rut per m of excess tread spin at standstill
constexpr float k_digClimbRate   = 0.15f;  // m of rut left behind per m rolled forward
constexpr float k_maxDigDepth    = 0.16f;  // m, deep enough to ground the chassis floor on the gravel mesh
constexpr float k_digResistance  = 0.8f;   // extra rolling resistance per N of load at full dig depth
constexpr float k_digGripLoss    = 0.5f;   // fraction of surface grip lost in churned gravel at full dig depth

// Mean procedural bump height over a contact patch of `length` along `forward`.
float PatchBumpHeight(const SE::SurfaceProperties& surface, DirectX::XMFLOAT3 centre, DirectX::XMFLOAT3 forward,
                      float length)
{
    if (surface.bumpAmplitude <= 0.0f)
        return 0.0f;
    float sum = 0.0f;
    for (int i = 0; i < k_patchSamples; ++i)
    {
        const float d = length * (static_cast<float>(i) / (k_patchSamples - 1) - 0.5f);
        sum += SE::SurfaceBumpHeight(surface, centre.x + forward.x * d, centre.z + forward.z * d);
    }
    return sum / k_patchSamples;
}

bool IsDiggable(const SurfaceProperties& surface)
{
    return surface.sink > 0.0f && (surface.type == SurfaceType::Gravel || surface.type == SurfaceType::Dirt);
}

float EffectiveSink(const SurfaceProperties& surface, float speed, float digDepth)
{
    if (surface.sink <= 0.0f)
        return 0.0f;
    const float plane = (std::min)(speed / k_sinkPlaneSpeed, 1.0f);
    return surface.sink * (1.0f - 0.5f * plane) + (IsDiggable(surface) ? digDepth : 0.0f);
}

XMVECTOR Load(const XMFLOAT3& v) { return XMLoadFloat3(&v); }
XMFLOAT3 Store(FXMVECTOR v) { XMFLOAT3 out; XMStoreFloat3(&out, v); return out; }
float Dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

float Smoothstep(float edge0, float edge1, float x)
{
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float SampleCurve(const std::vector<std::pair<float, float>>& curve, float rpm)
{
    if (rpm <= curve.front().first) return curve.front().second;
    if (rpm >= curve.back().first)  return curve.back().second;
    for (size_t i = 1; i < curve.size(); ++i)
    {
        if (rpm <= curve[i].first)
        {
            const auto& a = curve[i - 1];
            const auto& b = curve[i];
            return a.second + (b.second - a.second) * (rpm - a.first) / (b.first - a.first);
        }
    }
    return curve.back().second;
}

XMVECTOR OnPlane(FXMVECTOR v, FXMVECTOR n)
{
    return XMVector3Normalize(XMVectorSubtract(v, XMVectorScale(n, Dot(v, n))));
}

XMVECTOR ToWorld(FXMVECTOR position, FXMVECTOR rotation, const XMFLOAT3& local)
{
    return XMVectorAdd(position, XMVector3Rotate(Load(local), rotation));
}

// Linear ramp from 1 at `start` down to 0 at `start + window`.
float AidRamp(float value, float start, float window)
{
    return std::clamp(1.0f - (value - start) / window, 0.0f, 1.0f);
}

// Two-stage damper force: slow up to knee, fast above (negative fast = linear).
float DamperForce(float velocity, float slow, float fast, float knee)
{
    const float highSlope = fast >= 0.0f ? fast : slow;
    const float speed = fabsf(velocity);
    const float force = speed <= knee ? slow * speed
                                      : slow * knee + highSlope * (speed - knee);
    return velocity >= 0.0f ? force : -force;
}

} // namespace

Vehicle::~Vehicle()
{
    Shutdown();
}

bool Vehicle::Init(PhysicsWorld& world, const VehicleDesc& desc, TransformComponent* transform,
                   RigidBodyComponent* body, std::string* error)
{
    Shutdown();
    if (desc.chassis.hullPoints.size() < 4)
    {
        if (error) *error = "Vehicle '" + desc.name + "' has no collision hull";
        return false;
    }
    if (desc.front.driven == desc.rear.driven)
    {
        if (error) *error = "Vehicle '" + desc.name + "' needs exactly one driven axle";
        return false;
    }

    m_desc = desc;
    body->mass        = desc.chassis.mass;
    body->useGravity  = true;
    body->friction    = 0.5f;
    body->restitution = 0.1f;
    body->velocity    = {};

    PhysicsWorld::ConvexBodyDesc chassis;
    chassis.hullPoints   = desc.chassis.hullPoints;
    // Visual body meshes include splitters and diffuser strakes at ~5-6 cm off the
    // ground; as a rigid Jolt hull with friction 0.5 they snag on kerbs and
    // road compressions and vault the car. Raise the hull's underside clear of
    // suspension bump travel and overhang pitch while keeping it below gravel
    // beaching depth (k_maxDigDepth), leaving desc.chassis.hullPoints untouched
    // for footprint queries.
    {
        const float zFront = 0.5f * (desc.wheels[VehicleDesc::FrontLeft].center.z +
                                     desc.wheels[VehicleDesc::FrontRight].center.z);
        const float zRear  = 0.5f * (desc.wheels[VehicleDesc::RearLeft].center.z +
                                     desc.wheels[VehicleDesc::RearRight].center.z);
        const float groundFront = 0.5f * ((desc.wheels[VehicleDesc::FrontLeft].center.y - desc.wheels[VehicleDesc::FrontLeft].radius) +
                                          (desc.wheels[VehicleDesc::FrontRight].center.y - desc.wheels[VehicleDesc::FrontRight].radius));
        const float groundRear  = 0.5f * ((desc.wheels[VehicleDesc::RearLeft].center.y - desc.wheels[VehicleDesc::RearLeft].radius) +
                                          (desc.wheels[VehicleDesc::RearRight].center.y - desc.wheels[VehicleDesc::RearRight].radius));
        const float wheelbase = (std::max)(zFront - zRear, 0.5f);
        for (XMFLOAT3& p : chassis.hullPoints)
        {
            const float t = std::clamp((p.z - zRear) / wheelbase, 0.0f, 1.0f);
            const float groundY = groundRear + (groundFront - groundRear) * t;
            const float overhang = (std::max)(0.0f, (std::max)(p.z - zFront, zRear - p.z));
            const float minY = groundY + 0.095f + 0.055f * overhang;
            if (p.y < minY)
                p.y = minY;
        }
    }
    chassis.centerOfMass = desc.chassis.centerOfMass;
    chassis.inertia      = desc.chassis.inertia;
    // Forces are applied every step, and resistance is modelled explicitly
    // (aero, rolling); Jolt's velocity damping would be a hidden drag of ~5%
    // of speed per second.
    chassis.linearDamping  = 0.0f;
    chassis.angularDamping = 0.0f;
    chassis.allowSleeping  = false;
    chassis.vehicleChassis = true;
    m_body = world.AddConvexBody(transform, body, chassis);
    if (m_body == k_invalidBody)
    {
        if (error) *error = "Vehicle '" + desc.name + "' chassis body could not be created";
        return false;
    }
    m_world     = &world;
    m_transform = transform;
    m_rigidBody = body;

    m_tires.clear();
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        m_tires.emplace_back(desc.AxleOf(w).tire);
    ResetState();
    world.AddStepListener(this);
    return true;
}

void Vehicle::Shutdown()
{
    if (!m_world)
        return;
    m_world->RemoveStepListener(this);
    m_world->RemoveBody(m_body);
    m_world = nullptr;
    m_body  = k_invalidBody;
}

void Vehicle::ResetState()
{
    // Static axle loads from the center of mass split the weight; spring
    // preload puts each wheel at its design position under that load.
    const float gravity = -m_world->GetSettings().gravity.y;
    const auto& wheels = m_desc.wheels;
    const float zFront = 0.5f * (wheels[VehicleDesc::FrontLeft].center.z + wheels[VehicleDesc::FrontRight].center.z);
    const float zRear  = 0.5f * (wheels[VehicleDesc::RearLeft].center.z + wheels[VehicleDesc::RearRight].center.z);
    const float frontShare = std::clamp((m_desc.chassis.centerOfMass.z - zRear) / (zFront - zRear), 0.0f, 1.0f);
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const auto& axle = m_desc.AxleOf(w);
        const auto& sus = axle.suspension;
        const float share = w < VehicleDesc::RearLeft ? frontShare : 1.0f - frontShare;
        const float staticLoad = 0.5f * share * m_desc.chassis.mass * gravity;
        // The spring carries the corner minus its unsprung weight; the tire
        // carries both, deflected to the layout's (loaded) radius.
        m_wheels[w] = WheelState{};
        m_wheels[w].staticLoad  = staticLoad;
        m_wheels[w].preload     = staticLoad - axle.unsprungMass * gravity - sus.springRate * sus.droopTravel;
        m_wheels[w].compression = sus.droopTravel;
        m_wheels[w].restRadius  = m_desc.wheels[w].radius + staticLoad / axle.tire.verticalStiffness;
        m_wheels[w].freeRadius  = m_wheels[w].restRadius;
        m_wheels[w].load        = staticLoad;
        m_contacts[w].history   = false;
    }
    m_gear = m_pendingGear = 1;
    m_shiftTimer  = 0.0f;
    m_blipTimer   = 0.0f;
    m_engineOmega = m_desc.engine.idleRpm / k_rpmPerRad;
    m_limiterCut  = false;
    m_tcFactor    = 1.0f;
    m_absFactor   = { 1.0f, 1.0f, 1.0f, 1.0f };
    m_slideHeat   = {};
    m_prevVelocity = {};
    m_steeringWheel = 0.0f;
    m_steer = 0.0f;
    m_gamepadSteering.Reset();
    m_telemetry = VehicleTelemetry{};
}

void Vehicle::SetTractionControlLevel(int level)
{
    m_tcLevel = std::clamp(level, 0, k_maxTcLevel);
    if (m_tcLevel > 0)
        m_lastTcLevel = m_tcLevel;
}

void Vehicle::SetTractionControl(bool enabled)
{
    if (enabled)
        m_tcLevel = m_lastTcLevel > 0 ? m_lastTcLevel : k_defaultTcLevel;
    else
        m_tcLevel = 0;
}

void Vehicle::Reset(XMFLOAT3 groundPosition, float yawDeg)
{
    if (!m_world)
        return;
    m_transform->position = groundPosition;
    m_transform->eulerDeg = { 0.0f, yawDeg, 0.0f };
    m_rigidBody->velocity = {};
    m_world->SetAngularVelocity(m_body, {});
    ResetState();
}

void Vehicle::ShiftUp()
{
    const int top = static_cast<int>(m_desc.gearbox.ratios.size());
    SelectGear((std::min)((m_shiftTimer > 0.0f ? m_pendingGear : m_gear) + 1, top));
}

void Vehicle::ShiftDown()
{
    SelectGear((std::max)((m_shiftTimer > 0.0f ? m_pendingGear : m_gear) - 1, -1));
}

void Vehicle::SelectGear(int gear)
{
    const int top = static_cast<int>(m_desc.gearbox.ratios.size());
    gear = std::clamp(gear, -1, top);
    const int current = m_shiftTimer > 0.0f ? m_pendingGear : m_gear;
    if (gear == current)
        return;
    if (gear >= 1 && gear < current)
        m_blipTimer = k_blipSeconds;
    m_pendingGear = gear;
    m_shiftTimer  = m_desc.gearbox.shiftTime;
}

float Vehicle::GearRatio(int gear) const
{
    const auto& gb = m_desc.gearbox;
    if (gear == 0) return 0.0f;
    if (gear < 0)  return -gb.reverseRatio * gb.finalDrive;
    return gb.ratios[static_cast<size_t>(gear - 1)] * gb.finalDrive;
}

float Vehicle::EngineTorque(float omega, float throttle) const
{
    const auto& e = m_desc.engine;
    const float rpm = omega * k_rpmPerRad;
    const float drive = SampleCurve(e.torqueCurve, rpm);
    const float friction = e.frictionTorque + e.frictionPerRad * (std::max)(omega, 0.0f);
    // The curve is the net full-throttle output; closed throttle leaves the
    // pumping/friction losses (engine braking).
    return throttle * drive - (1.0f - throttle) * friction;
}

void Vehicle::UpdateGearbox(float dt, float drivelineRpm, float roadRpm)
{
    if (AdvanceShiftTimer(dt))
        return;
    m_autoShiftHold = (std::max)(m_autoShiftHold - dt, 0.0f);
    if (m_autoShiftHold > 0.0f)
        return;
    TryAutomaticShift(drivelineRpm, roadRpm);
}

bool Vehicle::AdvanceShiftTimer(float dt)
{
    if (m_shiftTimer <= 0.0f)
        return false;
    m_shiftTimer -= dt;
    if (m_shiftTimer > 0.0f)
        return true;
    const bool wasDownshift = m_pendingGear >= 1 && m_pendingGear < m_gear;
    m_shiftTimer = 0.0f;
    m_gear = m_pendingGear;
    m_autoShiftHold = wasDownshift ? k_autoDownshiftHold : k_autoUpshiftHold;
    return true;
}

void Vehicle::TryAutomaticShift(float drivelineRpm, float roadRpm)
{
    if (!m_automatic || m_gear < 1)
        return;
    const auto& gb = m_desc.gearbox;
    const int top = static_cast<int>(gb.ratios.size());
    if (drivelineRpm > gb.autoUpshiftRpm)
    {
        if (m_gear < top)
            SelectGear(m_gear + 1);
        return;
    }
    if (CanDownshift(roadRpm))
        SelectGear(m_gear - 1);
}

bool Vehicle::CanDownshift(float roadRpm) const
{
    if (m_gear <= 1)
        return false;
    const auto& gb = m_desc.gearbox;
    const float lowerRpm = roadRpm * GearRatio(m_gear - 1) / GearRatio(m_gear);
    // Coasting and light throttle follow autoDownshiftRpm; under braking or
    // full throttle (kickdown), drop a gear whenever the lower gear still
    // leaves a clean margin below the upshift point so the car does not lug
    // out of corners one gear too high.
    if (roadRpm < gb.autoDownshiftRpm)
        return lowerRpm < gb.autoUpshiftRpm - k_shiftMarginRpm;
    const bool demanding = m_input.brake > 0.3f || m_input.throttle > 0.8f;
    return demanding && lowerRpm < gb.autoUpshiftRpm - k_kickdownMarginRpm;
}

void Vehicle::UpdateGamepadSteering(const PhysicsWorld::BodyState& state, float dt, FXMVECTOR right, FXMVECTOR fwd)
{
    const XMVECTOR velocity = Load(state.linearVelocity);
    GamepadSteeringInput in;
    in.stick = m_input.steer;
    in.lateralVelocity = Dot(velocity, right);
    const float forward = Dot(velocity, fwd);
    in.speed = sqrtf(in.lateralVelocity * in.lateralVelocity + forward * forward);
    in.lateralAcceleration = m_telemetry.acceleration.x;
    // Peak grip at the static loads plus the current downforce.
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const float downforce = w < VehicleDesc::RearLeft ? m_telemetry.downforceFront : m_telemetry.downforceRear;
        const float load = (std::max)(m_wheels[w].staticLoad + 0.5f * downforce, 0.0f);
        in.maxLateralAcceleration += m_tires[w].PeakLateralForce(load, in.speed) / m_desc.chassis.mass;
    }
    in.maxSteerAngle = XMConvertToRadians(m_desc.front.maxSteerAngleDeg);
    in.trackWidth = fabsf(m_desc.wheels[VehicleDesc::RearRight].center.x -
                          m_desc.wheels[VehicleDesc::RearLeft].center.x);
    m_steer = m_steeringWheel = m_gamepadSteering.Step(in, dt);
}

void Vehicle::ComputeSteering()
{
    const auto& w = m_desc.wheels;
    for (int axle = 0; axle < 2; ++axle)
    {
        const auto& def = axle == 0 ? m_desc.front : m_desc.rear;
        const int left  = axle == 0 ? VehicleDesc::FrontLeft : VehicleDesc::RearLeft;
        const int right = left + 1;
        const float delta = m_steer * XMConvertToRadians(def.maxSteerAngleDeg);
        m_wheels[left].steer = m_wheels[right].steer = delta;
        if (fabsf(delta) < 1e-4f || def.ackermann <= 0.0f)
            continue;
        // Ackermann: both wheels turn about a common center on the other
        // axle's line; the inner wheel steers more.
        const float wheelbase = fabsf(0.5f * (w[0].center.z + w[1].center.z) -
                                      0.5f * (w[2].center.z + w[3].center.z));
        const float track = fabsf(w[right].center.x - w[left].center.x);
        const float radius = wheelbase / tanf(fabsf(delta));
        const float inner = atanf(wheelbase / (std::max)(radius - 0.5f * track, 0.01f));
        const float outer = atanf(wheelbase / (radius + 0.5f * track));
        const float sign = delta > 0.0f ? 1.0f : -1.0f;
        // Turning right (+): the right wheel is inside.
        const float rightAngle = sign * (sign > 0.0f ? inner : outer);
        const float leftAngle  = sign * (sign > 0.0f ? outer : inner);
        m_wheels[left].steer  = delta + def.ackermann * (leftAngle - delta);
        m_wheels[right].steer = delta + def.ackermann * (rightAngle - delta);
    }
}

void Vehicle::OnPhysicsStep(PhysicsWorld& world, float dt)
{
    if (m_controller)
    {
        VehicleInput input = m_input;
        m_controller->Drive(*this, world, dt, input);
        SetInput(input);
    }
    const PhysicsWorld::BodyState state = world.GetBodyState(m_body);
    const XMVECTOR position = Load(state.position);
    const XMVECTOR rotation = XMLoadFloat4(&state.rotation);
    const XMVECTOR right = XMVector3Rotate(XMVectorSet(1, 0, 0, 0), rotation);
    const XMVECTOR up    = XMVector3Rotate(XMVectorSet(0, 1, 0, 0), rotation);
    const XMVECTOR fwd   = XMVector3Rotate(XMVectorSet(0, 0, 1, 0), rotation);
    m_gravityUp = Dot(Load(world.GetSettings().gravity), up);
    const float yawRate = XMVectorGetY(XMVector3InverseRotate(Load(state.angularVelocity), rotation)); // + = right
    if (m_input.gamepadSteering)
        UpdateGamepadSteering(state, dt, right, fwd);
    else
    {
        m_steer = std::clamp(m_input.steer, -1.0f, 1.0f);
        m_gamepadSteering.Reset();
    }

    StepState step;
    PrepareDrivetrain(dt, yawRate, step);
    SampleContacts(world, dt, position, rotation, right, up, fwd);
    SolveWheelDynamics(dt, step);
    ApplyWheelForces(world, up, dt);
    m_aeroInput.wake = 0.0f;
    for (const auto& car : world.VehicleStates())
    {
        const XMFLOAT3 delta = Store(Load(car.position) - position);
        m_aeroInput.wake = (std::max)(m_aeroInput.wake, WakeStrength(delta, car.linearVelocity, state.linearVelocity));
    }
    ApplyAerodynamics(world, position, rotation);
    UpdateTelemetry(state, dt, right, up, fwd, step);
}

const SurfaceProperties& Vehicle::Surface(SurfaceId id) const
{
    static const SurfaceProperties k_default;
    return m_surfaces ? m_surfaces->Get(id) : k_default;
}

void Vehicle::PrepareDrivetrain(float dt, float yawRate, StepState& out)
{
    out.drivenLeft  = m_desc.front.driven ? VehicleDesc::FrontLeft : VehicleDesc::RearLeft;
    out.drivenRight = out.drivenLeft + 1;
    const float drivelineOmega =
        0.5f * (m_wheels[out.drivenLeft].omega + m_wheels[out.drivenRight].omega);
    // Road speed as driven-wheel spin: a locked or unloaded driven axle under-reads it,
    // so the free-rolling axle (when one is not driven) counts too.
    float roadOmega = fabsf(drivelineOmega);
    if (m_desc.front.driven != m_desc.rear.driven)
    {
        const int rolling = m_desc.front.driven ? VehicleDesc::RearLeft : VehicleDesc::FrontLeft;
        const float rollingSpeed = 0.5f * fabsf(m_wheels[rolling].omega * m_desc.wheels[rolling].radius +
                                                m_wheels[rolling + 1].omega * m_desc.wheels[rolling + 1].radius);
        roadOmega = (std::max)(roadOmega, rollingSpeed / m_desc.wheels[out.drivenLeft].radius);
    }
    UpdateGearbox(dt, fabsf(drivelineOmega * GearRatio(m_gear)) * k_rpmPerRad,
                  roadOmega * fabsf(GearRatio(m_gear)) * k_rpmPerRad);

    const float engineRpm = m_engineOmega * k_rpmPerRad;
    float throttle = RevLimitedThrottle(engineRpm);
    throttle *= TractionControlFactor(dt, out.drivenLeft, out.drivenRight, yawRate, throttle);
    throttle = IdleThrottle(throttle, engineRpm);

    out.shifting = m_shiftTimer > 0.0f;
    out.revMatchOmega = 0.0f;
    m_blipTimer  = (std::max)(m_blipTimer - dt, 0.0f);
    if (out.shifting && m_gear > 0)
    {
        // An upshift cuts the throttle so the unloaded engine does not flare; a downshift
        // blips it up to the crank speed of the target gear and no further, or closes it
        // when the crank already turns faster (wheels hooking up after wheelspin).
        if (m_pendingGear > m_gear)
            throttle = 0.0f;
        else if (m_pendingGear >= 1)
        {
            out.revMatchOmega = fabsf(drivelineOmega * GearRatio(m_pendingGear));
            throttle = m_engineOmega < out.revMatchOmega ? (std::max)(throttle, k_blipThrottle)
                                                         : IdleThrottle(0.0f, engineRpm);
        }
    }
    out.ratio    = out.shifting ? 0.0f : GearRatio(m_gear);
    out.throttle = throttle;
    out.clutch   = LaunchClutch(engineRpm, out.ratio, std::clamp(m_input.throttle, 0.0f, 1.0f), drivelineOmega);
    out.brake    = std::clamp(m_input.brake, 0.0f, 1.0f);
    out.handbrake = std::clamp(m_input.handbrake, 0.0f, 1.0f);
    out.drivenInertia = m_desc.AxleOf(out.drivenLeft).wheelInertia;
    ComputeSteering();
}

float Vehicle::RevLimitedThrottle(float engineRpm)
{
    const float limiter = m_desc.engine.limiterRpm;
    if (engineRpm >= limiter)
        m_limiterCut = true;
    else if (engineRpm < limiter - 300.0f)
        m_limiterCut = false;
    return m_limiterCut ? 0.0f : std::clamp(m_input.throttle, 0.0f, 1.0f);
}

float Vehicle::TractionControlFactor(float dt, int drivenLeft, int drivenRight, float yawRate, float requestedThrottle)
{
    if (m_tcLevel <= 0)
    {
        m_tcFactor = 1.0f;
        return 1.0f;
    }

    const float u = static_cast<float>(m_tcLevel - 1) / static_cast<float>(k_maxTcLevel - 1);
    float target = 1.0f;
    if (requestedThrottle > 0.01f)
    {
        // Cornering-compensated reference speed from the free-rolling axle
        // (left outer wheel moves faster by +halfTrack * yawRate when turning right).
        const int rollingLeft  = drivenLeft == VehicleDesc::RearLeft ? VehicleDesc::FrontLeft : VehicleDesc::RearLeft;
        const int rollingRight = rollingLeft + 1;
        float refCenter = 0.0f;
        int rollingCount = 0;
        for (int rw : { rollingLeft, rollingRight })
        {
            if (m_wheels[rw].contact && m_wheels[rw].load > 0.0f)
            {
                refCenter += m_wheels[rw].omega * m_desc.wheels[rw].radius;
                ++rollingCount;
            }
        }
        if (rollingCount > 0)
            refCenter /= static_cast<float>(rollingCount);
        else
            refCenter = 0.5f * (m_contacts[drivenLeft].vx + m_contacts[drivenRight].vx);

        const float halfTrack = 0.5f * fabsf(m_desc.wheels[drivenRight].center.x - m_desc.wheels[drivenLeft].center.x);
        const float latG = std::clamp(fabsf(m_telemetry.acceleration.x) / k_tcLatAccelRef, 0.0f, 1.0f);

        // Aim-slip tightens with TC level and lateral acceleration.
        const float baseSlip = k_tcBaseSlipLo + (k_tcBaseSlipHi - k_tcBaseSlipLo) * u;
        const float slipStart = baseSlip * (std::max)(0.25f, 1.0f - (0.35f + 0.45f * u) * latG);
        const float slipWindow = k_tcSlipWindowLo + (k_tcSlipWindowHi - k_tcSlipWindowLo) * u;
        const float latAngleStart = k_tcLatAngleLo + (k_tcLatAngleHi - k_tcLatAngleLo) * u;
        const float latAngleWindow = k_tcLatWindowLo + (k_tcLatWindowHi - k_tcLatWindowLo) * u;

        for (int w : { drivenLeft, drivenRight })
        {
            const WheelState& ws = m_wheels[w];
            const float sign = (w == drivenLeft) ? 1.0f : -1.0f;
            const float vRef = refCenter + sign * halfTrack * yawRate;
            const float vWheel = ws.omega * m_desc.wheels[w].radius;
            const float ecuSlip = (std::max)(vWheel - vRef, 0.0f) / (std::max)(fabsf(vRef), k_tcRefSpeedFloor);
            target = (std::min)(target, AidRamp(ecuSlip, slipStart, slipWindow));

            const float speed = PatchSpeed(w);
            if (speed >= k_tcLatMinSpeed)
            {
                const float slipAngle = fabsf(atanf(ws.tanSlip));
                target = (std::min)(target, AidRamp(slipAngle, latAngleStart, latAngleWindow));
            }
        }
    }

    const float cutRate = k_tcCutRateLo + (k_tcCutRateHi - k_tcCutRateLo) * u;
    const float recoverRate = k_tcRecoverRateLo + (k_tcRecoverRateHi - k_tcRecoverRateLo) * u;
    const float rate = target < m_tcFactor ? cutRate : recoverRate;
    m_tcFactor += (target - m_tcFactor) * (std::min)(1.0f, dt * rate);
    return m_tcFactor;
}

void Vehicle::UpdateAbsWheel(int wheel, float h, float brake)
{
    float target = 1.0f;
    const WheelState& ws = m_wheels[wheel];
    if (m_abs && brake > 0.0f && fabsf(m_contacts[wheel].vx) >= k_absMinSpeed)
    {
        const float speed = PatchSpeed(wheel);
        const float spx = m_tires[wheel].PeakSlipRatio(ws.load, speed);
        const float spy = m_tires[wheel].PeakLateralSlip(ws.load, speed);
        const float nx = (std::max)(-ws.slipRatio, 0.0f) / spx;
        const float ny = fabsf(sinf(atanf(ws.tanSlip))) / spy;
        target = AidRamp(nx, k_absLongStart, k_absLongWindow);
        if (nx > 0.05f)
            target = (std::min)(target, AidRamp(hypotf(nx, ny), k_absCombinedStart, k_absCombinedWindow));
    }
    const float rate = target < m_absFactor[wheel] ? k_absReleaseRate : k_absReapplyRate;
    m_absFactor[wheel] += (target - m_absFactor[wheel]) * (std::min)(1.0f, h * rate);
}

float Vehicle::PatchSpeed(int wheel) const
{
    return hypotf(m_contacts[wheel].vx, m_contacts[wheel].vy);
}

float Vehicle::IdleThrottle(float throttle, float engineRpm) const
{
    // Keeps the engine running below idle speed.
    if (engineRpm >= m_desc.engine.idleRpm)
        return throttle;
    const float idle = std::clamp((m_desc.engine.idleRpm - engineRpm) / 300.0f, 0.0f, 1.0f);
    return (std::max)(throttle, idle * 0.3f);
}

float Vehicle::LaunchClutch(float engineRpm, float ratio, float throttle, float drivelineOmega) const
{
    // Anti-stall auto-clutch: no creep at idle, no stall when stopping or rolling
    // backwards in gear (e.g. after a spin), and a launch slip point that rises
    // with throttle. Once the gearbox input turns safely above idle, locking it
    // cannot stall the engine, so the clutch stays closed.
    if (ratio == 0.0f)
        return 0.0f;
    const float inputRpm = drivelineOmega * ratio * k_rpmPerRad;
    if (inputRpm < -20.0f && throttle < 0.05f)
        return 0.0f;
    const float idle  = m_desc.engine.idleRpm;
    const float start = idle + 300.0f + throttle * 2200.0f;
    return (std::max)(Smoothstep(start, start + 1000.0f, engineRpm),
                      Smoothstep(idle + 300.0f, idle + 1000.0f, inputRpm));
}

bool Vehicle::CastGrid(PhysicsWorld& world, int wheel, XMVECTOR top, XMVECTOR up, XMVECTOR wheelForward,
                       XMVECTOR wheelLateral, ContactGrid& out, PhysicsWorld::RaycastHit& nearest) const
{
    const auto& sus = m_desc.AxleOf(wheel).suspension;
    const float travel = sus.bumpTravel + sus.droopTravel;
    const float radius = m_wheels[wheel].freeRadius;
    const float halfWidth = 0.5f * k_lineSpan * m_desc.wheels[wheel].width;
    const float reach = travel + radius + k_rayMargin;
    Ray ray;
    ray.direction = Store(XMVectorNegate(up));
    bool any = false, centre = false;
    for (int line = 0; line < k_contactLines; ++line)
    {
        const float y = halfWidth * (2.0f * line / (k_contactLines - 1) - 1.0f);
        for (int row = 0; row < k_contactRows; ++row)
        {
            const float x = k_rowSpan * radius * (2.0f * row / (k_contactRows - 1) - 1.0f);
            ContactSample& sample = out[line * k_contactRows + row];
            ray.origin = Store(XMVectorAdd(top, XMVectorAdd(XMVectorScale(wheelForward, x),
                                                            XMVectorScale(wheelLateral, y))));
            PhysicsWorld::RaycastHit hit;
            sample.hit = world.Raycast(ray, hit, reach, m_body, /*ignoreVehicles=*/true);
            if (!sample.hit)
                continue;
            sample.point = hit.point;
            sample.surface = hit.surface;
            // The compression at which the tire's circle touches the hit point.
            sample.ground = travel + sqrtf(radius * radius - x * x) - hit.t;
            const bool isCentre = line == k_contactLines / 2 && row == k_contactRows / 2;
            if (!any || (isCentre && !centre))
                nearest = hit;
            centre = centre || isCentre;
            any = true;
        }
    }
    return any;
}

void Vehicle::SampleContacts(PhysicsWorld& world, float dt, XMVECTOR position, XMVECTOR rotation,
                             XMVECTOR right, XMVECTOR up, XMVECTOR fwd)
{
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        WheelState& ws = m_wheels[w];
        WheelContact& c = m_contacts[w];
        const auto& wheel = m_desc.wheels[w];
        const auto& sus = m_desc.AxleOf(w).suspension;
        XMFLOAT3 topLocal = wheel.center;
        topLocal.y += sus.bumpTravel;
        const XMVECTOR top = ToWorld(position, rotation, topLocal);
        const XMVECTOR topVelocity = Load(world.GetPointVelocity(m_body, Store(top)));
        const float missed = XMVectorGetX(XMVector3Length(XMVectorSubtract(Load(c.predictedTop), top)));
        const bool history = c.history && missed < k_teleportDistance;

        // Chassis heave at this corner, felt by the wheel mass (an inertial frame
        // would need the chassis acceleration of this step, which Jolt has not
        // integrated yet; the last step's stands in).
        const float velocityUp = Dot(topVelocity, up);
        ws.chassisAccelUp = history ? std::clamp((velocityUp - ws.topVelocityUp) / dt,
                                                 -k_maxChassisAccel, k_maxChassisAccel) : 0.0f;
        ws.topVelocityUp = velocityUp;

        const float s = sinf(ws.steer), co = cosf(ws.steer);
        const XMVECTOR wheelForward = XMVectorAdd(XMVectorScale(fwd, co), XMVectorScale(right, s));
        const XMVECTOR wheelLateral = XMVectorSubtract(XMVectorScale(right, co), XMVectorScale(fwd, s));

        // The step starts on the last step's end grid, corrected by how far the
        // chassis missed its predicted pose along its up axis.
        PhysicsWorld::RaycastHit startHit;
        if (history)
        {
            const float shift = Dot(XMVectorSubtract(Load(c.predictedTop), top), up);
            c.start = c.end;
            for (ContactSample& sample : c.start)
                sample.ground += shift;
        }
        else
            CastGrid(world, w, top, up, wheelForward, wheelLateral, c.start, startHit);
        const XMVECTOR predictedTop = XMVectorAdd(top, XMVectorScale(topVelocity, dt));
        c.predictedTop = Store(predictedTop);
        c.hit = PhysicsWorld::RaycastHit{};
        const bool endContact = CastGrid(world, w, predictedTop, up, wheelForward, wheelLateral, c.end, c.hit);
        c.history = true;
        if (!endContact && !history)
            c.hit = startHit;

        bool startContact = false;
        for (int line = 0; line < k_contactLines; ++line)
        {
            float from = -FLT_MAX, to = -FLT_MAX;
            for (int row = 0; row < k_contactRows; ++row)
            {
                const ContactSample& a = c.start[line * k_contactRows + row];
                const ContactSample& b = c.end[line * k_contactRows + row];
                if (a.hit) from = (std::max)(from, a.ground);
                if (b.hit) to = (std::max)(to, b.ground);
            }
            startContact = startContact || from > -FLT_MAX;
            c.lineRate[line] = from > -FLT_MAX && to > -FLT_MAX ? (to - from) / dt : 0.0f;
        }
        ws.contact = startContact || endContact;

        const float travel = sus.bumpTravel + sus.droopTravel;
        c.hub = XMVectorSubtract(top, XMVectorScale(up, travel - ws.compression));
        if (!ws.contact)
            continue;
        const float stiffness = m_desc.AxleOf(w).tire.verticalStiffness;
        c.point = XMVectorSubtract(c.hub, XMVectorScale(up, ws.freeRadius - ws.load / stiffness));
        const XMVECTOR relative = XMVectorSubtract(Load(world.GetPointVelocity(m_body, Store(c.point))),
                                                   Load(c.hit.surfaceVelocity));
        const XMVECTOR n = XMVectorGetX(XMVector3LengthSq(Load(c.hit.normal))) > 0.5f ? Load(c.hit.normal) : up;
        c.forward = OnPlane(wheelForward, n);
        c.lateral = OnPlane(wheelLateral, n);
        c.vx = Dot(relative, c.forward);
        c.vy = Dot(relative, c.lateral);
        // Negative setup camber leans the top inboard; roll and banking add to it.
        const float setup = XMConvertToRadians(m_desc.AxleOf(w).camberDeg);
        ws.camber = setup * (w % 2 == 1 ? 1.0f : -1.0f) +
                    asinf(std::clamp(Dot(up, c.lateral), -1.0f, 1.0f));
    }
}

void Vehicle::SolveWheelDynamics(float dt, const StepState& step)
{
    ComputeLowSpeedDamping();
    m_fxSum.fill(0.0f);
    m_fySum.fill(0.0f);
    m_loadSum.fill(0.0f);
    m_gripLoadSum.fill(0.0f);
    m_resistanceLoadSum.fill(0.0f);
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        m_rateAtStart[w] = m_wheels[w].compressionRate;
    const float h = dt / k_subSteps;
    float engineOmega = m_engineOmega;
    m_clutchTorque = 0.0f;
    for (int substep = 0; substep < k_subSteps; ++substep)
    {
        IntegrateSuspension(h, (substep + 0.5f) / k_subSteps);
        engineOmega = IntegrateSubstep(h, step, engineOmega);
    }
    m_engineOmega = engineOmega;
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        m_wheels[w].freeRadius = m_wheels[w].restRadius +
                                 m_desc.AxleOf(w).tire.radiusPerRpm * fabsf(m_wheels[w].omega) * k_rpmPerRad;
}

void Vehicle::IntegrateSuspension(float h, float fraction)
{
    // Spring (slack once fully extended past its preload), dampers, bump stop, anti-roll bars, heave stop.
    float spring[VehicleDesc::WheelCount];
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const WheelState& ws = m_wheels[w];
        const auto& sus = m_desc.AxleOf(w).suspension;
        const float travel = sus.bumpTravel + sus.droopTravel;
        const float damper = ws.compressionRate >= 0.0f
            ? DamperForce(ws.compressionRate, sus.bumpDamping, sus.fastBumpDamping, sus.bumpKnee)
            : DamperForce(ws.compressionRate, sus.reboundDamping, sus.fastReboundDamping, sus.reboundKnee);
        spring[w] = (std::max)(ws.preload + sus.springRate * ws.compression, 0.0f) + damper;
        if (ws.compression > travel)
            spring[w] += sus.bumpStopRate * (ws.compression - travel);
    }
    for (int left : { VehicleDesc::FrontLeft, VehicleDesc::RearLeft })
    {
        const float bar = m_desc.AxleOf(left).suspension.antiRollRate *
                          (m_wheels[left].compression - m_wheels[left + 1].compression);
        spring[left] += bar;
        spring[left + 1] -= bar;
        const auto& sus = m_desc.AxleOf(left).suspension;
        const float heave = 0.5f * (m_wheels[left].compression + m_wheels[left + 1].compression) - sus.droopTravel;
        if (sus.heaveStopGap >= 0.0f && heave > sus.heaveStopGap)
        {
            const float stop = sus.heaveStopRate * (heave - sus.heaveStopGap);
            spring[left] += stop;
            spring[left + 1] += stop;
        }
    }

    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        WheelState& ws = m_wheels[w];
        const WheelContact& c = m_contacts[w];
        const auto& axle = m_desc.AxleOf(w);
        float load = 0.0f, gripLoad = 0.0f, resistanceLoad = 0.0f;
        const float speed = PatchSpeed(w);
        if (ws.contact)
        {
            const float tireDeflection = (std::max)(ws.load, 0.0f) / axle.tire.verticalStiffness;
            const float patch = std::clamp(k_envelopeRatio * 2.0f * sqrtf(2.0f * ws.freeRadius * tireDeflection),
                                           k_minEnvelope, k_maxEnvelope);
            const XMFLOAT3 forward = Store(c.forward);
            for (int line = 0; line < k_contactLines; ++line)
            {
                // The highest point under the tire's circle along this line, the
                // ground interpolated through the step, plus the surface's bumps
                // as the patch there feels them.
                float ground = -FLT_MAX;
                SurfaceId surface = k_defaultSurface;
                XMFLOAT3 contact = {};
                for (int row = 0; row < k_contactRows; ++row)
                {
                    const ContactSample& a = c.start[line * k_contactRows + row];
                    const ContactSample& b = c.end[line * k_contactRows + row];
                    const ContactSample* only = nullptr;
                    float g = 0.0f;
                    XMFLOAT3 p = {};
                    if (a.hit && b.hit)
                    {
                        g = a.ground + (b.ground - a.ground) * fraction;
                        XMStoreFloat3(&p, XMVectorLerp(Load(a.point), Load(b.point), fraction));
                        only = fraction < 0.5f ? &a : &b;
                    }
                    else if (a.hit && fraction < 0.5f)
                        only = &a;
                    else if (b.hit && fraction >= 0.5f)
                        only = &b;
                    else
                        continue;
                    if (!(a.hit && b.hit))
                    {
                        g = only->ground;
                        p = only->point;
                    }
                    g -= EffectiveSink(Surface(only->surface), speed, ws.digDepth);
                    if (g > ground)
                    {
                        ground = g;
                        surface = only->surface;
                        contact = p;
                    }
                }
                if (ground > -FLT_MAX)
                {
                    const SurfaceProperties& sp = Surface(surface);
                    ground += PatchBumpHeight(sp, contact, forward, patch) * (sp.sink > 0.0f ? k_looseBumpScale : 1.0f);
                }
                const float deflection = ground - ws.compression;
                if (deflection <= 0.0f)
                    continue;
                const float force = (std::max)(axle.tire.verticalStiffness * deflection +
                    axle.tire.verticalDamping * (c.lineRate[line] - ws.compressionRate), 0.0f) / k_contactLines;
                const SurfaceProperties& properties = Surface(surface);
                const float digFraction = IsDiggable(properties) ? ws.digDepth / k_maxDigDepth : 0.0f;
                load += force;
                gripLoad += force * properties.grip * (1.0f - k_digGripLoss * digFraction);
                resistanceLoad += force * (properties.rollingResistance + k_digResistance * digFraction);
            }
        }
        ws.load = load;
        if (load > 0.0f)
        {
            ws.grip = gripLoad / load;
            ws.resistance = resistanceLoad / load;
        }
        m_loadSum[w] += load;
        m_gripLoadSum[w] += gripLoad;
        m_resistanceLoadSum[w] += resistanceLoad;

        // Wheel heave relative to the chassis (semi-implicit Euler); full droop
        // is a hard stop that hands the wheel's momentum to the chassis.
        const float accel = (load - spring[w]) / axle.unsprungMass + m_gravityUp - ws.chassisAccelUp;
        ws.compressionRate += accel * h;
        ws.compression += ws.compressionRate * h;
        if (ws.compression < 0.0f)
        {
            ws.compression = 0.0f;
            ws.compressionRate = (std::max)(ws.compressionRate, 0.0f);
        }
    }
}

void Vehicle::ComputeLowSpeedDamping()
{
    // Below walking pace the lateral relaxation state acts as a spring;
    // near-critical damping against the corner mass keeps a stopped car from
    // oscillating sideways on its tires. The fade uses the full contact-patch
    // speed: a car sliding sideways has no forward wheel speed but is not slow.
    m_latDamping.fill(0.0f);
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const WheelState& ws = m_wheels[w];
        if (!ws.contact || ws.load <= 0.0f)
            continue;
        const auto& axle = m_desc.AxleOf(w);
        const float patchSpeed = PatchSpeed(w);
        const float fade = 1.0f - (std::min)(patchSpeed / k_lowSpeed, 1.0f);
        const float kLat = m_tires[w].CorneringStiffness(ws.load, patchSpeed) / axle.relaxationLengthLat;
        m_latDamping[w] = fade * 2.0f * k_dampingRatio * sqrtf(kLat * 0.25f * m_desc.chassis.mass);
    }
}

void Vehicle::ComputeWheelTorques(float h, const StepState& step)
{
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        WheelState& ws = m_wheels[w];
        const auto& axle = m_desc.AxleOf(w);
        const float r = m_desc.wheels[w].radius;
        ws.fx = ws.fy = 0.0f;
        m_forceSlope[w] = 0.0f;
        if (ws.contact)
        {
            // Keep slipRatio live while unloaded over a bump so ABS/TC catch
            // mid-air lockup or wheelspin.
            const float vd = (std::max)(fabsf(m_contacts[w].vx), k_slipSpeedFloor);
            ws.slipRatio = std::clamp((ws.omega * r - m_contacts[w].vx) / vd, -k_maxSlipRatio, k_maxSlipRatio);
            if (ws.load > 0.0f)
            {
                const TireModel& tire = m_tires[w];
                TireInput in;
                in.slipRatio  = ws.slipRatio;
                in.slipAngle  = atanf(ws.tanSlip);
                in.normalLoad = ws.load;
                in.speed      = PatchSpeed(w);
                in.camber     = ws.camber;
                // Surface grip scales the tire's friction (its forces at any slip).
                const TireForces f = tire.Evaluate(in);
                in.slipRatio += k_slopeEpsilon;
                const float slope = ws.grip * (tire.Evaluate(in).longitudinal - f.longitudinal) / k_slopeEpsilon;
                m_forceSlope[w] = (std::max)(slope, 0.0f) * r / vd;
                ws.fx = ws.grip * f.longitudinal;
                // The damper stands in for static friction at walking pace, so it fades out
                // when the rubber itself is sliding (spinning or skidding) and never pushes
                // the lateral force past the remaining friction budget.
                const float slideSpeed = hypotf(ws.omega * r - m_contacts[w].vx, m_contacts[w].vy);
                const float dampFade = 1.0f - (std::min)(slideSpeed / k_lowSpeed, 1.0f);
                const float limit = ws.grip * (std::max)(fabsf(f.lateral),
                                                         tire.PeakLateralForce(ws.load, in.speed) * dampFade);
                ws.fy = std::clamp(ws.grip * f.lateral - m_latDamping[w] * dampFade * m_contacts[w].vy, -limit, limit);
            }
        }
        UpdateAbsWheel(w, h, step.brake);
        m_externalTorque[w] = -ws.fx * r;
        m_brakeTorque[w] = step.brake * axle.maxBrakeTorque * m_absFactor[w] +
                           step.handbrake * axle.handbrakeTorque +
                           m_tires[w].RollingResistanceTorque(ws.load);
    }
}

float Vehicle::ClutchTorqueForSubstep(float h, const StepState& step, float engineOmega,
                                      float engineTorque) const
{
    // The torque that keeps crank and axle speeds locked through this
    // sub-step, unless it exceeds clutch capacity (slip).
    if (step.clutch <= 0.0f)
        return 0.0f;
    const auto& eng = m_desc.engine;
    const auto& gb = m_desc.gearbox;
    const float carrier = 0.5f * (m_wheels[step.drivenLeft].omega + m_wheels[step.drivenRight].omega);
    const float denom = h / eng.inertia +
                        step.ratio * step.ratio * gb.efficiency * h / (2.0f * step.drivenInertia);
    const float locked = (engineOmega - step.ratio * carrier + h * engineTorque / eng.inertia -
                          step.ratio * h * (m_externalTorque[step.drivenLeft] +
                                            m_externalTorque[step.drivenRight]) /
                          (2.0f * step.drivenInertia)) / denom;
    const float capacity = step.clutch * gb.clutchMaxTorque;
    return std::clamp(locked, -capacity, capacity);
}

void Vehicle::DistributeDifferential(float h, const StepState& step, float clutchTorque)
{
    // Clutch-type limited-slip differential: transfers torque from the faster
    // to the slower wheel up to preload + ramp * input torque.
    const auto& gb = m_desc.gearbox;
    const float input = clutchTorque * step.ratio * gb.efficiency;
    const float divergence = (m_wheels[step.drivenLeft].omega - m_wheels[step.drivenRight].omega) +
        h * (m_externalTorque[step.drivenLeft] - m_externalTorque[step.drivenRight]) /
        step.drivenInertia;
    const auto& diff = m_desc.differential;
    const float lockLimit = diff.preload +
        (input >= 0.0f ? diff.powerLock : diff.coastLock) * fabsf(input);
    const float transfer = std::clamp(divergence * step.drivenInertia / (2.0f * h), -lockLimit, lockLimit);
    m_externalTorque[step.drivenLeft]  += 0.5f * input - transfer;
    m_externalTorque[step.drivenRight] += 0.5f * input + transfer;
}

float Vehicle::IntegrateSubstep(float h, const StepState& step, float engineOmega)
{
    ComputeWheelTorques(h, step);
    const float engineTorque = EngineTorque(engineOmega, step.throttle);
    const float clutchTorque = ClutchTorqueForSubstep(h, step, engineOmega, engineTorque);
    const float blipFrom = engineOmega;
    engineOmega = (std::max)(engineOmega + h * (engineTorque - clutchTorque) / m_desc.engine.inertia,
                             0.0f);
    // The blip stops at the target; a crank already above it slows on its own.
    if (blipFrom < step.revMatchOmega && engineOmega > step.revMatchOmega)
        engineOmega = step.revMatchOmega;
    DistributeDifferential(h, step, clutchTorque);
    m_clutchTorque += clutchTorque / k_subSteps;
    IntegrateWheelSpeeds(h);
    return engineOmega;
}

void Vehicle::IntegrateWheelSpeeds(float h)
{
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        WheelState& ws = m_wheels[w];
        const auto& axle = m_desc.AxleOf(w);
        const float inertia = axle.wheelInertia;
        const float r = m_desc.wheels[w].radius;
        // Backward Euler with the tire force linearized in wheel speed:
        //   Fx(omega') = Fx + s * (omega' - omega)
        const float deltaOmega = (h * m_externalTorque[w] / inertia) /
                                 (1.0f + h * r * m_forceSlope[w] / inertia);
        ws.omega += deltaOmega;
        const float fx = ws.fx + m_forceSlope[w] * deltaOmega;
        // Brakes are friction: they stop the wheel but never reverse it.
        const float brakeDelta = h * m_brakeTorque[w] / inertia;
        ws.omega = fabsf(ws.omega) <= brakeDelta ? 0.0f
                 : ws.omega - (ws.omega > 0.0f ? brakeDelta : -brakeDelta);
        ws.spinAngle = fmodf(ws.spinAngle + ws.omega * h, XM_2PI);

        if (!ws.contact)
        {
            ws.slipRatio = ws.tanSlip = 0.0f;
            continue;
        }
        // Lateral slip relaxes over the relaxation length (integrated
        // implicitly):  sigma * d(tan a)/dt + |Vx| * tan a = Vy
        const float sy = axle.relaxationLengthLat;
        ws.tanSlip = (ws.tanSlip + h / sy * m_contacts[w].vy) /
                     (1.0f + h * fabsf(m_contacts[w].vx) / sy);
        ws.tanSlip = std::clamp(ws.tanSlip, -k_maxSlip, k_maxSlip);
        m_fxSum[w] += fx;
        m_fySum[w] += ws.fy;
    }
}

void Vehicle::ApplyWheelForces(PhysicsWorld& world, XMVECTOR up, float dt)
{
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        WheelState& ws = m_wheels[w];
        const WheelContact& c = m_contacts[w];
        const auto& axle = m_desc.AxleOf(w);
        const float loadSum = m_loadSum[w];
        ws.load = loadSum / k_subSteps;
        if (loadSum > 0.0f)
        {
            ws.grip = m_gripLoadSum[w] / loadSum;
            ws.resistance = m_resistanceLoadSum[w] / loadSum;
        }
        else
        {
            ws.grip = 1.0f;
            ws.resistance = 0.0f;
        }
        // The chassis feels the tire's load less what accelerated the wheel mass
        // along the suspension (momentum of the chassis + wheel pair).
        const float heave = axle.unsprungMass * (ws.compressionRate - m_rateAtStart[w]) / dt;
        world.AddForceAtPoint(m_body, Store(XMVectorScale(up, ws.load - heave)), Store(c.hub));
        if (!ws.contact)
        {
            ws.fx = ws.fy = 0.0f;
            ws.digDepth = 0.0f;
            continue;
        }
        ws.fx = m_fxSum[w] / k_subSteps;
        ws.fy = m_fySum[w] / k_subSteps;
        XMVECTOR force = XMVectorAdd(XMVectorScale(c.forward, ws.fx), XMVectorScale(c.lateral, ws.fy));
        // Rolling resistance of the surface drags against the patch's motion.
        const float speed = PatchSpeed(w);
        if (ws.resistance > 0.0f && speed > 1e-3f)
        {
            const float drag = ws.resistance * ws.load * (std::min)(speed / k_resistanceFadeSpeed, 1.0f) / speed;
            force = XMVectorSubtract(force, XMVectorScale(XMVectorAdd(XMVectorScale(c.forward, c.vx),
                                                                      XMVectorScale(c.lateral, c.vy)), drag));
        }
        // Low-speed wheelspin digs into gravel/dirt; rolling forward climbs out.
        const ContactSample& centre = c.end[(k_contactLines / 2) * k_contactRows + k_contactRows / 2];
        if (centre.hit && IsDiggable(Surface(centre.surface)))
        {
            const float spin = fabsf(ws.omega * m_desc.wheels[w].radius - c.vx);
            const float slow = 1.0f - (std::min)(speed / k_digMaxSpeed, 1.0f);
            const float excessSpin = (std::max)(spin - k_digSpinStart, 0.0f);
            if (excessSpin > 0.0f && slow > 0.0f && (ws.load > 0.0f || ws.digDepth > 0.0f))
                ws.digDepth = (std::min)(ws.digDepth + k_digRate * excessSpin * slow * dt, k_maxDigDepth);
            if (speed > 0.25f)
                ws.digDepth = (std::max)(ws.digDepth - k_digClimbRate * speed * dt, 0.0f);
        }
        else
            ws.digDepth = 0.0f;
        // Acting above the patch at the axle's roll center height stands in
        // for the suspension linkage geometry.
        const XMVECTOR apply = XMVectorAdd(c.point, XMVectorScale(up, axle.suspension.rollCenterHeight));
        world.AddForceAtPoint(m_body, Store(force), Store(apply));
        if (c.hit.dynamic)
            world.AddForceAtPoint(c.hit.body, Store(XMVectorSubtract(XMVectorNegate(force),
                                                                     XMVectorScale(up, ws.load))),
                                  Store(c.point));
    }
}

void Vehicle::ApplyAerodynamics(PhysicsWorld& world, XMVECTOR position, XMVECTOR rotation)
{
    // The aero reference plane follows suspension travel from the static ride heights.
    const AeroParams& aero = m_desc.aero;
    float rideHeight[VehicleDesc::WheelCount];
    // Suspension travel and tire deflection beyond their static values lower the car, tire growth lifts it.
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const WheelState& ws = m_wheels[w];
        const auto& axle = m_desc.AxleOf(w);
        rideHeight[w] = aero.staticRideHeight[w < VehicleDesc::RearLeft ? 0 : 1] -
                        (ws.compression - axle.suspension.droopTravel) -
                        (ws.load - ws.staticLoad) / axle.tire.verticalStiffness +
                        (ws.freeRadius - ws.restRadius);
    }
    AeroInput& in = m_aeroInput;
    in.frontRideHeight = 0.5f * (rideHeight[VehicleDesc::FrontLeft] + rideHeight[VehicleDesc::FrontRight]);
    in.rearRideHeight  = 0.5f * (rideHeight[VehicleDesc::RearLeft] + rideHeight[VehicleDesc::RearRight]);
    in.rollSlope = 0.0f;
    for (int left : { VehicleDesc::FrontLeft, VehicleDesc::RearLeft })
        in.rollSlope += 0.5f * (rideHeight[left + 1] - rideHeight[left]) /
                        (m_desc.wheels[left + 1].center.x - m_desc.wheels[left].center.x);

    XMVECTOR points[AeroElementCount];
    for (int e = 0; e < AeroElementCount; ++e)
    {
        points[e] = ToWorld(position, rotation, AeroElementCenter(aero, e));
        const XMVECTOR velocity = Load(world.GetPointVelocity(m_body, Store(points[e])));
        in.elementVelocity[e] = Store(XMVector3InverseRotate(velocity, rotation));
    }
    m_aeroForces = EvaluateAero(aero, in);
    for (int e = 0; e < AeroElementCount; ++e)
        world.AddForceAtPoint(m_body, Store(XMVector3Rotate(Load(m_aeroForces.elements[e].force), rotation)),
                              Store(points[e]));
}

void Vehicle::UpdateTelemetry(const PhysicsWorld::BodyState& state, float dt,
                              XMVECTOR right, XMVECTOR up, XMVECTOR fwd, const StepState& step)
{
    const XMVECTOR velocity = Load(state.linearVelocity);
    VehicleTelemetry& t = m_telemetry;
    t.speed     = Dot(velocity, fwd);
    t.engineRpm = m_engineOmega * k_rpmPerRad;
    t.gear      = step.shifting ? m_pendingGear : m_gear;
    t.clutch    = step.clutch;
    t.throttle  = m_blipTimer > 0.0f ? (std::max)(step.throttle, k_blipThrottle) : step.throttle;
    const float carrier = 0.5f * (m_wheels[step.drivenLeft].omega + m_wheels[step.drivenRight].omega);
    t.transmissionRpm    = fabsf(carrier) * m_desc.gearbox.finalDrive * k_rpmPerRad;
    t.transmissionTorque = m_clutchTorque;
    t.shifting  = step.shifting;
    t.throttlePedal = std::clamp(m_input.throttle, 0.0f, 1.0f);
    if (m_blipTimer > 0.0f)
        t.throttlePedal = (std::max)(t.throttlePedal, k_blipThrottle);
    t.brake     = std::clamp(m_input.brake, 0.0f, 1.0f);
    t.tractionControlActive = m_tcFactor < 0.95f && m_input.throttle > 0.0f;
    t.tractionControlCut    = t.tractionControlActive ? 1.0f - m_tcFactor : 0.0f;
    const float minAbs = (std::min)((std::min)(m_absFactor[0], m_absFactor[1]),
                                    (std::min)(m_absFactor[2], m_absFactor[3]));
    t.absActive = step.brake > 0.0f && minAbs < 0.95f;
    const XMVECTOR accel = XMVectorScale(XMVectorSubtract(velocity, Load(m_prevVelocity)), 1.0f / dt);
    t.acceleration = { Dot(accel, right), Dot(accel, up), Dot(accel, fwd) };
    m_prevVelocity = state.linearVelocity;
    t.downforceFront  = m_aeroForces.downforceFront;
    t.downforceRear   = m_aeroForces.downforceRear;
    t.drag            = m_aeroForces.drag;
    t.wake            = m_aeroInput.wake;
    t.rideHeightFront = m_aeroInput.frontRideHeight;
    t.rideHeightRear  = m_aeroInput.rearRideHeight;
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const WheelState& ws = m_wheels[w];
        const WheelContact& c = m_contacts[w];
        WheelTelemetry& wt = t.wheels[w];
        wt.contact           = ws.contact;
        wt.compression       = ws.compression;
        wt.suspensionVelocity = ws.compressionRate;
        wt.load              = ws.load;
        wt.slipRatio         = ws.slipRatio;
        wt.slipAngle         = atanf(ws.tanSlip);
        wt.longitudinalForce = ws.fx;
        wt.lateralForce      = ws.fy;
        wt.angularVelocity   = ws.omega;
        wt.steerAngle        = ws.steer;
        wt.camber            = ws.camber;
        float slidePower = 0.0f;
        const bool grounded = ws.contact && ws.load > 0.0f;
        if (grounded)
        {
            wt.contactPoint  = Store(c.point);
            wt.contactNormal = c.hit.normal;
            const float r = m_desc.wheels[w].radius;
            const float vSlipLong = c.vx - ws.omega * r;
            const float vSlipLat  = c.vy;
            const XMVECTOR slipVel = XMVectorAdd(XMVectorScale(c.forward, vSlipLong),
                                                 XMVectorScale(c.lateral, vSlipLat));
            wt.slipVelocity = Store(slipVel);
            wt.slideSpeed   = hypotf(vSlipLong, vSlipLat);

            const float patchSpeed = PatchSpeed(w);
            const float combinedSlip = hypotf(ws.slipRatio / m_tires[w].PeakSlipRatio(ws.load, patchSpeed),
                                              sinf(wt.slipAngle) / m_tires[w].PeakLateralSlip(ws.load, patchSpeed));
            slidePower = hypotf(ws.fx, ws.fy) * wt.slideSpeed *
                         Smoothstep(k_smokeSlipStart, k_smokeSlipFull, combinedSlip);
            wt.availableForce = m_tires[w].PeakLateralForce(ws.load, patchSpeed);
        }
        else
        {
            wt.availableForce = 0.0f;
            wt.contactPoint  = {};
            wt.contactNormal = { 0.0f, 1.0f, 0.0f };
            wt.slipVelocity  = {};
            wt.slideSpeed    = 0.0f;
        }
        float& heat = m_slideHeat[w];
        const float tau = slidePower > heat ? k_smokeHeatRise : k_smokeHeatFall;
        heat += (slidePower - heat) * (1.0f - expf(-dt / tau));
        wt.smokeIntensity = grounded ? Smoothstep(k_smokePowerStart, k_smokePowerFull, heat) : 0.0f;
        wt.tireDeflection    = ws.load / m_desc.AxleOf(w).tire.verticalStiffness;
        wt.grip              = ws.grip;
        wt.digDepth          = ws.digDepth;
        const ContactSample& centre = m_contacts[w].end[(k_contactLines / 2) * k_contactRows + k_contactRows / 2];
        wt.surface           = centre.hit ? centre.surface : k_defaultSurface;
    }
}

XMMATRIX Vehicle::GetSpindleLocalMatrix(int wheel) const
{
    const WheelState& ws = m_wheels[wheel];
    const auto& axle = m_desc.AxleOf(wheel);
    const auto& sus = axle.suspension;
    XMFLOAT3 center = m_desc.wheels[wheel].center;
    center.y += (std::min)(ws.compression, sus.bumpTravel + sus.droopTravel) - sus.droopTravel;
    // Negative camber leans the wheel top inboard: a -Z rotation tilts +Y toward +X (left
    // wheels, even), a +Z rotation toward -X (right wheels, odd).
    const float camberZ = XMConvertToRadians(axle.camberDeg) * (wheel % 2 == 1 ? -1.0f : 1.0f);
    return XMMatrixRotationZ(camberZ) * XMMatrixRotationY(ws.steer) *
           XMMatrixTranslation(center.x, center.y, center.z);
}

XMMATRIX Vehicle::GetWheelLocalMatrix(int wheel) const
{
    return XMMatrixRotationX(m_wheels[wheel].spinAngle) * GetSpindleLocalMatrix(wheel);
}

XMMATRIX Vehicle::GetSteeringWheelLocalMatrix() const
{
    const auto& sw = m_desc.steeringWheel;
    const XMVECTOR axis = XMLoadFloat3(&sw.axis);
    const float lenSq = XMVectorGetX(XMVector3LengthSq(axis));
    const XMMATRIX rot = lenSq > 1e-6f
        ? XMMatrixRotationAxis(XMVector3Normalize(axis), -m_steeringWheel * XMConvertToRadians(sw.maxAngleDeg))
        : XMMatrixIdentity();
    return rot * XMMatrixTranslation(sw.position.x, sw.position.y, sw.position.z);
}

} // namespace SE
