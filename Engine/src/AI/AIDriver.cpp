#include "Engine/AI/AIDriver.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include "Engine/AI/RacingLine.h"
#include "Engine/AI/TrackNav.h"
#include "Engine/AI/Traffic.h"
#include "Engine/Physics/PhysicsWorld.h"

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
constexpr float k_wideRamp = 30.0f;        // m an overcooked corner's extra speed fades in and out over
constexpr float k_reactionMin = 0.12f;     // s human perception delay before catching a surprise slide (low severity)
constexpr float k_reactionMax = 0.34f;     // s human perception delay at full severity
constexpr float k_slideDetectSlip = 0.06f; // rad body slip where a driver starts perceiving a slide
constexpr float k_wallClearance = 1.6f;    // m margin kept from walls for line-bias mistakes (MissedApex / OffLine)
constexpr float k_blockedTime = 2.0f;      // s pushing against something without moving before backing off
constexpr float k_halfLength = 2.4f;       // m from the car's centre to its nose or tail (with a margin)
constexpr float k_recoveryAim = 15.0f;     // m ahead along the track the car turns toward

constexpr float k_trafficMargin = 0.5f;    // m kept sideways from another car's footprint
constexpr float k_trafficTime = 3.0f;      // s ahead (at the closing speed) a car ahead is planned around
constexpr float k_trafficReach = 30.0f;    // m ahead looked at, at least (else speed x k_trafficTime)
constexpr float k_obstacleShare = 0.7f;    // a car slower than this share of the driver's planned and actual speed is passed
constexpr float k_obstacleStopped = 3.0f;  // m/s: a car slower than this is passed whatever the driver's own speed
constexpr float k_obstacleHeading = 0.5f;  // rad off the track's direction: a car turned this far is passed
constexpr float k_minGap = 2.0f;           // m of clear road kept to the car ahead, standing
constexpr float k_timeGap = 0.3f;          // s of clear road kept to the car ahead, on top
constexpr float k_followBraking = 0.7f;    // share of the car's braking a following driver plans with
constexpr float k_followReaction = 0.3f;   // s before the driver answers the car ahead's braking
constexpr float k_insideGapRate = 2.0f;    // 1/s the speed cap drops below the car ahead's per m inside the gap
constexpr float k_squeezeLift = 0.97f;     // share of its speed a squeezed driver lifts to
constexpr float k_yieldTime = 4.0f;        // s: an off-track recovering car waits for cars arriving within it
constexpr float k_recoveryCarWidth = 1.3f; // m: half width a recovering car keeps clear of other cars across its path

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

const char* DriverTrafficName(DriverTraffic traffic)
{
    switch (traffic)
    {
    case DriverTraffic::Clear: return "clear";
    case DriverTraffic::Following: return "following";
    case DriverTraffic::Passing: return "passing";
    case DriverTraffic::Alongside: return "alongside";
    case DriverTraffic::Yielding: return "yielding";
    }
    return "clear";
}

const char* DriverMistakeName(DriverMistake mistake)
{
    switch (mistake)
    {
    case DriverMistake::EarlyBrake:     return "early_brake";
    case DriverMistake::MissedApex:     return "missed_apex";
    case DriverMistake::HesitantExit:   return "hesitant_exit";
    case DriverMistake::LateBrake:      return "late_brake";
    case DriverMistake::Wide:           return "wide";
    case DriverMistake::OverTrailBrake: return "over_trail_brake";
    case DriverMistake::LiftOff:        return "lift_off";
    case DriverMistake::PowerOversteer: return "power_oversteer";
    case DriverMistake::OffLine:        return "off_line";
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

bool AIDriver::QueueMistake(DriverMistake mistake, float severity, int corner)
{
    if (m_mistake.begun)
        return false; // the one under way finishes first
    m_mistake = {};
    m_mistake.kind = mistake;
    m_mistake.severity = std::clamp(severity, 0.0f, 1.0f);
    m_mistake.requestedCorner = corner > 0 ? corner : 0;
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
    int slowest = (main.SegmentAt(main.Wrap(corner.start)) + 1) % count; // first station inside
    for (int n = 0, i = slowest; n < count && Ahead(corner.start, st[i].s) <= span; ++n, i = (i + 1) % count)
        if (m_speeds[i] < m_speeds[slowest])
            slowest = i;
    // Walk back up to k_brakingReach metres for the highest approach speed
    // before `slowest`, allowing small flat spots over crests/hills without
    // aborting early (stops once speed drops meaningfully below the peak seen).
    int peak = slowest;
    float walked = 0.0f;
    for (int n = 0, i = slowest; n < count / 2 && walked < k_brakingReach; ++n)
    {
        const int j = (i + count - 1) % count;
        walked += Ahead(st[j].s, st[i].s);
        if (m_speeds[j] > m_speeds[peak] + 0.05f)
            peak = j;
        else if (peak != slowest && m_speeds[j] < m_speeds[peak] - 1.5f)
            break;
        i = j;
    }
    *drop = m_speeds[peak] - m_speeds[slowest];
    *slowestS = st[slowest].s;
    return *drop > 1.0f ? st[peak].s : main.Wrap(corner.start - 40.0f);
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
    const bool needsEnvelope = m_mistake.kind == DriverMistake::EarlyBrake ||
                               m_mistake.kind == DriverMistake::LateBrake ||
                               m_mistake.kind == DriverMistake::Wide ||
                               m_mistake.kind == DriverMistake::OverTrailBrake ||
                               m_mistake.kind == DriverMistake::LiftOff;
    if (corners.empty() || (needsEnvelope && !m_lines->envelope.Valid()))
    {
        FinishMistake();
        return;
    }

    // Arm on the requested corner number, or the next upcoming corner whose
    // action point is still ahead.
    const TrackCorner* corner = nullptr;
    if (m_mistake.requestedCorner > 0)
    {
        for (const TrackCorner& c : corners)
            if (c.number == m_mistake.requestedCorner)
            {
                corner = &c;
                break;
            }
    }
    else
    {
        const bool exitMistake = m_mistake.kind == DriverMistake::PowerOversteer ||
                                 m_mistake.kind == DriverMistake::HesitantExit;
        float nearest = main.Length();
        for (const TrackCorner& c : corners)
        {
            const float anchor = exitMistake ? c.apex : c.start;
            const float ahead = Ahead(s, anchor);
            if (ahead < 12.0f || ahead >= nearest)
                continue;
            corner = &c;
            nearest = ahead;
        }
        if (!corner)
            corner = &corners.front();
    }
    if (!corner)
    {
        FinishMistake();
        return;
    }

    const TrackCorner& c = *corner;
    const float severity = m_mistake.severity;
    float drop = 0.0f, slowest = c.apex;
    const float brakePoint = BrakePoint(c, &drop, &slowest);

    float from = c.start - 15.0f;
    float to = c.end + 15.0f;

    if (m_mistake.kind == DriverMistake::EarlyBrake)
    {
        // Brakes earlier and carries slightly less minimum speed — clean time loss.
        SpeedProfileScale scale = Scales();
        if (scale.stationBraking.empty())
        {
            scale.stationGrip.assign(main.Stations().size(), 1.0f);
            scale.stationBraking.assign(main.Stations().size(), 1.0f);
        }
        const float brakeShare = 0.86f - 0.28f * severity; // 0.86 .. 0.58
        const float apexShare = 0.96f - 0.08f * severity;  // 0.96 .. 0.88
        ApplyOver(main, scale.stationBraking, brakePoint - 50.0f, slowest, 15.0f, brakeShare);
        ApplyOver(main, scale.stationGrip, c.start, c.end, 20.0f, apexShare);
        ComputeSpeedProfile(main, m_line->lateral, m_lines->envelope, &m_mistakeSpeeds, nullptr, scale);
        from = brakePoint - 65.0f;
        to = c.end + 25.0f;
    }
    else if (m_mistake.kind == DriverMistake::MissedApex)
    {
        // Drifts outward away from the inside apex by 0.8..2.8 m, clamped safely
        // inside the track/wall so it costs time without putting the car in a barrier.
        const TrackStation apexSt = main.Sample(c.apex);
        const float outSign = c.direction > 0 ? -1.0f : 1.0f;
        const TrackSide& outside = apexSt.Side(outSign > 0.0f ? TrackSideIndex::Right : TrackSideIndex::Left);
        const float lineLat = m_line->LateralAt(main, c.apex);
        const float safeEdge = (std::min)(outside.legal - 0.4f, outside.wall - k_wallClearance);
        const float maxOut = (std::max)(safeEdge - outSign * lineLat, 0.5f);
        const float wantedOut = (std::min)(0.8f + 2.0f * severity, maxOut);
        m_mistake.lateralBias = outSign * wantedOut;
        from = c.start - 20.0f;
        to = c.end + 20.0f;
    }
    else if (m_mistake.kind == DriverMistake::HesitantExit)
    {
        // Brief coasting gap + cautious throttle ramp as the driver gets back on power.
        from = c.apex - 12.0f;
        to = c.end + 60.0f;
    }
    else if (m_mistake.kind == DriverMistake::LateBrake)
    {
        // Arrives hot: on braking corners plans braking too aggressively
        // (1.28..1.80x); on flowing corners raises entry speed.
        if (drop >= 5.0f)
        {
            SpeedProfileScale scale = Scales();
            if (scale.stationBraking.empty())
            {
                scale.stationGrip.assign(main.Stations().size(), 1.0f);
                scale.stationBraking.assign(main.Stations().size(), 1.0f);
            }
            ApplyOver(main, scale.stationBraking, brakePoint - 10.0f, slowest, 10.0f, 1.28f + 0.52f * severity);
            ComputeSpeedProfile(main, m_line->lateral, m_lines->envelope, &m_mistakeSpeeds, nullptr, scale);
            const auto& st = main.Stations();
            const int count = static_cast<int>(st.size());
            int i = main.SegmentAt(main.Wrap(slowest));
            for (int n = 0; n < 200 && fabsf(m_mistakeSpeeds[i] - m_speeds[i]) > 0.3f; ++n)
                i = (i + 1) % count;
            from = brakePoint - 25.0f;
            to = st[i].s;
        }
        else
        {
            m_mistakeSpeeds = m_speeds;
            ApplyOver(main, m_mistakeSpeeds, c.start - 35.0f, c.apex + 10.0f, 20.0f, 1.025f + 0.055f * severity);
            from = c.start - 55.0f;
            to = c.end + 15.0f;
        }
    }
    else if (m_mistake.kind == DriverMistake::Wide)
    {
        // Carries too much speed through the corner without lifting.
        m_mistakeSpeeds = m_speeds;
        ApplyOver(main, m_mistakeSpeeds, drop >= 4.0f ? brakePoint : c.start - 25.0f, c.end,
                  k_wideRamp, 1.025f + 0.060f * severity);
        from = (drop >= 4.0f ? brakePoint : c.start - 25.0f) - (k_wideRamp + 5.0f);
        to = c.end + k_wideRamp;
    }
    else if (m_mistake.kind == DriverMistake::OverTrailBrake)
    {
        // Enters normally, then drags brake too deep into the apex.
        from = c.start - 15.0f;
        to = c.apex + 30.0f;
    }
    else if (m_mistake.kind == DriverMistake::LiftOff)
    {
        // Slight hot entry so tires are loaded when the startled throttle lift hits.
        m_mistakeSpeeds = m_speeds;
        ApplyOver(main, m_mistakeSpeeds, c.start - 15.0f, c.end, 20.0f, 1.015f + 0.045f * severity);
        from = c.start - 25.0f;
        to = c.end + 15.0f;
    }
    else if (m_mistake.kind == DriverMistake::PowerOversteer)
    {
        from = c.apex - 15.0f;
        to = c.end + 25.0f;
    }
    else if (m_mistake.kind == DriverMistake::OffLine)
    {
        // Clips the inside kerb at apex OR dips outside wheels onto the exit
        // grass/verge, always keeping k_wallClearance from any barrier.
        const TrackStation apexSt = main.Sample(c.apex);
        const TrackStation endSt = main.Sample(c.end);
        const float insideSign = c.direction > 0 ? 1.0f : -1.0f;
        const TrackSide& inside = apexSt.Side(insideSign > 0.0f ? TrackSideIndex::Right : TrackSideIndex::Left);
        const TrackSide& outside = endSt.Side(insideSign > 0.0f ? TrackSideIndex::Left : TrackSideIndex::Right);
        if (inside.kerb.Present())
        {
            const float lineLat = m_line->LateralAt(main, c.apex);
            const float targetEdge = (std::min)(inside.legal + 0.35f + 0.55f * severity, inside.wall - k_wallClearance);
            const float delta = (std::max)(targetEdge - insideSign * lineLat, 0.4f);
            m_mistake.offLineExit = false;
            m_mistake.lateralBias = insideSign * delta;
        }
        else if (outside.drivable > outside.legal + 0.4f)
        {
            const float lineLat = m_line->LateralAt(main, c.end);
            const float outSign = -insideSign;
            const float targetEdge = (std::min)(outside.legal + 0.35f + 0.65f * severity, outside.wall - k_wallClearance);
            const float delta = (std::max)(targetEdge - outSign * lineLat, 0.5f);
            m_mistake.offLineExit = true;
            m_mistake.lateralBias = outSign * delta;
        }
        else
        {
            // Bare track without kerbs/verges: modest early-apex pinch.
            m_mistake.offLineExit = false;
            m_mistake.lateralBias = insideSign * (0.6f + 0.7f * severity);
        }
        from = c.start - 20.0f;
        to = c.end + 25.0f;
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
    const auto edgeRoom = [&](float direction) {
        const TrackStation st = m_track->Main().Sample(s);
        const float sideways = direction * sinf(headingError); // + = toward the right edge
        if (fabsf(sideways) < 0.2f)
            return 1.0e4f;
        const TrackSide& side = st.Side(sideways > 0.0f ? TrackSideIndex::Right : TrackSideIndex::Left);
        const float edge = (std::min)(side.drivable, side.wall);
        const float out = sideways > 0.0f ? lateral : -lateral;
        return (edge - out) / fabsf(sideways) - k_halfLength;
    };
    // Metres before its nose or tail reaches another car across its path.
    const auto carRoom = [&](float direction) {
        float result = 1.0e4f;
        if (!m_self || !m_traffic)
            return result;
        const float c = cosf(headingError), sn = sinf(headingError);
        for (const TrafficCar& other : m_traffic->Cars())
        {
            if (other.vehicle == m_self->vehicle)
                continue;
            const float ds = m_track->Main().Delta(s, other.s);
            const float dn = other.lateral - lateral;
            const float along = direction * (ds * c + dn * sn);
            const float across = -ds * sn + dn * c;
            const float reach = 0.25f * (other.front + other.rear + other.left + other.right); // its mean half extent
            if (along > 0.0f && fabsf(across) < k_recoveryCarWidth + reach)
                result = (std::min)(result, along - k_halfLength - reach);
        }
        return result;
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
    {
        if (!stopFor(gear >= 1 ? gear : 1))
            break;
        if (forwardSpeed < -0.2f)
        {
            // Still rolling back (with the lock on, that turns the nose the wrong way): stop first.
            steerToward(m_steer);
            SetPedals(0.0f, 1.0f, dt, input);
            break;
        }
        const float carAhead = carRoom(1.0f);
        if (carAhead < 1.0f)
        {
            // A car in the way: back away from it if there is room, else wait.
            steerToward(m_steer);
            SetPedals(0.0f, 1.0f, dt, input);
            if (carRoom(-1.0f) > 1.5f && edgeRoom(-1.0f) > 0.5f && m_recoveryTime > 0.5f)
                enter(DriverRecovery::Reverse);
            break;
        }
        steerToward(std::clamp(2.0f * bearing / maxSteer, -1.0f, 1.0f));
        drive(forwardSpeed, (std::min)(fabsf(bearing) > 0.5f ? 0.5f * k_recoverySpeed : k_recoverySpeed, carAhead));
        if (fabsf(bearing) < 0.2f && fabsf(headingError) < k_recoveredHeading && forwardSpeed > 2.0f)
        {
            m_state.status = DriverStatus::Driving;
            m_yawIntegral = 0.0f;
            m_speedIntegral = 0.0f;
            m_blockedTime = 0.0f;
        }
        else if (m_blockedTime > 1.5f || (fabsf(bearing) > 0.5f && edgeRoom(1.0f) < 1.0f && m_recoveryTime > 0.5f))
            enter(DriverRecovery::Reverse);
        break;
    }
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
            ((edgeRoom(-1.0f) < 0.5f || carRoom(-1.0f) < 1.0f) && m_recoveryTime > 0.5f))
            enter(DriverRecovery::Forward);
        break;
    }
}

bool AIDriver::TrafficApproaching(const TrafficCar& self, float seconds) const
{
    const TrackPath& main = m_track->Main();
    for (const TrafficCar& other : m_traffic->Cars())
    {
        if (other.vehicle == self.vehicle)
            continue;
        const float behind = -main.Delta(self.s, other.s) - self.rear - other.front; // clear road between
        const float closing = other.speed - (std::max)(self.speed, 0.0f);
        if (behind > -1.0f && closing > 1.0f && behind < closing * seconds)
            return true;
    }
    return false;
}

AIDriver::TrafficPlan AIDriver::PlanTraffic(const TrafficCar& self, float aimS, float desiredLateral,
                                            float lookahead, float forwardSpeed)
{
    TrafficPlan plan;
    plan.lateral = desiredLateral;
    m_state.traffic = DriverTraffic::Clear;
    m_state.gap = -1.0f;
    const TrackPath& main = m_track->Main();
    const float v = (std::max)(self.speed, 0.0f);
    const float reach = (std::max)(k_trafficReach, v * k_trafficTime);

    // The lateral range the car's centre may use at the aim point, narrowed by
    // the cars overlapping it (each keeps to its own side) and the car being
    // passed (the chosen side).
    float lo = StationValue(m_lines->lower, aimS);
    float hi = StationValue(m_lines->upper, aimS);
    lo = (std::min)(lo, desiredLateral);
    hi = (std::max)(hi, desiredLateral);
    struct Ahead
    {
        const TrafficCar* car;
        float gap, below, above; // clear road; the lateral band the car's centre must stay out of
    };
    Ahead ahead[16];
    int aheadCount = 0;
    bool passingSeen = false;
    for (const TrafficCar& other : m_traffic->Cars())
    {
        if (other.vehicle == self.vehicle)
            continue;
        const float d = main.Delta(self.s, other.s); // + ahead
        const float gap = d - self.front - other.rear;
        const float behind = -d - self.rear - other.front;
        if (gap > reach || behind > reach)
            continue;
        const bool alongside = gap < 0.0f && behind < 0.0f;
        if (!alongside && gap < 0.0f)
            continue; // behind: the car behind keeps clear, this one holds its line
        // s until it reaches the car ahead; alongside, until it reaches the aim
        // point (where it would be by then, if it keeps closing sideways)
        float t = lookahead / (std::max)(v, 5.0f);
        if (!alongside)
        {
            const float closing = self.speed - other.speed;
            t = closing > 0.1f ? gap / closing : 1.0e4f;
        }
        const float otherLateral = other.lateral + other.lateralSpeed * (std::min)(t, 1.0f);
        const float below = otherLateral - other.left - self.right - k_trafficMargin;
        const float above = otherLateral + other.right + self.left + k_trafficMargin;

        if (alongside)
        {
            // Beside it: stay on this side of it.
            const bool narrows = self.lateral <= otherLateral ? below < hi : above > lo;
            if (self.lateral <= otherLateral)
                hi = (std::min)(hi, below);
            else
                lo = (std::max)(lo, above);
            if (narrows)
                m_state.traffic = DriverTraffic::Alongside;
            continue;
        }

        // Much slower, stopped or turned: go round it on the side nearer the
        // line that has room within the bounds where it is.
        // (Slower than the driver itself too: at a start the car ahead is slow
        // but so is the one behind it, which follows.)
        const bool obstacle = fabsf(other.heading) > k_obstacleHeading || other.speed < k_obstacleStopped ||
                              other.speed < k_obstacleShare * (std::min)(TargetSpeed(other.s), v);
        if (obstacle && t < k_trafficTime)
        {
            const float lineThere = m_line->LateralAt(main, other.s);
            const bool inPath = lineThere > below && lineThere < above;
            if (inPath || m_passing == other.vehicle)
            {
                const bool leftRoom = below >= StationValue(m_lines->lower, other.s);
                const bool rightRoom = above <= StationValue(m_lines->upper, other.s);
                int side = 0;
                if (m_passing == other.vehicle && ((m_passSide < 0 && leftRoom) || (m_passSide > 0 && rightRoom)))
                    side = m_passSide;
                else if (leftRoom && rightRoom)
                    side = fabsf(desiredLateral - below) <= fabsf(above - desiredLateral) ? -1 : 1;
                else
                    side = leftRoom ? -1 : (rightRoom ? 1 : 0);
                if (side != 0)
                {
                    if (side < 0)
                        hi = (std::min)(hi, below);
                    else
                        lo = (std::max)(lo, above);
                    m_passing = other.vehicle;
                    m_passSide = side;
                    passingSeen = true;
                    if (m_state.traffic == DriverTraffic::Clear)
                        m_state.traffic = DriverTraffic::Passing;
                }
            }
        }
        if (aheadCount < static_cast<int>(std::size(ahead)))
            ahead[aheadCount++] = { &other, gap, below, above };
    }
    if (!passingSeen)
        m_passing = nullptr;

    bool squeezed = false;
    if (lo > hi)
    {
        // No room between the cars around it: hold its lateral (on the track)
        // and drop back.
        plan.lateral = std::clamp(self.lateral, StationValue(m_lines->lower, aimS), StationValue(m_lines->upper, aimS));
        squeezed = true;
    }
    else
        plan.lateral = std::clamp(desiredLateral, lo, hi);
    plan.steered = plan.lateral != desiredLateral;

    // Speed: behind each car ahead the path still meets (the lateral it will
    // have moved to by then, at the pursuit's pace), no faster than it can
    // brake to that car's speed in the clear road left, keeping a gap.
    const float braking = k_followBraking * (m_lines->envelope.Valid() ? m_lines->envelope.Brake(v) : 9.0f);
    for (int i = 0; i < aheadCount; ++i)
    {
        const Ahead& a = ahead[i];
        const float share = std::clamp(a.gap / (std::max)(lookahead, 1.0f), 0.0f, 1.0f);
        const float there = self.lateral + (plan.lateral - self.lateral) * share;
        // The bands carry the sideways margin; the path is only blocked where the footprints overlap.
        if (there <= a.below + k_trafficMargin || there >= a.above - k_trafficMargin)
            continue;
        const TrafficCar& other = *a.car;
        const float otherSpeed = (std::max)(other.speed + (std::min)(other.acceleration, 0.0f) * k_followReaction, 0.0f);
        const float usable = a.gap - k_minGap - k_timeGap * v;
        const float cap = (std::max)(otherSpeed + (usable > 0.0f ? sqrtf(2.0f * braking * usable) : k_insideGapRate * usable),
                                     0.0f);
        if (cap < plan.speedCap)
        {
            plan.speedCap = cap;
            plan.capAccel = std::clamp(other.acceleration, -braking, 0.0f);
            if (usable <= 0.0f)
                plan.capAccel = (std::min)(plan.capAccel + k_insideGapRate * usable, plan.capAccel);
        }
        if (m_state.gap < 0.0f || a.gap < m_state.gap)
            m_state.gap = a.gap;
        if (m_state.traffic == DriverTraffic::Clear)
            m_state.traffic = DriverTraffic::Following;
    }
    if (squeezed)
        plan.speedCap = (std::min)(plan.speedCap, k_squeezeLift * (std::max)(forwardSpeed, 0.0f));
    return plan;
}

void AIDriver::Drive(Vehicle& vehicle, const PhysicsWorld& world, float dt, VehicleInput& input)
{
    if (m_profile.tractionControl >= 0 && vehicle.GetTractionControlLevel() != m_profile.tractionControl)
        vehicle.SetTractionControlLevel(m_profile.tractionControl);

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
    const TrafficCar* self = nullptr;
    if (m_traffic)
    {
        m_traffic->Update(world, dt);
        self = m_traffic->Find(&vehicle);
    }
    m_self = self;
    m_state.traffic = DriverTraffic::Clear;
    m_state.gap = -1.0f;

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
    // Stuck: not k_stuckDistance from where it was k_stuckTime ago (waiting
    // for traffic to go by does not count).
    if (!m_yielding)
        m_stillTime += dt;
    m_yielding = false;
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
        // Off the track and cars arriving: wait for them before driving back on.
        if (self && m_state.recovery != DriverRecovery::Stopping &&
            (p.lateral < StationValue(m_lines->lower, p.s) - 0.5f || p.lateral > StationValue(m_lines->upper, p.s) + 0.5f) &&
            TrafficApproaching(*self, k_yieldTime))
        {
            m_yielding = true;
            m_state.traffic = DriverTraffic::Yielding;
            SetPedals(0.0f, 1.0f, dt, input);
            input.steer = m_steer;
            return;
        }
        Recover(vehicle, dt, p.s, p.lateral, headingError, bearing, forwardSpeed, maxSteer, input);
        return;
    }
    if (vehicle.GetTelemetry().gear < 1)
        vehicle.SelectGear(1);

    // --- Mistakes ----------------------------------------------------------------
    RollMistake(p.s);
    if (m_mistake.kind != DriverMistake::None && !m_mistake.corner)
        ArmMistake(p.s);

    bool overTrailActive = false;
    bool liftOffActive = false;
    bool powerOversteerActive = false;
    bool hesitantExitActive = false;
    bool lineBiasActive = false;
    bool bypassFrontSlipClamp = false;
    bool suppressAutoLift = false;
    bool rearMistake = false;
    float mistakeLineOffset = 0.0f;

    const VehicleEnvelope& envelope = m_lines->envelope;
    const VehicleTelemetry& telemetry = vehicle.GetTelemetry();
    if (m_mistake.corner)
    {
        const TrackCorner& corner = *m_mistake.corner;
        const bool inside = InWindow(p.s);
        const bool left = m_mistake.reached && !inside;
        m_mistake.reached = m_mistake.reached || inside;
        const float severity = m_mistake.severity;
        const float lateralLimit = envelope.Valid() ? envelope.Lateral((std::max)(forwardSpeed, 0.0f)) : 10.0f;
        const float latRatio = fabsf(telemetry.acceleration.x) / (std::max)(lateralLimit, 1.0f);
        const float cornerSpan = (std::max)(Ahead(corner.start, corner.apex), 1.0f);
        const float intoCorner = Ahead(corner.start, p.s);

        switch (m_mistake.kind)
        {
        case DriverMistake::EarlyBrake:
            if (inside && !m_mistake.begun)
            {
                m_mistake.begun = true;
                ++m_state.mistakes;
            }
            else if (left)
                FinishMistake();
            break;

        case DriverMistake::MissedApex:
            if (inside && !m_mistake.begun)
            {
                m_mistake.begun = true;
                ++m_state.mistakes;
            }
            else if (left)
                FinishMistake();
            if (m_mistake.begun)
            {
                lineBiasActive = true;
                const float totalSpan = (std::max)(Ahead(corner.start, corner.end), 1.0f);
                const float frac = std::clamp(intoCorner / totalSpan, 0.0f, 1.0f);
                // Smooth bell peaking right at the apex so the car washes wide cleanly.
                const float w = sinf(frac * k_pi);
                mistakeLineOffset = m_mistake.lateralBias * w;
            }
            break;

        case DriverMistake::HesitantExit:
        {
            const float duration = 0.85f + 1.15f * severity;
            if (inside && !m_mistake.begun)
            {
                // Trigger as the car rolls onto exit acceleration past the apex.
                const bool onExit = Ahead(corner.apex - 6.0f, p.s) < Ahead(corner.apex - 6.0f, corner.end + 55.0f) &&
                                    (m_throttle > 0.25f || Ahead(corner.apex, p.s) < Ahead(corner.apex, corner.end + 25.0f));
                if (onExit)
                {
                    m_mistake.begun = true;
                    ++m_state.mistakes;
                }
            }
            if (m_mistake.begun)
            {
                m_mistake.timer += dt;
                hesitantExitActive = m_mistake.timer < duration;
            }
            if ((m_mistake.begun && !hesitantExitActive) || (left && !m_mistake.begun))
                FinishMistake();
            break;
        }

        case DriverMistake::LateBrake:
        case DriverMistake::Wide:
            if (inside && !m_mistake.begun)
            {
                m_mistake.begun = true;
                ++m_state.mistakes;
            }
            else if (left)
                FinishMistake();
            if (m_mistake.begun)
            {
                bypassFrontSlipClamp = severity > 0.6f; // only over-turns past peak at higher severity
                suppressAutoLift = (m_mistake.kind == DriverMistake::Wide);
            }
            break;

        case DriverMistake::OverTrailBrake:
        {
            // Carries trailing brake too deep into the apex (over-slows Vmin and unloads rear).
            const float duration = 0.65f + 0.45f * severity;
            if (inside && !m_mistake.begun)
            {
                const bool midEntry = intoCorner < Ahead(corner.start, corner.end) &&
                                      (latRatio > 0.55f || intoCorner > 0.40f * cornerSpan);
                if (midEntry)
                {
                    m_mistake.begun = true;
                    m_mistake.holdSteer = m_steer;
                    ++m_state.mistakes;
                }
            }
            if (m_mistake.begun)
            {
                m_mistake.timer += dt;
                // A driver at moderate severity instinctively gets off the brake
                // once the tail steps out, while high severity freezes on it longer.
                const float releaseSlip = 0.14f + 0.22f * severity;
                overTrailActive = m_mistake.timer < duration && fabsf(bodySlip) < releaseSlip;
                rearMistake = overTrailActive;
                suppressAutoLift = overTrailActive;
            }
            if ((m_mistake.begun && !overTrailActive) || (left && !m_mistake.begun))
                FinishMistake();
            break;
        }

        case DriverMistake::LiftOff:
        {
            // Startled throttle lift (plus light brake dab at high severity) mid-corner.
            const float duration = 0.30f + 0.45f * severity;
            if (inside && !m_mistake.begun)
            {
                const bool loaded = intoCorner < Ahead(corner.start, corner.end) &&
                                    (latRatio > 0.55f || intoCorner > 0.35f * cornerSpan);
                if (loaded)
                {
                    m_mistake.begun = true;
                    m_mistake.holdSteer = m_steer;
                    ++m_state.mistakes;
                }
            }
            if (m_mistake.begun)
            {
                m_mistake.timer += dt;
                liftOffActive = m_mistake.timer < duration;
                rearMistake = liftOffActive;
                suppressAutoLift = liftOffActive;
            }
            if ((m_mistake.begun && !liftOffActive) || (left && !m_mistake.begun))
                FinishMistake();
            break;
        }

        case DriverMistake::PowerOversteer:
        {
            // Stamps throttle too early near the apex while steering lock is still on.
            const float duration = 0.35f + 0.55f * severity;
            if (inside && !m_mistake.begun)
            {
                const bool atApexExit = Ahead(corner.apex - 12.0f, p.s) < Ahead(corner.apex - 12.0f, corner.end + 10.0f);
                if (atApexExit)
                {
                    m_mistake.begun = true;
                    m_mistake.holdSteer = m_steer;
                    ++m_state.mistakes;
                }
            }
            if (m_mistake.begun)
            {
                m_mistake.timer += dt;
                powerOversteerActive = m_mistake.timer < duration;
                rearMistake = powerOversteerActive;
                suppressAutoLift = powerOversteerActive;
            }
            if ((m_mistake.begun && !powerOversteerActive) || (left && !m_mistake.begun))
                FinishMistake();
            break;
        }

        case DriverMistake::OffLine:
        {
            if (inside && !m_mistake.begun)
            {
                m_mistake.begun = true;
                ++m_state.mistakes;
            }
            else if (left)
                FinishMistake();
            if (m_mistake.begun)
            {
                lineBiasActive = true;
                rearMistake = fabsf(bodySlip) > k_slideDetectSlip;
                suppressAutoLift = m_mistake.offLineExit;
                const float biasStart = m_mistake.offLineExit ? corner.apex : corner.start;
                const float biasEnd = m_mistake.offLineExit ? corner.end + 25.0f : corner.apex + 15.0f;
                const float frac = std::clamp(Ahead(biasStart, p.s) / (std::max)(Ahead(biasStart, biasEnd), 1.0f),
                                              0.0f, 1.0f);
                mistakeLineOffset = m_mistake.lateralBias * sinf(frac * k_pi);
            }
            break;
        }

        default:
            FinishMistake();
            break;
        }

        if (rearMistake && fabsf(bodySlip) > k_slideDetectSlip)
            m_mistake.slideTimer += dt;
    }

    // --- Steering --------------------------------------------------------------
    const float wheelbase = fabsf(0.5f * (desc.wheels[VehicleDesc::FrontLeft].center.z + desc.wheels[VehicleDesc::FrontRight].center.z) -
                                  0.5f * (desc.wheels[VehicleDesc::RearLeft].center.z + desc.wheels[VehicleDesc::RearRight].center.z));
    const float lookahead = std::clamp(k_lookaheadTime * forwardSpeed, k_minLookahead, k_maxLookahead);
    const float aimS = p.s + lookahead;
    float aimLateral = m_line->LateralAt(main, aimS) + mistakeLineOffset;
    TrafficPlan traffic;
    if (self)
    {
        traffic = PlanTraffic(*self, aimS, aimLateral, lookahead, forwardSpeed);
        aimLateral = traffic.lateral;
    }
    if (fabsf(m_state.lineError) > k_rejoinError && !lineBiasActive && !traffic.steered)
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

    // Oversteer: the car is rotating faster into the corner than the path
    // asks for, or the tail is sliding out opposite to the yaw rate.
    const bool excessYaw = (yawError * curvature < 0.0f && fabsf(yawError) > 0.05f) ||
                           (bodySlip * yawRate < 0.0f && fabsf(bodySlip) > 0.06f);

    // Feed-forward: at speed, steer by the front tires' slip. Slip angle =
    // direction of travel - wheel angle, so the fronts travel along current +
    // their slip; steering past that by the slip angle that makes the front
    // axle's share of the cornering force (moment balance about the centre of
    // mass) gives the curvature with the car's own understeer and body slip
    // included. Slow, the geometric (Ackermann) angle.
    // During a rear-instability mistake's reaction window, steer chassis-
    // relatively instead of instantaneously counter-steering along `travel`.
    const float reactTime = k_reactionMin + (k_reactionMax - k_reactionMin) * m_mistake.severity;
    const bool inReactionLag = rearMistake && m_mistake.slideTimer < reactTime;
    float steerFeedForward = atanf(wheelbase * curvature);
    if (slipControl && !inReactionLag)
    {
        const float frontZ = 0.5f * (desc.wheels[VehicleDesc::FrontLeft].center.z + desc.wheels[VehicleDesc::FrontRight].center.z);
        const float rearZ = 0.5f * (desc.wheels[VehicleDesc::RearLeft].center.z + desc.wheels[VehicleDesc::RearRight].center.z);
        const float frontShare = std::clamp((desc.chassis.centerOfMass.z - rearZ) / (frontZ - rearZ), 0.1f, 0.9f);
        const float needed = desc.chassis.mass * speed * speed * curvature * frontShare; // N, + = right
        const float available = fl.availableForce * fl.grip + fr.availableForce * fr.grip;
        const float use = std::clamp(needed / (std::max)(available, 1.0f), -1.0f, 1.0f);
        const float peak = asinf((std::min)(vehicle.GetTire(VehicleDesc::FrontLeft).PeakLateralSlip(0.5f * (fl.load + fr.load), forwardSpeed), 0.95f));
        // Lateral force rises roughly as sin(pi/2 x slip / peak slip) up to the peak.
        float slip = peak * (2.0f / k_pi) * asinf(fabsf(use));
        // When the rear is sliding out, do not keep demanding peak into-corner
        // front force (which adds yaw torque into the spin on balanced/front-biased cars).
        if (!rearMistake && excessYaw)
        {
            const float slipFade = std::clamp(1.0f - (fabsf(bodySlip) - 0.04f) / 0.10f, 0.0f, 1.0f);
            const float yawFade  = std::clamp(1.0f - fabsf(yawError) / 0.35f, 0.0f, 1.0f);
            slip *= (std::min)(slipFade, yawFade);
        }
        const float travel = current + 0.5f * (fl.slipAngle + fr.slipAngle);
        steerFeedForward = travel + (use >= 0.0f ? slip : -slip);
    }
    // Never let stale understeer yaw integral fight a sudden countersteer catch.
    if (!rearMistake && excessYaw && m_yawIntegral * yawError < 0.0f)
        m_yawIntegral = 0.0f;
    // During a rear-instability mistake, hold off counter-steering yaw error
    // until human reaction lag elapses, then weaken the catch by severity.
    float yawLoop = k_yawGain * yawError + m_yawIntegral;
    if (rearMistake && m_mistake.corner)
    {
        const float into = m_mistake.corner->direction > 0 ? 1.0f : -1.0f;
        if (yawError * into < 0.0f)
            yawLoop = inReactionLag ? 0.0f : yawLoop * (1.0f - 0.85f * m_mistake.severity);
    }
    // Keep yaw-rate damping authority effective at high speed, and boost
    // countersteer authority when catching an unintended oversteer slide.
    float yawScale = wheelbase / (std::min)(speed, 22.0f);
    if (!rearMistake && excessYaw && yawError * curvature < 0.0f)
        yawScale = (std::max)(yawScale, 0.35f);
    const float wanted = steerFeedForward + yawScale * yawLoop;

    // Never past the front tires' peak slip angle (unless over-turning during a mistake).
    float low = -maxSteer, high = maxSteer;
    if (slipControl && !bypassFrontSlipClamp)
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

    // In-corner steering errors (into the turn): hold turn-in lock through
    // reaction lag on trail-brake/lift-off, or fail to unwind on power exit.
    if (m_mistake.corner)
    {
        const float into = m_mistake.corner->direction > 0 ? 1.0f : -1.0f;
        const float peakSteer = (into > 0.0f ? high : low) / maxSteer;
        if ((overTrailActive || liftOffActive) && inReactionLag)
        {
            if (m_mistake.holdSteer * into > 0.0f)
                steerTarget = m_mistake.holdSteer;
        }
        else if (powerOversteerActive)
        {
            const float minLock = (std::max)(fabsf(m_mistake.holdSteer), 0.24f);
            float target = into * minLock;
            if (peakSteer * into > 0.18f && fabsf(peakSteer) < fabsf(target))
                target = peakSteer;
            if (steerTarget * into < fabsf(target))
                steerTarget = target;
        }
    }

    // Understeer: the front tires are at their peak, the car still needs more
    // curvature and it runs wide of the line. Lift toward the speed at which its
    // present cornering follows the line's curve, fully once 1 m wide (not when
    // a mistake commits the driver to stay on the gas).
    float understeerSpeed = 1.0e4f, understeer = 0.0f;
    const float lineCurvature = LineCurvature(p.s);
    if (!suppressAutoLift && ((wanted > high && curvature > 0.0f) || (wanted < low && curvature < 0.0f)) &&
        lineCurvature * curvature > 0.0f)
    {
        const float wide = curvature > 0.0f ? -m_state.lineError : m_state.lineError;
        understeer = std::clamp((wide - k_wideStart) / (k_wideFull - k_wideStart), 0.0f, 1.0f);
        understeerSpeed = sqrtf(fabsf(yawRate * forwardSpeed) / (std::max)(fabsf(lineCurvature), 1e-4f));
    }
    const bool catchingSlide = !rearMistake && forwardSpeed > k_slipControlSpeed &&
                               fabsf(bodySlip) > 0.07f && yawError * bodySlip > 0.0f;
    const float steerRate = catchingSlide ? 2.0f * m_profile.SteerRate() : m_profile.SteerRate();
    // Integrate the yaw error unless the clamp or a rear-instability mistake holds it off.
    if (!rearMistake && !(wanted > high && yawError > 0.0f) && !(wanted < low && yawError < 0.0f))
        m_yawIntegral = std::clamp(m_yawIntegral + k_yawIntegralGain * yawError * dt, -k_yawIntegralLimit,
                                   k_yawIntegralLimit);
    else if (rearMistake)
        m_yawIntegral *= (std::max)(0.0f, 1.0f - 4.0f * dt);
    const float maxChange = steerRate * dt;
    m_steer = std::clamp(m_steer + std::clamp(steerTarget - m_steer, -maxChange, maxChange), -1.0f, 1.0f);
    input.steer = m_steer;

    // --- Pedals ----------------------------------------------------------------
    if (overTrailActive)
    {
        // Carries trailing brake too deep past turn-in: forward weight transfer
        // unloads the rear axle and over-slows the apex without auto-spinning
        // on fast sweepers at moderate severity.
        const float brake = 0.28f + 0.44f * m_mistake.severity;
        SetPedals(0.0f, brake, dt, input);
        m_state.targetSpeed = 0.0f;
        return;
    }
    if (liftOffActive)
    {
        // Startled throttle lift under lateral load (only a light brake dab at
        // high severity): forward pitch + coast LSD wiggle/speed loss.
        const float brake = m_mistake.severity > 0.55f ? 0.10f + 0.25f * (m_mistake.severity - 0.55f) / 0.45f : 0.0f;
        m_throttle = (std::max)(0.0f, m_throttle - 2.0f * m_profile.ThrottleRate() * dt);
        SetPedals(0.0f, brake, dt, input);
        m_state.targetSpeed = 0.0f;
        return;
    }
    if (powerOversteerActive)
    {
        // Premature heavy throttle on exit before steering unwinds (gated by TC).
        const float throttle = 0.72f + 0.28f * m_mistake.severity;
        SetPedals(throttle, 0.0f, 1.8f * dt, input);
        m_state.targetSpeed = (std::max)(forwardSpeed + 8.0f, TargetSpeed(p.s));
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
    if (traffic.speedCap < target)
    {
        target = traffic.speedCap;
        feedForward = traffic.capAccel;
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
    if (hesitantExitActive)
    {
        // Brief coasting gap at the apex followed by capped throttle pickup.
        const float coastGap = 0.18f + 0.30f * m_mistake.severity;
        const float cap = m_mistake.timer < coastGap ? 0.0f : 0.60f - 0.35f * m_mistake.severity;
        throttle = (std::min)(throttle, cap);
    }
    // Oversteer catch: ease off the throttle when the rear steps out so the
    // speed loop does not keep adding drive into a slide (without stabbing the
    // brakes, which would worsen lift-off oversteer).
    const bool oversteering = !rearMistake && forwardSpeed > k_slipControlSpeed &&
                              fabsf(bodySlip) > 0.08f && bodySlip * yawRate < 0.0f;
    if (oversteering)
    {
        const float slide = std::clamp((fabsf(bodySlip) - 0.08f) / 0.12f, 0.0f, 1.0f);
        throttle = (std::min)(throttle, 1.0f - 0.85f * slide);
    }
    if (!oversteering && ((throttle > 0.0f && throttle < 1.0f) || (brake > 0.0f && brake < 1.0f)))
        m_speedIntegral = std::clamp(m_speedIntegral + k_speedIntegralGain * error * dt, -k_speedIntegralLimit,
                                     k_speedIntegralLimit);
    SetPedals(throttle, brake, dt, input);
    // Pushing against something (a wall, another car) without moving.
    m_blockedTime = m_throttle > 0.5f && forwardSpeed < 0.5f ? m_blockedTime + dt : 0.0f;
}

} // namespace SE
