#include "Engine/AI/AIDriver.h"

#include <algorithm>
#include <cmath>
#include "Engine/AI/RacingLine.h"
#include "Engine/AI/TrackNav.h"

using namespace DirectX;

namespace SE {

namespace {

constexpr float k_pi = 3.14159265f;
constexpr float k_feedForwardSpan = 4.0f;  // m over which the target's slope is taken
constexpr float k_lookaheadTime = 0.45f;   // s to the pursued point
constexpr float k_minLookahead = 7.0f;     // m
constexpr float k_maxLookahead = 35.0f;    // m
constexpr float k_rejoinSlope = 0.18f;     // lateral m per m when returning to the line
constexpr float k_rejoinError = 2.0f;      // m off the line before rejoining gently
constexpr float k_yawGain = 1.0f;          // yaw-rate loop, proportional
constexpr float k_yawIntegralGain = 2.0f;  // 1/s
constexpr float k_yawIntegralLimit = 1.5f; // rad/s
constexpr float k_slipControlSpeed = 8.0f; // m/s above which steering stops at the tires' peak slip
constexpr float k_wideStart = 0.3f;        // m wide of the line where an understeering car starts to lift
constexpr float k_wideFull = 1.0f;         // m wide where it lifts to what its cornering allows
constexpr float k_minLiftShare = 0.85f;    // share of the planned speed it lifts to at most
constexpr float k_pedalLead = 0.05f;       // s the pedals act ahead (the next steps)
constexpr float k_speedGain = 4.0f;        // m/s^2 per m/s of speed error
constexpr float k_speedIntegralGain = 1.0f;
constexpr float k_speedIntegralLimit = 3.0f; // m/s^2
constexpr float k_stuckTime = 10.0f;       // s below 1 m/s before the car is out
constexpr float k_upsetTime = 3.0f;        // s on its side or roof before the car is out

XMVECTOR Load(const XMFLOAT3& v) { return XMLoadFloat3(&v); }
float Dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

float WrapAngle(float a)
{
    while (a > k_pi)
        a -= 2.0f * k_pi;
    while (a < -k_pi)
        a += 2.0f * k_pi;
    return a;
}

} // namespace

const char* DriverStatusName(DriverStatus status)
{
    switch (status)
    {
    case DriverStatus::Waiting: return "waiting";
    case DriverStatus::Driving: return "driving";
    case DriverStatus::Stuck: return "stuck";
    }
    return "waiting";
}

AIDriver::AIDriver(std::shared_ptr<const TrackNav> track, const DriverProfile& profile)
    : m_track(std::move(track))
    , m_profile(profile)
{
}

void AIDriver::SetLines(std::shared_ptr<const RacingLineSet> lines)
{
    m_lines = std::move(lines);
    SelectLine();
}

void AIDriver::SetProfile(const DriverProfile& profile)
{
    m_profile = profile;
    SelectLine();
}

void AIDriver::SelectLine()
{
    m_line = nullptr;
    m_speeds.clear();
    if (!m_lines || m_lines->lines.empty())
        return;
    m_line = m_lines->Find(m_profile.line);
    if (!m_line)
        m_line = m_lines->Optimal();
    if (!m_line)
        m_line = &m_lines->lines.front();
    const TrackPath& main = m_track->Main();
    if (m_lines->envelope.Valid())
        ComputeSpeedProfile(main, m_line->lateral, m_lines->envelope, &m_speeds, nullptr,
                            { m_profile.grip, m_profile.braking });
    else
        m_speeds = m_line->speed;

    // The line's curvature in the road plane (+ = right), over the car's length (+-2 stations).
    const auto& st = main.Stations();
    const int count = static_cast<int>(st.size());
    const auto point = [&](int i) {
        const int k = ((i % count) + count) % count;
        return XMLoadFloat3(&st[k].position) + XMLoadFloat3(&st[k].right) * m_line->lateral[k];
    };
    std::vector<float> raw(st.size());
    for (int i = 0; i < count; ++i)
    {
        const XMVECTOR a = point(i - 1), b = point(i), c = point(i + 1);
        const float la = (std::max)(XMVectorGetX(XMVector3Length(b - a)), 1e-3f);
        const float lb = (std::max)(XMVectorGetX(XMVector3Length(c - b)), 1e-3f);
        const XMVECTOR k = ((c - b) / lb - (b - a) / la) * (2.0f / (la + lb));
        raw[i] = Dot(k, XMLoadFloat3(&st[i].right));
    }
    m_curvature.assign(st.size(), 0.0f);
    for (int i = 0; i < count; ++i)
    {
        float sum = 0.0f, weights = 0.0f;
        for (int k = -2; k <= 2; ++k)
        {
            const float w = static_cast<float>(3 - abs(k));
            sum += w * raw[((i + k) % count + count) % count];
            weights += w;
        }
        m_curvature[i] = sum / weights;
    }
}

float AIDriver::StationValue(const std::vector<float>& values, float s) const
{
    const TrackPath& main = m_track->Main();
    const auto& st = main.Stations();
    s = main.Wrap(s);
    const size_t i = static_cast<size_t>(main.SegmentAt(s));
    const size_t j = (i + 1) % st.size();
    float length = st[j].s - st[i].s;
    if (length <= 0.0f)
        length += main.Length();
    const float t = std::clamp((s - st[i].s) / (std::max)(length, 1e-3f), 0.0f, 1.0f);
    return values[i] + (values[j] - values[i]) * t;
}

void AIDriver::UpdateLap(float s, float dt)
{
    if (m_state.timing)
        m_state.lapTime += dt;
    const float length = m_track->Main().Length();
    if (m_located && m_state.s > 0.75f * length && s < 0.25f * length)
    {
        if (m_state.timing)
        {
            m_state.lastLap = m_state.lapTime;
            m_state.bestLap = m_state.bestLap > 0.0f ? (std::min)(m_state.bestLap, m_state.lastLap) : m_state.lastLap;
            ++m_state.laps;
        }
        m_state.timing = true;
        m_state.lapTime = 0.0f;
    }
}

void AIDriver::Drive(const Vehicle& vehicle, const PhysicsWorld& world, float dt, VehicleInput& input)
{
    const TrackPath& main = m_track->Main();
    const PhysicsWorld::BodyState body = world.GetBodyState(vehicle.GetBody());
    const XMVECTOR rotation = XMLoadFloat4(&body.rotation);
    const XMVECTOR right = XMVector3Rotate(XMVectorSet(1, 0, 0, 0), rotation);
    const XMVECTOR up = XMVector3Rotate(XMVectorSet(0, 1, 0, 0), rotation);
    const XMVECTOR forward = XMVector3Rotate(XMVectorSet(0, 0, 1, 0), rotation);
    const XMVECTOR velocity = Load(body.linearVelocity);
    const float forwardSpeed = Dot(velocity, forward);
    const float lateralSpeed = Dot(velocity, right);
    const float yawRate = XMVectorGetY(XMVector3InverseRotate(Load(body.angularVelocity), rotation)); // + = right

    const TrackProjection p = main.Project(body.position, m_hint);
    m_hint = p.segment;
    UpdateLap(p.s, dt);
    m_state.s = p.s;
    m_state.lateral = p.lateral;
    m_located = true;

    const VehicleInput hold = { 0.0f, 1.0f, m_steer, 0.0f };
    if (m_state.status == DriverStatus::Stuck)
    {
        input = hold;
        return;
    }
    if (!m_line)
    {
        m_state.status = DriverStatus::Waiting;
        input = hold;
        return;
    }
    m_state.status = DriverStatus::Driving;

    m_stillTime = XMVectorGetX(XMVector3Length(velocity)) < 1.0f ? m_stillTime + dt : 0.0f;
    m_upsetTime = XMVectorGetY(up) < 0.3f ? m_upsetTime + dt : 0.0f;
    if (m_stillTime > k_stuckTime || m_upsetTime > k_upsetTime)
    {
        m_state.status = DriverStatus::Stuck;
        input = hold;
        return;
    }

    // --- Steering --------------------------------------------------------------
    const VehicleDesc& desc = vehicle.GetDesc();
    const float wheelbase = fabsf(0.5f * (desc.wheels[VehicleDesc::FrontLeft].center.z + desc.wheels[VehicleDesc::FrontRight].center.z) -
                                  0.5f * (desc.wheels[VehicleDesc::RearLeft].center.z + desc.wheels[VehicleDesc::RearRight].center.z));
    const float maxSteer = XMConvertToRadians((std::max)(desc.front.maxSteerAngleDeg, 1.0f));

    const float lineLateral = m_line->LateralAt(main, p.s);
    m_state.lineError = p.lateral - lineLateral;
    const float lookahead = std::clamp(k_lookaheadTime * forwardSpeed, k_minLookahead, k_maxLookahead);
    const float aimS = p.s + lookahead;
    float aimLateral = m_line->LateralAt(main, aimS);
    if (fabsf(m_state.lineError) > k_rejoinError)
    {
        const float step = k_rejoinSlope * lookahead;
        aimLateral = p.lateral + std::clamp(aimLateral - p.lateral, -step, step);
    }
    const XMVECTOR toAim = XMVectorSubtract(Load(main.Point(aimS, aimLateral)), Load(body.position));
    const float aimX = Dot(toAim, right), aimZ = Dot(toAim, forward);
    const float aimDistance = (std::max)(sqrtf(aimX * aimX + aimZ * aimZ), 1.0f);
    const float course = forwardSpeed > 2.0f ? atan2f(lateralSpeed, forwardSpeed) : 0.0f;
    const float bearing = WrapAngle(atan2f(aimX, aimZ) - course);
    const float curvature = 2.0f * (fabsf(bearing) < 0.5f * k_pi ? sinf(bearing) : (bearing > 0.0f ? 1.0f : -1.0f)) /
                            aimDistance;

    const float speed = (std::max)(forwardSpeed, 3.0f);
    const float yawError = speed * curvature - yawRate;
    const VehicleTelemetry& telemetry = vehicle.GetTelemetry();
    const WheelTelemetry& fl = telemetry.wheels[VehicleDesc::FrontLeft];
    const WheelTelemetry& fr = telemetry.wheels[VehicleDesc::FrontRight];
    const bool slipControl = forwardSpeed > k_slipControlSpeed && fl.contact && fr.contact;
    const float current = m_steer * maxSteer;

    // Feed-forward: at speed, steer by the front tires' slip. Slip angle =
    // direction of travel - wheel angle, so the fronts travel along current +
    // their slip; steering past that by the slip angle that makes the front
    // axle's share of the cornering force (moment balance about the centre of
    // mass) gives the curvature with the car's own understeer and body slip
    // included. Slow, the geometric (Ackermann) angle.
    float steerFeedForward = atanf(wheelbase * curvature);
    if (slipControl)
    {
        const float frontZ = 0.5f * (desc.wheels[VehicleDesc::FrontLeft].center.z + desc.wheels[VehicleDesc::FrontRight].center.z);
        const float rearZ = 0.5f * (desc.wheels[VehicleDesc::RearLeft].center.z + desc.wheels[VehicleDesc::RearRight].center.z);
        const float frontShare = std::clamp((desc.chassis.centerOfMass.z - rearZ) / (frontZ - rearZ), 0.1f, 0.9f);
        const float needed = desc.chassis.mass * speed * speed * curvature * frontShare; // N, + = right
        const float available = fl.availableForce * fl.grip + fr.availableForce * fr.grip;
        const float use = std::clamp(needed / (std::max)(available, 1.0f), -1.0f, 1.0f);
        const float peak = asinf((std::min)(vehicle.GetTire(VehicleDesc::FrontLeft).PeakLateralSlip(0.5f * (fl.load + fr.load), forwardSpeed), 0.95f));
        // Lateral force rises roughly as sin(pi/2 x slip / peak slip) up to the peak.
        const float slip = peak * (2.0f / k_pi) * asinf(fabsf(use));
        const float travel = current + 0.5f * (fl.slipAngle + fr.slipAngle);
        steerFeedForward = travel + (use >= 0.0f ? slip : -slip);
    }
    const float wanted = steerFeedForward + wheelbase / speed * (k_yawGain * yawError + m_yawIntegral);

    // Never past the front tires' peak slip angle.
    float low = -maxSteer, high = maxSteer;
    if (slipControl)
    {
        // Per front tire, the steering that puts it at its peak slip angle
        // (the steering may change by the slip left before the peak); the
        // loaded outer tire peaks at the larger angle and carries most of the
        // force, so the more permissive tire sets the limit.
        float wheelLow = -maxSteer, wheelHigh = -maxSteer, wheelLowMin = maxSteer;
        for (const WheelTelemetry* wheel : { &fl, &fr })
        {
            const float peak = asinf((std::min)(vehicle.GetTire(VehicleDesc::FrontLeft).PeakLateralSlip(wheel->load, forwardSpeed), 0.95f));
            wheelHigh = (std::max)(wheelHigh, current + wheel->slipAngle + peak);
            wheelLowMin = (std::min)(wheelLowMin, current + wheel->slipAngle - peak);
        }
        wheelLow = wheelLowMin;
        low = (std::max)(low, wheelLow);
        high = (std::min)(high, wheelHigh);
        if (low > high)
            low = high = std::clamp(current, -maxSteer, maxSteer);
    }
    const float steerAngle = std::clamp(wanted, low, high);
    // Understeer: the front tires are at their peak, the car still needs more
    // curvature and it runs wide of the line. Lift toward the speed at which its
    // present cornering follows the line's curve, fully once 1 m wide.
    float understeerSpeed = 1.0e4f, understeer = 0.0f;
    const float lineCurvature = LineCurvature(p.s);
    if (((wanted > high && curvature > 0.0f) || (wanted < low && curvature < 0.0f)) && lineCurvature * curvature > 0.0f)
    {
        const float wide = curvature > 0.0f ? -m_state.lineError : m_state.lineError;
        understeer = std::clamp((wide - k_wideStart) / (k_wideFull - k_wideStart), 0.0f, 1.0f);
        understeerSpeed = sqrtf(fabsf(yawRate * forwardSpeed) / (std::max)(fabsf(lineCurvature), 1e-4f));
    }
    // Integrate the yaw error unless the clamp is holding the steering against it.
    if (!(wanted > high && yawError > 0.0f) && !(wanted < low && yawError < 0.0f))
        m_yawIntegral = std::clamp(m_yawIntegral + k_yawIntegralGain * yawError * dt, -k_yawIntegralLimit,
                                   k_yawIntegralLimit);
    const float maxChange = m_profile.steerRate * dt;
    m_steer = std::clamp(m_steer + std::clamp(steerAngle / maxSteer - m_steer, -maxChange, maxChange), -1.0f, 1.0f);

    // --- Pedals ----------------------------------------------------------------
    const VehicleEnvelope& envelope = m_lines->envelope;
    const float lead = p.s + (std::max)(forwardSpeed, 0.0f) * k_pedalLead;
    const float planned = TargetSpeed(lead);
    const float beyond = TargetSpeed(lead + k_feedForwardSpan);
    float feedForward = (beyond * beyond - planned * planned) / (2.0f * k_feedForwardSpan);
    float target = planned;
    if (understeerSpeed < planned && understeer > 0.0f)
    {
        target = planned + understeer * ((std::max)(understeerSpeed, k_minLiftShare * planned) - planned);
        feedForward *= 1.0f - understeer;
    }
    m_state.targetSpeed = target;
    const float error = target - forwardSpeed;
    const float accel = feedForward + k_speedGain * error + m_speedIntegral;
    const float v = (std::max)(forwardSpeed, 0.0f);
    const float coast = envelope.Valid() ? envelope.Coast(v) : 1.0f;
    const float full = envelope.Valid() ? envelope.Accel(v) : 5.0f;
    const float braking = envelope.Valid() ? envelope.Brake(v) : 9.0f;
    float throttle = 0.0f, brake = 0.0f;
    if (accel >= -coast)
        throttle = std::clamp((accel + coast) / (std::max)(full + coast, 0.5f), 0.0f, 1.0f);
    else
        brake = std::clamp((-accel - coast) / (std::max)(braking - coast, 1.0f), 0.0f, 1.0f);
    if ((throttle > 0.0f && throttle < 1.0f) || (brake > 0.0f && brake < 1.0f))
        m_speedIntegral = std::clamp(m_speedIntegral + k_speedIntegralGain * error * dt, -k_speedIntegralLimit,
                                     k_speedIntegralLimit);

    input.throttle = throttle;
    input.brake = brake;
    input.steer = m_steer;
    input.handbrake = 0.0f;
}

} // namespace SE
