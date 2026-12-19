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
constexpr float k_stuckTime = 10.0f;       // s without getting k_stuckDistance anywhere before the car is out
constexpr float k_stuckDistance = 3.0f;    // m
constexpr float k_upsetTime = 3.0f;        // s on its side or roof before the car is out

constexpr float k_cornerRamp = 25.0f;      // m over which a corner's grip share fades in and out
constexpr float k_brakingReach = 200.0f;   // m before a corner its braking share applies (at most)
constexpr float k_variation = 0.04f;       // share of grip/braking a corner varies by per lap at consistency 0 (1 sigma)
constexpr float k_spinSlip = 0.6f;         // rad of body slip past which the car is spinning
constexpr float k_spinSpeed = 5.0f;        // m/s above which a slide that far is a spin
constexpr float k_turnRoundHeading = 0.9f; // rad off the track's direction, slow, that needs turning round
constexpr float k_turnRoundSpeed = 8.0f;   // m/s
constexpr float k_recoveredHeading = 0.35f; // rad: back on its way
constexpr float k_recoverySpeed = 6.0f;    // m/s turning round
constexpr float k_reverseSpeed = 3.0f;     // m/s backing up
constexpr float k_reverseTime = 6.0f;      // s at most per reverse
constexpr float k_snapTime = 0.3f;         // s a spin's snap unwinds the lock for (at full severity)
constexpr float k_lateBrakeDrop = 12.0f;   // m/s a corner's braking zone must shed for a late braking mistake
constexpr float k_wideRamp = 40.0f;        // m an overcooked corner's extra speed fades in and out over
constexpr float k_wideDrop = 8.0f;         // m/s a corner's braking zone must shed for an overcooking mistake
constexpr float k_blockedTime = 2.0f;      // s pushing against something without moving before backing off
constexpr float k_halfLength = 2.4f;       // m from the car's centre to its nose or tail (with a margin)
constexpr float k_recoveryAim = 15.0f;     // m ahead along the track the car turns toward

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

// Multiplies `values` (one per main station) by `factor` over [from, to],
// fading in and out over `ramp` metres on each side.
void ApplyOver(const TrackPath& main, std::vector<float>& values, float from, float to, float ramp, float factor)
{
    const auto& st = main.Stations();
    const int count = static_cast<int>(st.size());
    const float begin = main.Wrap(from - ramp);
    const float total = main.Wrap(to - from) + 2.0f * ramp;
    int i = main.SegmentAt(begin);
    for (int n = 0; n < count; ++n, i = (i + 1) % count)
    {
        const float d = main.Wrap(st[i].s - begin);
        if (d > total)
        {
            if (n > 0)
                break;
            continue; // the station at or before `begin`
        }
        const float w = ramp > 0.0f ? std::clamp((std::min)(d, total - d) / ramp, 0.0f, 1.0f) : 1.0f;
        values[i] *= 1.0f + w * (factor - 1.0f);
    }
}

} // namespace

const char* DriverStatusName(DriverStatus status)
{
    switch (status)
    {
    case DriverStatus::Waiting: return "waiting";
    case DriverStatus::Driving: return "driving";
    case DriverStatus::Recovering: return "recovering";
    case DriverStatus::Stuck: return "stuck";
    }
    return "waiting";
}

const char* DriverRecoveryName(DriverRecovery recovery)
{
    switch (recovery)
    {
    case DriverRecovery::Stopping: return "stopping";
    case DriverRecovery::Forward: return "forward";
    case DriverRecovery::Reverse: return "reverse";
    }
    return "stopping";
}

const char* DriverMistakeName(DriverMistake mistake)
{
    switch (mistake)
    {
    case DriverMistake::LateBrake: return "late_brake";
    case DriverMistake::Wide: return "wide";
    case DriverMistake::Spin: return "spin";
    default: return "none";
    }
}

DriverMistake DriverMistakeFromName(const std::string& name)
{
    for (int i = 1; i < static_cast<int>(DriverMistake::Count); ++i)
        if (name == DriverMistakeName(static_cast<DriverMistake>(i)))
            return static_cast<DriverMistake>(i);
    return DriverMistake::None;
}

float CornerSkill::For(const TrackCorner& corner) const
{
    float share = medium;
    switch (corner.type)
    {
    case CornerType::Hairpin: share = hairpin; break;
    case CornerType::Slow: share = slow; break;
    case CornerType::Medium: share = medium; break;
    case CornerType::Fast: share = fast; break;
    }
    return corner.chicane ? share * chicane : share;
}

float DriverProfile::SteerRate() const { return 2.5f * powf(2.0f, 1.0f - 2.0f * smoothness); }
float DriverProfile::ThrottleRate() const { return 6.0f * powf(3.0f, 1.0f - 2.0f * smoothness); }
float DriverProfile::BrakeRate() const { return 10.0f * powf(3.0f, 1.0f - 2.0f * smoothness); }

AIDriver::AIDriver(std::shared_ptr<const TrackNav> track, const DriverProfile& profile)
    : m_track(std::move(track))
    , m_profile(profile)
    , m_random(profile.seed != 0 ? profile.seed : std::random_device{}())
{
}

void AIDriver::SetLines(std::shared_ptr<const RacingLineSet> lines)
{
    m_lines = std::move(lines);
    SelectLine();
}

void AIDriver::SetProfile(const DriverProfile& profile)
{
    if (profile.seed != 0 && profile.seed != m_profile.seed)
        m_random.seed(profile.seed);
    m_profile = profile;
    SelectLine();
}

bool AIDriver::QueueMistake(DriverMistake mistake, float severity)
{
    if (m_mistake.begun)
        return false; // the one under way finishes first
    m_mistake = {};
    m_mistake.kind = mistake;
    m_mistake.severity = std::clamp(severity, 0.0f, 1.0f);
    m_mistakeSpeeds.clear();
    m_state.mistake = mistake;
    m_state.mistakeCorner = 0;
    return true;
}

void AIDriver::FinishMistake()
{
    m_mistake = {};
    m_mistakeSpeeds.clear();
    m_state.mistake = DriverMistake::None;
    m_state.mistakeCorner = 0;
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

    // The line's curvature in the road plane (+ = right), over the car's length (+-2 stations).
    const TrackPath& main = m_track->Main();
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
    PlanLap();
}

void AIDriver::PlanLap()
{
    const size_t corners = m_track->Corners().size();
    m_cornerGrip.assign(corners, 1.0f);
    m_cornerBraking.assign(corners, 1.0f);
    if (m_profile.consistency < 1.0f)
    {
        const float sigma = k_variation * (1.0f - m_profile.consistency);
        std::normal_distribution<float> normal(0.0f, 1.0f);
        for (size_t i = 0; i < corners; ++i)
        {
            m_cornerGrip[i] = 1.0f - (std::min)(sigma * fabsf(normal(m_random)), 4.0f * sigma);
            m_cornerBraking[i] = 1.0f - (std::min)(sigma * fabsf(normal(m_random)), 4.0f * sigma);
        }
    }
    if (!m_line)
        return;
    if (m_lines->envelope.Valid())
        ComputeSpeedProfile(m_track->Main(), m_line->lateral, m_lines->envelope, &m_speeds, nullptr, Scales());
    else
        m_speeds = m_line->speed;
    // A mistake waiting for its corner is planned on these speeds.
    if (!m_mistake.begun && m_mistake.corner)
    {
        m_mistake.corner = nullptr;
        m_mistakeSpeeds.clear();
        m_state.mistakeCorner = 0;
    }
}

SpeedProfileScale AIDriver::Scales() const
{
    SpeedProfileScale scale;
    scale.grip = m_profile.grip;
    scale.braking = m_profile.braking;
    const TrackPath& main = m_track->Main();
    const auto& corners = m_track->Corners();
    if (corners.empty())
        return scale;
    scale.stationGrip.assign(main.Stations().size(), 1.0f);
    scale.stationBraking.assign(main.Stations().size(), 1.0f);
    for (size_t i = 0; i < corners.size(); ++i)
    {
        const TrackCorner& c = corners[i];
        const float grip = m_profile.corners.For(c) * m_cornerGrip[i];
        if (grip != 1.0f)
            ApplyOver(main, scale.stationGrip, c.start, c.end, k_cornerRamp, grip);
        if (m_cornerBraking[i] != 1.0f)
        {
            // Over its braking zone: back to the previous corner's apex, at most k_brakingReach.
            const TrackCorner& previous = corners[(i + corners.size() - 1) % corners.size()];
            const float reach = (std::min)(k_brakingReach, main.Wrap(c.start - previous.apex));
            ApplyOver(main, scale.stationBraking, c.start - reach, c.apex, 0.0f, m_cornerBraking[i]);
        }
    }
    return scale;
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

float AIDriver::TargetSpeed(float s) const
{
    if (!m_mistakeSpeeds.empty() && InWindow(s))
        return StationValue(m_mistakeSpeeds, s);
    return StationValue(m_speeds, s);
}

float AIDriver::Ahead(float from, float to) const
{
    return m_track->Main().Wrap(to - from);
}

bool AIDriver::InWindow(float s) const
{
    return m_mistake.corner && Ahead(m_mistake.from, s) <= Ahead(m_mistake.from, m_mistake.to);
}

float AIDriver::BrakePoint(const TrackCorner& corner, float* drop, float* slowestS) const
{
    const TrackPath& main = m_track->Main();
    const auto& st = main.Stations();
    const int count = static_cast<int>(st.size());
    const float span = Ahead(corner.start, corner.end);
    int slowest = (main.SegmentAt(main.Wrap(corner.start)) + 1) % count; // the first station inside
    for (int n = 0, i = slowest; n < count && Ahead(corner.start, st[i].s) <= span; ++n, i = (i + 1) % count)
        if (m_speeds[i] < m_speeds[slowest])
            slowest = i;
    // Still slowing past the corner's end: its braking zone belongs to the next corner.
    if (m_speeds[(slowest + 1) % count] < m_speeds[slowest] - 0.01f)
    {
        *drop = 0.0f;
        *slowestS = st[slowest].s;
        return st[slowest].s;
    }
    // Back across the corner's flat minimum, then up the braking zone to its top.
    int i = slowest;
    bool climbing = false;
    for (int n = 0; n < count / 2; ++n)
    {
        const int j = (i + count - 1) % count;
        if (m_speeds[j] > m_speeds[i] + 0.01f)
            climbing = true;
        else if (climbing || m_speeds[j] < m_speeds[i] - 0.01f)
            break;
        i = j;
    }
    *drop = m_speeds[i] - m_speeds[slowest];
    *slowestS = st[slowest].s;
    return st[i].s;
}

void AIDriver::RollMistake(float s)
{
    const auto& corners = m_track->Corners();
    if (m_profile.mistakeRate <= 0.0f || corners.empty() || m_mistake.kind != DriverMistake::None)
        return;
    const TrackCorner* next = m_track->NextCorner(s);
    if (!next || next->number == m_rolledCorner)
        return;
    m_rolledCorner = next->number;
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    if (uniform(m_random) >= (std::min)(m_profile.mistakeRate / static_cast<float>(corners.size()), 1.0f))
        return;
    std::vector<DriverMistake> kinds;
    for (int i = 1; i < static_cast<int>(DriverMistake::Count); ++i)
        if (m_profile.mistakes[static_cast<size_t>(i)])
            kinds.push_back(static_cast<DriverMistake>(i));
    if (kinds.empty())
        return;
    const DriverMistake kind = kinds[std::min<size_t>(static_cast<size_t>(uniform(m_random) * kinds.size()), kinds.size() - 1)];
    QueueMistake(kind, 0.2f + 0.8f * uniform(m_random));
}

void AIDriver::ArmMistake(float s)
{
    const TrackPath& main = m_track->Main();
    const auto& corners = m_track->Corners();
    const bool speeds = m_mistake.kind != DriverMistake::Spin;
    if (corners.empty() || (speeds && !m_lines->envelope.Valid()))
    {
        FinishMistake(); // nowhere to make it
        return;
    }
    // The nearest corner whose whole window is still ahead.
    const TrackCorner* corner = nullptr;
    float from = 0.0f, to = 0.0f, brakePoint = 0.0f, slowest = 0.0f, nearest = main.Length();
    for (const TrackCorner& c : corners)
    {
        float cornerFrom = c.start - 5.0f, cornerTo = c.apex + 10.0f, cornerBrake = c.start, cornerSlowest = c.apex;
        if (m_mistake.kind != DriverMistake::Spin)
        {
            // Only where the car brakes for the corner: elsewhere its speed is
            // the engine's, and neither mistake would change it.
            float drop = 0.0f;
            cornerBrake = BrakePoint(c, &drop, &cornerSlowest);
            if (drop < (m_mistake.kind == DriverMistake::LateBrake ? k_lateBrakeDrop : k_wideDrop))
                continue;
            const bool late = m_mistake.kind == DriverMistake::LateBrake;
            cornerFrom = cornerBrake - (late ? 30.0f : k_wideRamp + 10.0f);
            cornerTo = late ? cornerSlowest /* until the speeds meet again (below) */ : c.end + k_wideRamp;
        }
        const float ahead = Ahead(s, cornerFrom);
        if (ahead < 5.0f || ahead > Ahead(s, cornerTo) || ahead >= nearest)
            continue;
        corner = &c;
        from = cornerFrom;
        to = cornerTo;
        brakePoint = cornerBrake;
        slowest = cornerSlowest;
        nearest = ahead;
    }
    if (!corner)
    {
        FinishMistake(); // no corner on the track suits it
        return;
    }

    const TrackCorner& c = *corner;
    const float severity = m_mistake.severity;
    if (m_mistake.kind == DriverMistake::LateBrake)
    {
        // Braking points planned for far more braking than the car has: it
        // brakes late, then as hard as it can, and arrives too fast.
        SpeedProfileScale scale = Scales();
        if (scale.stationBraking.empty())
        {
            scale.stationGrip.assign(main.Stations().size(), 1.0f);
            scale.stationBraking.assign(main.Stations().size(), 1.0f);
        }
        ApplyOver(main, scale.stationBraking, brakePoint - 10.0f, slowest, 10.0f, 1.2f + 0.8f * severity);
        ComputeSpeedProfile(main, m_line->lateral, m_lines->envelope, &m_mistakeSpeeds, nullptr, scale);
        // The window closes where these speeds meet the driver's own again.
        const auto& st = main.Stations();
        const int count = static_cast<int>(st.size());
        int i = main.SegmentAt(main.Wrap(slowest));
        for (int n = 0; n < 200 && fabsf(m_mistakeSpeeds[i] - m_speeds[i]) > 0.3f; ++n)
            i = (i + 1) % count;
        to = st[i].s;
    }
    else if (m_mistake.kind == DriverMistake::Wide)
    {
        // Carries too much speed in: the speeds raised from its braking point
        // through the corner, fading out after its exit.
        m_mistakeSpeeds = m_speeds;
        ApplyOver(main, m_mistakeSpeeds, brakePoint, c.end, k_wideRamp, 1.06f + 0.12f * severity);
    }
    m_mistake.corner = &c;
    m_mistake.from = main.Wrap(from);
    m_mistake.to = main.Wrap(to);
    m_state.mistakeCorner = c.number;
}

bool AIDriver::UpdateLap(float s, float dt)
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
        return true;
    }
    return false;
}

void AIDriver::SetPedals(float throttle, float brake, float dt, VehicleInput& input)
{
    const float throttleUp = m_profile.ThrottleRate() * dt;
    const float brakeUp = m_profile.BrakeRate() * dt;
    m_throttle = std::clamp(m_throttle + std::clamp(throttle - m_throttle, -2.0f * throttleUp, throttleUp), 0.0f, 1.0f);
    m_brake = std::clamp(m_brake + std::clamp(brake - m_brake, -2.0f * brakeUp, brakeUp), 0.0f, 1.0f);
    input.throttle = m_throttle;
    input.brake = m_brake;
    input.handbrake = 0.0f;
}

void AIDriver::Recover(Vehicle& vehicle, float dt, float s, float lateral, float headingError, float bearing,
                       float forwardSpeed, float maxSteer, VehicleInput& input)
{
    m_recoveryTime += dt;
    const int gear = vehicle.GetTelemetry().gear;
    const float maxChange = m_profile.SteerRate() * dt;
    const auto steerToward = [&](float target) {
        m_steer = std::clamp(m_steer + std::clamp(target - m_steer, -maxChange, maxChange), -1.0f, 1.0f);
        input.steer = m_steer;
    };
    const auto enter = [&](DriverRecovery phase) {
        m_state.recovery = phase;
        m_recoveryTime = 0.0f;
        m_recoveryThrottle = 0.15f;
        m_blockedTime = 0.0f;
    };
    // Metres the car can move along its heading (forward or backward) before
    // its nose or tail reaches the drivable edge or a wall.
    const auto room = [&](float direction) {
        const TrackStation st = m_track->Main().Sample(s);
        const float sideways = direction * sinf(headingError); // + = toward the right edge
        if (fabsf(sideways) < 0.2f)
            return 1.0e4f;
        const TrackSide& side = st.Side(sideways > 0.0f ? TrackSideIndex::Right : TrackSideIndex::Left);
        const float edge = (std::min)(side.drivable, side.wall);
        const float out = sideways > 0.0f ? lateral : -lateral;
        return (edge - out) / fabsf(sideways) - k_halfLength;
    };
    const auto drive = [&](float speed, float wanted) {
        // speed: along the direction of travel (> 0). The throttle creeps up
        // while the car is slower than wanted (grass, a slope) and backs off above.
        const float error = wanted - speed;
        if (error < -2.0f)
        {
            m_recoveryThrottle = 0.15f;
            SetPedals(0.0f, 0.5f, dt, input);
        }
        else
        {
            m_recoveryThrottle = std::clamp(m_recoveryThrottle + (error > 0.5f ? 0.3f : -0.6f) * dt, 0.15f, 0.8f);
            SetPedals(m_recoveryThrottle, 0.0f, dt, input);
        }
        m_blockedTime = speed < 0.3f && m_throttle > 0.2f ? m_blockedTime + dt : 0.0f;
    };
    const auto stopFor = [&](int wanted) {
        // Change gear at a standstill; true once in it.
        if (gear == wanted)
            return true;
        steerToward(m_steer);
        SetPedals(0.0f, 1.0f, dt, input);
        if (fabsf(forwardSpeed) < 0.5f)
            vehicle.SelectGear(wanted);
        return false;
    };

    switch (m_state.recovery)
    {
    case DriverRecovery::Stopping:
        // Both feet in until the car has stopped sliding.
        steerToward(0.0f);
        SetPedals(0.0f, 1.0f, dt, input);
        if (fabsf(forwardSpeed) < 2.0f && m_recoveryTime > 0.3f)
            enter(DriverRecovery::Forward);
        break;
    case DriverRecovery::Forward:
        if (!stopFor(gear >= 1 ? gear : 1))
            break;
        if (forwardSpeed < -0.2f)
        {
            // Still rolling back (with the lock on, that turns the nose the wrong way): stop first.
            steerToward(m_steer);
            SetPedals(0.0f, 1.0f, dt, input);
            break;
        }
        steerToward(std::clamp(2.0f * bearing / maxSteer, -1.0f, 1.0f));
        drive(forwardSpeed, fabsf(bearing) > 0.5f ? 0.5f * k_recoverySpeed : k_recoverySpeed);
        if (fabsf(bearing) < 0.2f && fabsf(headingError) < k_recoveredHeading && forwardSpeed > 2.0f)
        {
            m_state.status = DriverStatus::Driving;
            m_yawIntegral = 0.0f;
            m_speedIntegral = 0.0f;
            m_blockedTime = 0.0f;
        }
        else if (m_blockedTime > 1.5f || (fabsf(bearing) > 0.5f && room(1.0f) < 1.0f && m_recoveryTime > 0.5f))
            enter(DriverRecovery::Reverse);
        break;
    case DriverRecovery::Reverse:
        if (!stopFor(-1))
            break;
        if (forwardSpeed > 0.5f)
        {
            steerToward(m_steer);
            SetPedals(0.0f, 1.0f, dt, input);
            break;
        }
        // Backing up with opposite lock swings the nose toward the aim.
        steerToward(bearing > 0.0f ? -1.0f : 1.0f);
        drive(-forwardSpeed, k_reverseSpeed);
        if (m_recoveryTime > k_reverseTime || fabsf(bearing) < 0.4f || m_blockedTime > 1.0f ||
            (room(-1.0f) < 0.5f && m_recoveryTime > 0.5f))
            enter(DriverRecovery::Forward);
        break;
    }
}

void AIDriver::Drive(Vehicle& vehicle, const PhysicsWorld& world, float dt, VehicleInput& input)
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
    if (UpdateLap(p.s, dt) && m_profile.consistency < 1.0f)
        PlanLap();
    m_state.s = p.s;
    m_state.lateral = p.lateral;
    m_located = true;

    const auto hold = [&]() {
        m_throttle = 0.0f;
        m_brake = 1.0f;
        input = { 0.0f, 1.0f, m_steer, 0.0f };
    };
    if (m_state.status == DriverStatus::Stuck)
    {
        hold();
        return;
    }
    if (!m_line)
    {
        m_state.status = DriverStatus::Waiting;
        hold();
        return;
    }
    if (m_state.status == DriverStatus::Waiting)
        m_state.status = DriverStatus::Driving;

    const float speed3 = XMVectorGetX(XMVector3Length(velocity));
    // Stuck: not k_stuckDistance from where it was k_stuckTime ago.
    m_stillTime += dt;
    if (XMVectorGetX(XMVector3Length(Load(body.position) - Load(m_stillFrom))) > k_stuckDistance)
    {
        m_stillFrom = body.position;
        m_stillTime = 0.0f;
    }
    m_upsetTime = XMVectorGetY(up) < 0.3f ? m_upsetTime + dt : 0.0f;
    if (m_stillTime > k_stuckTime || m_upsetTime > k_upsetTime)
    {
        m_state.status = DriverStatus::Stuck;
        FinishMistake();
        hold();
        return;
    }

    const VehicleDesc& desc = vehicle.GetDesc();
    const float maxSteer = XMConvertToRadians((std::max)(desc.front.maxSteerAngleDeg, 1.0f));
    const float lineLateral = m_line->LateralAt(main, p.s);
    m_state.lineError = p.lateral - lineLateral;

    // --- Spins and turning round ------------------------------------------------
    const TrackStation here = main.Sample(p.s);
    const float headingError = atan2f(Dot(forward, Load(here.right)), Dot(forward, Load(here.forward))); // + = nose right
    const float bodySlip = speed3 > 1.0f ? atan2f(lateralSpeed, forwardSpeed) : 0.0f;
    if (m_state.status == DriverStatus::Driving)
    {
        DriverRecovery phase = DriverRecovery::Stopping;
        bool recover = true;
        if (speed3 > k_spinSpeed && fabsf(bodySlip) > k_spinSlip)
            phase = DriverRecovery::Stopping;
        else if (speed3 < k_turnRoundSpeed && fabsf(headingError) > k_turnRoundHeading)
            phase = DriverRecovery::Forward;
        else if (m_blockedTime > k_blockedTime)
            phase = DriverRecovery::Reverse;
        else
            recover = false;
        if (recover)
        {
            m_state.status = DriverStatus::Recovering;
            m_state.recovery = phase;
            m_recoveryTime = 0.0f;
            m_blockedTime = 0.0f;
            if (m_mistake.begun)
                FinishMistake();
        }
    }
    if (m_state.status == DriverStatus::Recovering)
    {
        const float aimS = p.s + k_recoveryAim;
        const XMVECTOR toAim = Load(main.Point(aimS, m_line->LateralAt(main, aimS))) - Load(body.position);
        const float bearing = atan2f(Dot(toAim, right), Dot(toAim, forward));
        m_state.targetSpeed = 0.0f;
        Recover(vehicle, dt, p.s, p.lateral, headingError, bearing, forwardSpeed, maxSteer, input);
        return;
    }
    if (vehicle.GetTelemetry().gear < 1)
        vehicle.SelectGear(1);

    // --- Mistakes ----------------------------------------------------------------
    RollMistake(p.s);
    if (m_mistake.kind != DriverMistake::None && !m_mistake.corner)
        ArmMistake(p.s);
    bool spinning = false, committed = false;
    const VehicleEnvelope& envelope = m_lines->envelope;
    const VehicleTelemetry& telemetry = vehicle.GetTelemetry();
    if (m_mistake.corner)
    {
        const TrackCorner& corner = *m_mistake.corner;
        const bool inside = InWindow(p.s);
        const bool left = m_mistake.reached && !inside;
        m_mistake.reached = m_mistake.reached || inside;
        if (m_mistake.kind == DriverMistake::Spin)
        {
            // How long the driver leaves the slide uncaught: a moment at 0, a spin from about 0.5.
            const float duration = k_snapTime + 0.6f + 0.6f * m_mistake.severity;
            if (inside && !m_mistake.begun)
            {
                // Mid-corner: loaded up, or halfway to the apex.
                const float lateralLimit = envelope.Valid() ? envelope.Lateral((std::max)(forwardSpeed, 0.0f)) : 10.0f;
                if (fabsf(telemetry.acceleration.x) > 0.5f * lateralLimit ||
                    Ahead(corner.start, p.s) > 0.5f * Ahead(corner.start, corner.apex))
                {
                    m_mistake.begun = true;
                    m_mistake.steer = std::clamp(m_steer + (corner.direction > 0 ? 0.5f : -0.5f), -1.0f, 1.0f);
                    ++m_state.mistakes;
                }
            }
            if (m_mistake.begun)
            {
                m_mistake.timer += dt;
                spinning = m_mistake.timer < duration;
            }
            if ((m_mistake.begun && !spinning) || (left && !m_mistake.begun))
                FinishMistake(); // done, or went through without the chance
        }
        else if (inside && !m_mistake.begun)
        {
            m_mistake.begun = true;
            ++m_state.mistakes;
        }
        else if (left)
            FinishMistake();
        committed = m_mistake.kind == DriverMistake::Wide && m_mistake.begun;
    }

    // --- Steering --------------------------------------------------------------
    const float wheelbase = fabsf(0.5f * (desc.wheels[VehicleDesc::FrontLeft].center.z + desc.wheels[VehicleDesc::FrontRight].center.z) -
                                  0.5f * (desc.wheels[VehicleDesc::RearLeft].center.z + desc.wheels[VehicleDesc::RearRight].center.z));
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
        float wheelHigh = -maxSteer, wheelLow = maxSteer;
        for (const WheelTelemetry* wheel : { &fl, &fr })
        {
            const float peak = asinf((std::min)(vehicle.GetTire(VehicleDesc::FrontLeft).PeakLateralSlip(wheel->load, forwardSpeed), 0.95f));
            wheelHigh = (std::max)(wheelHigh, current + wheel->slipAngle + peak);
            wheelLow = (std::min)(wheelLow, current + wheel->slipAngle - peak);
        }
        low = (std::max)(low, wheelLow);
        high = (std::min)(high, wheelHigh);
        if (low > high)
            low = high = std::clamp(current, -maxSteer, maxSteer);
    }
    float steerTarget = std::clamp(wanted, low, high) / maxSteer;
    // Understeer: the front tires are at their peak, the car still needs more
    // curvature and it runs wide of the line. Lift toward the speed at which its
    // present cornering follows the line's curve, fully once 1 m wide (not when
    // overcooking a corner on purpose: that driver keeps committed).
    float understeerSpeed = 1.0e4f, understeer = 0.0f;
    const float lineCurvature = LineCurvature(p.s);
    if (!committed && ((wanted > high && curvature > 0.0f) || (wanted < low && curvature < 0.0f)) &&
        lineCurvature * curvature > 0.0f)
    {
        const float wide = curvature > 0.0f ? -m_state.lineError : m_state.lineError;
        understeer = std::clamp((wide - k_wideStart) / (k_wideFull - k_wideStart), 0.0f, 1.0f);
        understeerSpeed = sqrtf(fabsf(yawRate * forwardSpeed) / (std::max)(fabsf(lineCurvature), 1e-4f));
    }
    float steerRate = m_profile.SteerRate();
    if (spinning)
    {
        // A snap of the wheel: unwinds the lock past straight, then throws more
        // lock than before back on. The pendulum swings the rear out and the
        // driver does not catch it.
        const float into = m_mistake.corner->direction > 0 ? 1.0f : -1.0f;
        steerTarget = m_mistake.timer < k_snapTime ? -0.2f * into : m_mistake.steer;
        steerRate *= 4.0f;
    }
    // Integrate the yaw error unless the clamp is holding the steering against it.
    else if (!(wanted > high && yawError > 0.0f) && !(wanted < low && yawError < 0.0f))
        m_yawIntegral = std::clamp(m_yawIntegral + k_yawIntegralGain * yawError * dt, -k_yawIntegralLimit,
                                   k_yawIntegralLimit);
    const float maxChange = steerRate * dt;
    m_steer = std::clamp(m_steer + std::clamp(steerTarget - m_steer, -maxChange, maxChange), -1.0f, 1.0f);
    input.steer = m_steer;

    // --- Pedals ----------------------------------------------------------------
    if (spinning)
    {
        // Off the throttle and on the brake through it: the rear goes light.
        SetPedals(0.0f, 0.5f, dt, input);
        m_state.targetSpeed = 0.0f;
        return;
    }
    // Act ahead by half the time the brake pedal takes to go down.
    const float lead = p.s + (std::max)(forwardSpeed, 0.0f) * (k_pedalLead + 0.5f / m_profile.BrakeRate());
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
    SetPedals(throttle, brake, dt, input);
    // Pushing against something (a wall, another car) without moving.
    m_blockedTime = m_throttle > 0.5f && forwardSpeed < 0.5f ? m_blockedTime + dt : 0.0f;
}

} // namespace SE
