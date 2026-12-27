#include "Engine/AI/AIDriver.h"
#include "Engine/AI/RacingLine.h"
#include "Engine/AI/TrackNav.h"
#include "Engine/AI/Traffic.h"
#include <algorithm>
#include <cmath>

namespace SE {
namespace {

// Seconds of road after a corner's exit before the next braking zone that a
// move into it needs to rejoin the line (full credit from here).
constexpr float k_exitRunTime = 1.0f;
// Cutbacks and outside moves cross back after the apex: they need more.
constexpr float k_crossoverRunTime = 2.0f;

// Racing distances in seconds of the driver's own speed.
constexpr float k_towTime = 0.7f;             // line up behind / set up the exit within this
constexpr float k_commitTime = 0.55f;         // pull out from within this at moderate aggression
constexpr float k_maxCommitTime = 1.0f;       // hard 1 s overtake cap on normal corners/straights
constexpr float k_longCornerCommitTime = 1.35f; // high-aggression allowance on very long corners only
constexpr float k_longCornerAggression = 0.8f;  // minimum aggression for > 1 s or mid-corner long-corner overtakes
constexpr float k_fullAggression = 0.85f;     // aggression where driver compromises defender to take the position
constexpr float k_longCornerLength = 110.0f;  // m: arc length that qualifies as a very long corner
constexpr float k_longCornerAngle = 1.25f;    // rad: or a long sweeping turn (>= 80 m and >= 72 deg)
constexpr float k_pullOutTime = 1.1f;         // corner-approach window before braking
constexpr float k_judgeTime = 2.0f;           // s before braking a committed pass is judged on its predicted lead
constexpr float k_dropBackSpeed = 0.5f;       // m/s a car being passed must gain on the passer for it to tuck back in
constexpr float k_pullOutMargin = 2.5f;       // m behind the car ahead a straight pass may start from, on top of the tow gap
constexpr float k_pullOutLead = 1.0f;         // s of closing speed added to that: a car closing fast pulls out sooner
constexpr float k_towBonus = 3.0f;            // m/s a car out of the tow is credited over the line's speed (RaceSpeed's tow advantage)
constexpr float k_fastClosing = 2.0f;           // m/s closing speed on the car ahead that settles a pass as soon as it can be alongside
constexpr float k_towEndTime = 1.2f;          // s before the braking point the tow credit has ended
constexpr float k_towSurplus = 1.0f;          // m/s its own plan must exceed the car ahead's speed for a tow pass: the car ahead is what holds it back
constexpr float k_towClose = 3.0f;            // m/s of closing credited at most: what the tow gives a car out of the wake
constexpr float k_towCredit = 0.5f;           // share of that closing over the run to the braking zone it is credited with
constexpr float k_towPassOverspeed = 3.5f;    // m/s braking overspeed tolerated on a tow pass (the tow is not planned past the braking zone)
constexpr float k_lastMoveTime = 0.5f;        // no new clean lane change later than this before braking
constexpr float k_defendTime = 0.35f;         // defend a car this close behind (0.5 s at full defence)
constexpr float k_defendWindow = 1.8f;        // ... no earlier than this before braking (the move eases over in time)
constexpr float k_laneChangeTime = 1.5f;      // seconds to move into the chosen lane (smoothly: no lost time)
constexpr float k_defendClear = 1.5f;         // s of clear road ahead a defender needs

// Stay-on-track and momentum budgets.
constexpr float k_maxOverspeed = 0.35f;       // m/s max braking overspeed allowed on a clean line switch
constexpr float k_aggressiveOverspeed = 0.50f; // ... at full aggression
constexpr float k_shiftGripShare = 0.45f;     // share of spare lateral grip a lane change may use
constexpr float k_defendMaxTimeLoss = 0.35f;  // s max extra corner time a defensive line may cost
constexpr float k_defendMaxExitLoss = 2.5f;   // m/s max corner-exit speed loss a defensive line may accept
constexpr float k_brakeEnvelopeSafety = 1.0f;  // lines are solved at 100% envelope braking; overspeed catches real unbrakeable entries

constexpr float k_racingSpeed = 6.0f;   // m/s: slower cars are traffic to pass, not rivals
constexpr float k_racingHeading = 0.5f; // rad off the track's direction: further turned, likewise
// Side by side: cars whose footprints overlap along the track (or nearly,
// within k_sideSlack) and are within k_sideLateral sideways run as a group,
// from a standing start on; a car in it stays while within k_sideKeep of
// clear road. Once the group breaks up its lanes are kept k_sideHoldTime, or
// through the next corner when that is within k_sideHoldReach seconds.
constexpr float k_sideSlack = 0.5f;     // m
constexpr float k_sideKeep = 3.0f;      // m
constexpr float k_sideLateral = 5.0f;   // m of road between them at most
constexpr float k_sideOrderHyst = 0.35f; // m a side-by-side partner must cross past self's centre to swap lane order
constexpr float k_sideJoinOverlap = 0.3f; // m their bodies may overlap sideways to join (more: one is behind the other)
constexpr float k_sideKeepOverlap = 0.8f; // ... to stay
constexpr float k_sideSpeed = 0.5f;     // m/s: stopped cars are obstacles, not lane partners (low enough for standing starts)
constexpr float k_sideHoldTime = 0.6f;  // s
constexpr float k_sideHoldReach = 2.5f; // s
constexpr float k_sideMaxCost = 1.25f;  // a lane taking this much longer through a corner than its own line is no place for two
constexpr float k_linkedGap = 30.0f;    // m between corners judged as one for that
constexpr float k_sideMinLoss = 0.4f;   // s it must lose at least, too
// A move into a corner commits when the prediction gives this share of a car
// length of overlap at turn-in (the corner is then shared) and a lead by the
// exit of k_exitLead car lengths for a cautious driver, k_exitLeadAggressive
// at full aggression.
constexpr float k_overlapNeeded = 0.25f;
constexpr float k_exitLead = 0.9f;
constexpr float k_exitLeadAggressive = 0.15f;
constexpr float k_exitTime = 2.0f;      // s past the corner's end a move is judged at most
constexpr float k_paceShare = 0.5f;     // weight of each corner a rival is timed through in its learned pace

float Unit(float x) { return std::clamp(x, 0.0f, 1.0f); }

float Smooth(float x)
{
    x = Unit(x);
    return x * x * (3.0f - 2.0f * x);
}

bool Defending(RaceMove move)
{
    return move == RaceMove::Cover || move == RaceMove::LateBlock || move == RaceMove::Concede;
}

bool Racing(const TrafficCar& car)
{
    return car.speed >= k_racingSpeed && fabsf(car.heading) <= k_racingHeading;
}

// Path speed (along the car's own path) from a speed along the track at
// `lateral`, where the centreline curves at `curvature` (1/m, + = right).
float PathFactor(float curvature, float lateral) { return (std::max)(0.2f, 1.0f - curvature * lateral); }

} // namespace

const char* RaceMoveName(RaceMove move)
{
    switch (move)
    {
    case RaceMove::Follow:    return "follow";
    case RaceMove::Attack:    return "attack";
    case RaceMove::Inside:    return "inside";
    case RaceMove::Outside:   return "outside";
    case RaceMove::Cutback:   return "cutback";
    case RaceMove::Divebomb:  return "divebomb";
    case RaceMove::Cover:     return "cover";
    case RaceMove::LateBlock: return "late_block";
    case RaceMove::Concede:   return "concede";
    default:                  return "none";
    }
}

float AIDriver::FollowedCurvature(float s) const
{
    const auto curvOf = [&](const RacingLine* line) {
        if (line)
            for (const auto& [owner, curv] : m_lineCurvatures)
                if (owner == line)
                    return StationValue(curv, s);
        return LineCurvature(s);
    };
    const float target = curvOf(m_follow);
    if (m_followBlend <= 0.0f)
        return target;
    const float from = curvOf(m_followFrom);
    const float t = Smooth((std::max)(0.0f, m_track->Main().Delta(m_followS, s)) / m_followBlend);
    return from + t * (target - from);
}

float AIDriver::RuleRisk() const
{
    return Unit((m_profile.aggression - 0.6f) / 0.4f) * Unit(1.0f - m_profile.adherence);
}

float AIDriver::AttackTimeGap(float speed) const
{
    if (m_state.race.corner <= 0 || m_state.race.corner > static_cast<int>(m_opportunities.size()))
        return 0.3f - 0.20f * m_profile.aggression;
    const Opportunity& o = m_opportunities[m_state.race.corner - 1];
    const float toBrake = m_track->Main().Delta(m_state.s, o.brakeS);
    // Tuck in only with time to pull out. Restore the normal margin well
    // before the braking zone; M82 still budgets for the rival's deceleration.
    const float tow = Smooth(toBrake / (std::max)(speed, 10.0f) - 2.0f);
    return 0.3f - (0.20f + 0.09f * tow) * m_profile.aggression;
}

void AIDriver::PlanOpportunities()
{
    m_opportunities.clear();
    const TrackPath& main = m_track->Main();
    const auto& corners = m_track->Corners();
    for (const TrackCorner& c : corners)
    {
        Opportunity o{};
        o.brakeS = BrakePoint(c, &o.drop, &o.slowS);
        const float length = Ahead(o.brakeS, o.slowS);
        const TrackCorner& previous = corners[(c.number + corners.size() - 2) % corners.size()];
        const float run = Ahead(previous.end, c.start) - (std::max)(0.0f, main.Delta(o.brakeS, c.start));
        const float approachSpeed = StationValue(m_speeds, o.brakeS);
        // Check the bottleneck, not just the width at turn-in. A choice of
        // already solved lines is evidence that a second entry can work.
        float width = main.Length(), spread = 0.0f;
        const float span = Ahead(o.brakeS, c.end);
        for (float d = 0.0f; d <= span; d += main.Spacing())
        {
            const float s = o.brakeS + d;
            width = (std::min)(width, StationValue(m_lines->upper, s) - StationValue(m_lines->lower, s));
            const float line = m_line->LateralAt(main, s);
            for (const RacingLine& option : m_lines->lines)
                spread = (std::max)(spread, fabsf(option.LateralAt(main, s) - line));
        }
        const float room = Unit((width - 2.0f * m_lines->envelope.halfWidth - 0.8f) / 3.0f);
        o.quality = room * (0.45f * Unit(length / 100.0f) + 0.35f * Unit(o.drop / 25.0f) +
                            0.20f * Unit(spread / 3.0f));
        // In linked bends the nominal braking point may belong to the
        // previous corner. Don't change lanes across a loaded car's path.
        o.quality *= Unit(run / (std::max)(approachSpeed, 10.0f));
        if (c.chicane || o.drop < 2.0f)
            o.quality *= 0.4f;
        m_opportunities.push_back(o);
    }
    // A move holds its lane to the corner's exit. With the next braking zone
    // right after it (esses, linked bends) there is no room to get back to
    // the line, so such a corner offers nothing.
    for (size_t i = 0; i < corners.size(); ++i)
    {
        Opportunity& o = m_opportunities[i];
        const TrackCorner& c = corners[i];
        const Opportunity& next = m_opportunities[(i + 1) % corners.size()];
        const TrackCorner& nextCorner = corners[(i + 1) % corners.size()];
        // Braking for the next corner can start inside this one (linked
        // bends: no run at all). A braking point before this corner's start
        // spans the whole corner and says nothing about its exit.
        o.exitRun = (std::max)(0.0f, main.Delta(c.end, nextCorner.start));
        if (next.drop > 1.0f)
        {
            const float toBrake = main.Delta(c.end, next.brakeS);
            if (toBrake > -Ahead(c.start, c.end))
                o.exitRun = (std::min)(o.exitRun, (std::max)(0.0f, toBrake));
        }
        const float exitSpeed = (std::max)(StationValue(m_speeds, c.end), 10.0f);
        o.quality *= Unit(o.exitRun / (k_exitRunTime * exitSpeed));
    }
}

void AIDriver::FollowLine(const RacingLine* line, float s, float distance)
{
    if (line == m_follow)
        return;
    // Switching mid-blend would restart from the old line's own lateral and
    // snap the aim point sideways (the car swerves in): carry the blended
    // position over and fade it out with the new blend instead.
    const float own = m_line->LateralAt(m_track->Main(), s);
    m_followCarry = FollowedLateral(s, own) - (m_follow ? m_follow->LateralAt(m_track->Main(), s) : own);
    m_followFrom = m_follow;
    m_follow = line;
    m_followS = s;
    m_followBlend = (std::max)(distance, 1.0f);
}

float AIDriver::FollowedLateral(float s, float own) const
{
    const TrackPath& main = m_track->Main();
    const float target = m_follow ? m_follow->LateralAt(main, s) : own;
    if (m_followBlend <= 0.0f)
        return target;
    const float from = m_followFrom ? m_followFrom->LateralAt(main, s) : own;
    const float t = Smooth((std::max)(0.0f, main.Delta(m_followS, s)) / m_followBlend);
    return from + m_followCarry * (1.0f - t) + t * (target - from);
}

void AIDriver::PlanLimits()
{
    const TrackPath& main = m_track->Main();
    const size_t n = main.Stations().size();
    const VehicleEnvelope& e = m_lines->envelope;
    m_limits.clear();
    for (const RacingLine& line : m_lines->lines)
    {
        const bool measured = e.Valid() && line.lateral.size() == n;
        m_limits.emplace_back(&line, measured ? ComputeSpeedCeiling(main, line.lateral, e) : line.speed);
    }
}

void AIDriver::PlanSelfLimits()
{
    m_selfLines.clear();
    if (!m_lines || !m_lines->envelope.Valid())
        return;
    const SpeedProfileScale scale = Scales();
    bool identity = fabsf(scale.grip - 1.0f) < 1e-4f && fabsf(scale.braking - 1.0f) < 1e-4f;
    if (identity)
    {
        for (float v : scale.stationGrip)
            if (fabsf(v - 1.0f) >= 1e-4f) { identity = false; break; }
    }
    if (identity)
    {
        for (float v : scale.stationBraking)
            if (fabsf(v - 1.0f) >= 1e-4f) { identity = false; break; }
    }
    if (identity)
        return; // driver uses 100% envelope: m_limits and line.speed already match

    const TrackPath& main = m_track->Main();
    const VehicleEnvelope& e = m_lines->envelope;
    m_selfLines.reserve(m_lines->lines.size());
    for (const RacingLine& line : m_lines->lines)
    {
        SelfLineData data;
        data.line = &line;
        ComputeSpeedProfile(main, line.lateral, e, &data.speed, nullptr, scale);
        data.limit = ComputeSpeedCeiling(main, line.lateral, e, scale);
        m_selfLines.push_back(std::move(data));
    }
}

const std::vector<float>& AIDriver::Limits(const RacingLine* line) const
{
    if (!line)
        line = m_line;
    for (const auto& [owner, limit] : m_limits)
        if (owner == line)
            return limit;
    return line->speed;
}

const std::vector<float>& AIDriver::SelfLimits(const RacingLine* line) const
{
    if (!line)
        line = m_line;
    for (const SelfLineData& data : m_selfLines)
        if (data.line == line)
            return data.limit;
    return Limits(line);
}

const std::vector<float>& AIDriver::SelfSpeeds(const RacingLine* line) const
{
    if (!line || line == m_line)
        return m_speeds;
    for (const SelfLineData& data : m_selfLines)
        if (data.line == line)
            return data.speed;
    return line->speed;
}

float AIDriver::LineSpeed(const RacingLine* line, float s) const
{
    if (!line)
        return TargetSpeed(s);
    return StationValue(SelfLimits(line), s);
}

float AIDriver::LineBrakePoint(const RacingLine* line, const TrackCorner& corner, float* drop, float* slowestS) const
{
    float d = 0.0f, slow = corner.apex;
    const float brakeS = CornerBrakePoint(m_track->Main(), corner, SelfSpeeds(line), &d, &slow);
    if (drop)
        *drop = d;
    if (slowestS)
        *slowestS = slow;
    return brakeS;
}

void AIDriver::TimeAlong(const RacingLine* line, float pace, float s0, float v0, int count, float brakeOffset,
                         float slowS, std::vector<float>& times, std::vector<float>& speeds,
                         float* maxOverspeed, float towBonus, float towUntil) const
{
    const TrackPath& main = m_track->Main();
    const auto& st = main.Stations();
    const int n = static_cast<int>(st.size());
    const RacingLine& path = line ? *line : *m_line;
    const std::vector<float>& limit = pace < 0.0f ? SelfLimits(line) : Limits(line);
    const VehicleEnvelope& e = m_lines->envelope;
    const float toSlow = brakeOffset > 0.0f ? Ahead(s0, slowS) : 0.0f;
    times.resize(count);
    speeds.resize(count);
    float v = (std::max)(v0, 1.0f), s = s0, t = 0.0f, worstOverspeed = 0.0f;
    for (int k = 0, i = (main.SegmentAt(main.Wrap(s0)) + 1) % n; k < count; ++k, i = (i + 1) % n)
    {
        // For self (pace < 0), SelfLimits already incorporates the driver's
        // exact grip, braking and corner-skill profile; for a rival (pace > 0),
        // scale its learned relative pace against m_paceRatio.
        const float share = pace > 0.0f ? std::clamp(pace * m_paceRatio[i], 0.65f, 1.05f) : 1.0f;
        float target = limit[i] * share;
        if (Ahead(s0, st[i].s) < towUntil)
            target += towBonus;
        if (Ahead(s0, st[i].s) < toSlow)
            target = (std::max)(target, StationValue(limit, st[i].s - brakeOffset) * share);
        const float length = Ahead(s, st[i].s) * PathFactor(st[i].curvature, path.lateral[i]);
        const float accel = e.Valid() ? (std::max)(e.Accel(v), 0.3f) : 5.0f;
        const float decel = e.Valid() ? (std::max)(e.Brake(v) * k_brakeEnvelopeSafety, 1.0f) : 9.0f;
        const float vMax = sqrtf(v * v + 2.0f * accel * length);
        const float vMin = sqrtf((std::max)(v * v - 2.0f * decel * length, 0.25f));
        if (vMin > target)
            worstOverspeed = (std::max)(worstOverspeed, vMin - target);
        const float next = std::clamp(target, vMin, vMax);
        t += length / (std::max)(0.5f * (v + next), 0.5f);
        v = next;
        s = st[i].s;
        times[k] = t;
        speeds[k] = v;
    }
    if (maxOverspeed)
        *maxOverspeed = worstOverspeed;
}

bool AIDriver::CanFollowLine(const TrafficCar& self, const RacingLine* line, float untilS, float brakeOffset,
                             float slowS, float maxOverspeed)
{
    const TrackPath& main = m_track->Main();
    const auto& st = main.Stations();
    const float v = (std::max)(self.speed, 1.0f);
    const float span = Ahead(self.s, untilS);
    if (span <= 1.0f || span > 0.9f * main.Length())
        return false;
    const int stations = static_cast<int>(span / main.Spacing()) + 2;
    const float pathSpeed = v * PathFactor(st[main.SegmentAt(main.Wrap(self.s))].curvature, self.lateral);
    float overspeed = 0.0f;
    TimeAlong(line, -1.0f, self.s, pathSpeed, stations, brakeOffset, slowS, m_timesA, m_speedsA, &overspeed);
    if (overspeed > maxOverspeed)
        return false;
    // Verify the lateral shift onto `line` fits inside the spare lateral grip
    // over the shift window (measuring the actual lane offset at self.s, not
    // the upcoming corner's own apex swing).
    const float lineHere = line ? line->LateralAt(main, self.s) : m_line->LateralAt(main, self.s);
    const float dn = fabsf(lineHere - self.lateral);
    if (dn > 0.35f)
    {
        const float shiftDist = std::clamp(span, 15.0f, (std::max)(15.0f, k_laneChangeTime * v));
        const float curvHere = fabsf(FollowedCurvature(self.s));
        const float latLimit = m_lines->envelope.Valid() ? m_lines->envelope.Lateral(v) * m_profile.grip : 12.0f;
        const float spare = (std::max)(latLimit - v * v * curvHere, 0.0f);
        const float gripShare = curvHere < 0.003f ? 0.75f : k_shiftGripShare;
        const float neededLatAccel = 4.0f * dn * v * v / (shiftDist * shiftDist);
        if (neededLatAccel > gripShare * spare)
            return false;
    }
    return true;
}

void AIDriver::PredictPass(const TrafficCar& self, const RacingLine* mine, float brakeOffset, const TrafficCar& rival,
                           const RacingLine* theirs, float turnIn, float slowS, float exitS, float* leadIn,
                           float* leadOut, float* selfOverspeed, float towBonus, float towUntil)
{
    const TrackPath& main = m_track->Main();
    const auto& st = main.Stations();
    const int n = static_cast<int>(st.size());
    const auto stations = [&](float from) {
        if (main.Delta(exitS, from) >= 0.0f)
            return 1;
        return (std::min)(static_cast<int>(Ahead(from, exitS) / main.Spacing()) + 3, n);
    };
    const auto pathSpeed = [&](const TrafficCar& car) {
        return car.speed * PathFactor(st[main.SegmentAt(main.Wrap(car.s))].curvature, car.lateral);
    };
    TimeAlong(mine, -1.0f, self.s, pathSpeed(self), stations(self.s), brakeOffset, slowS, m_timesA, m_speedsA,
              selfOverspeed, towBonus, towUntil);
    TimeAlong(theirs, PaceOf(rival.vehicle), rival.s, pathSpeed(rival), stations(rival.s), 0.0f, slowS, m_timesB,
              m_speedsB, nullptr);
    // The station index of `at` in a car's prediction, -1 when it is past it.
    const auto index = [&](const TrafficCar& car, const std::vector<float>& times, float at) {
        if (main.Delta(at, car.s) >= 0.0f)
            return -1;
        const int first = (main.SegmentAt(main.Wrap(car.s)) + 1) % n;
        const int j = (main.SegmentAt(main.Wrap(at)) + 1) % n;
        return (std::min)((j - first + n) % n, static_cast<int>(times.size()) - 1);
    };
    // When a car reaches `at` (negative: passed it that long ago).
    const auto arrival = [&](const TrafficCar& car, const std::vector<float>& times, float at) {
        const int k = index(car, times, at);
        return k < 0 ? -main.Delta(at, car.s) / (std::max)(car.speed, 1.0f) : times[k];
    };
    // The time between them, as distance at this car's speed there.
    const auto lead = [&](float at) {
        const int k = index(self, m_timesA, at);
        const float speed = k < 0 ? self.speed : m_speedsA[k];
        return (arrival(rival, m_timesB, at) - arrival(self, m_timesA, at)) * (std::max)(speed, 1.0f);
    };
    *leadIn = lead(turnIn);
    *leadOut = lead(exitS);
}

float AIDriver::TowCredit(float surplus, float toBrake, float speed) const
{
    const float run = (std::max)(toBrake - k_towEndTime * speed, 0.0f) / (std::max)(speed, 1.0f);
    return k_towCredit * (std::min)(surplus, k_towClose) * run;
}

float AIDriver::PaceOf(const Vehicle* vehicle) const
{
    for (const RivalPace& p : m_paces)
        if (p.vehicle == vehicle)
            return p.pace;
    return 1.0f;
}

void AIDriver::WatchPace(const TrafficCar& self, float dt)
{
    const TrackPath& main = m_track->Main();
    const auto& cars = m_traffic->Cars();
    m_clock += dt;
    if (m_paces.size() > cars.size() + 8)
        m_paces.erase(std::remove_if(m_paces.begin(), m_paces.end(),
                                     [&](const RivalPace& p) { return !m_traffic->Find(p.vehicle); }),
                      m_paces.end());
    for (const TrafficCar& car : cars)
    {
        if (fabsf(main.Delta(self.s, car.s)) > 250.0f)
            continue;
        auto it = std::find_if(m_paces.begin(), m_paces.end(), [&](const RivalPace& p) { return p.vehicle == car.vehicle; });
        if (it == m_paces.end())
        {
            m_paces.push_back({ car.vehicle });
            it = m_paces.end() - 1;
        }
        // Held up, it is not at its own pace: this car knows when traffic held
        // it; another it judges by a car close ahead in its path.
        const bool clear = car.vehicle == self.vehicle ? !m_held : Racing(car) && std::none_of(cars.begin(), cars.end(), [&](const TrafficCar& other) {
            const float ahead = main.Delta(car.s, other.s) - car.front - other.rear;
            return &other != &car && ahead > -1.0f && ahead < (std::max)(20.0f, car.speed) &&
                   fabsf(other.lateral - car.lateral) < other.left + car.right + 0.5f;
        });
        const TrackCorner* corner = m_track->CornerAt(car.s);
        if (it->corner && corner != it->corner)
        {
            // Out of the corner it was timed through: this car's own time is
            // the yardstick, a rival's is measured against it.
            const float time = m_clock - it->entered;
            float& own = m_cornerTime[it->corner->number - 1];
            if (it->clean && time > 0.5f)
            {
                if (car.vehicle == self.vehicle)
                    own = time;
                else if (own > 0.0f)
                    it->pace += k_paceShare * (std::clamp(own / time, 0.8f, 1.1f) - it->pace);
            }
            it->corner = nullptr;
        }
        if (!it->corner && corner && main.Delta(corner->start, car.s) < 2.0f * main.Spacing())
        {
            it->corner = corner;
            it->entered = m_clock;
            it->clean = true;
        }
        if (it->corner)
            it->clean = it->clean && clear;
    }
}

void AIDriver::SideBySide(const TrafficCar& self, int* count, int* index)
{
    const TrackPath& main = m_track->Main();
    const auto& cars = m_traffic->Cars();
    const auto racing = [&](const TrafficCar& car) {
        return car.speed >= k_sideSpeed && fabsf(car.heading) <= k_racingHeading &&
               car.lateral > StationValue(m_lines->lower, car.s) - 1.0f &&
               car.lateral < StationValue(m_lines->upper, car.s) + 1.0f;
    };
    const auto inGroup = [&](const Vehicle* v) {
        return v == self.vehicle || std::find(m_group.begin(), m_group.end(), v) != m_group.end();
    };
    const auto prevSideOf = [&](const Vehicle* v) {
        for (size_t i = 0; i < m_group.size() && i < m_groupSide.size(); ++i)
            if (m_group[i] == v)
                return m_groupSide[i];
        return 0;
    };
    const auto overlapping = [&](const TrafficCar& a, const TrafficCar& b) {
        // Partners already in the group stay a little longer than new ones join
        // (symmetrically across all pairs in the group so 3-wide stays coherent).
        const bool partner = inGroup(a.vehicle) && inGroup(b.vehicle);
        const float d = main.Delta(a.s, b.s);
        const float slack = partner ? k_sideKeep : k_sideSlack;
        // Beside each other, not nose to tail: their bodies (nearly) clear sideways.
        const float apart = fabsf(a.lateral - b.lateral) - (a.lateral < b.lateral ? a.right + b.left : a.left + b.right);
        return d - a.front - b.rear < slack && -d - a.rear - b.front < slack &&
               apart > (partner ? -k_sideKeepOverlap : -k_sideJoinOverlap) && apart < k_sideLateral;
    };
    // The group: every racing car overlapping one already in it, capped by
    // longitudinal proximity to `self` so a long staggered pack never merges
    // distant cars into a false 3-wide group.
    const float maxGroupGap = (self.front + self.rear) + k_sideKeep;
    std::vector<const TrafficCar*> group = { &self };
    for (size_t k = 0; k < group.size(); ++k)
        for (const TrafficCar& car : cars)
        {
            if (std::find(group.begin(), group.end(), &car) != group.end() || car.vehicle == self.vehicle ||
                !racing(car) || !overlapping(*group[k], car))
                continue;
            const float dSelf = main.Delta(self.s, car.s);
            if (dSelf - self.front - car.rear > maxGroupGap || -dSelf - self.rear - car.front > maxGroupGap)
                continue;
            group.push_back(&car);
        }
    // Sort by lateral, with hysteresis against `self` so minor rubbing jitter
    // never flips laneIndex 0 <-> 1 while two cars are still overlapping.
    const auto effectiveLat = [&](const TrafficCar* c) {
        if (c == &self)
            return c->lateral;
        const int prev = prevSideOf(c->vehicle);
        if (prev != 0 && prev * (c->lateral - self.lateral) > -k_sideOrderHyst)
            return prev < 0 ? (std::min)(c->lateral, self.lateral - 1e-3f)
                            : (std::max)(c->lateral, self.lateral + 1e-3f);
        return c->lateral;
    };
    std::sort(group.begin(), group.end(),
              [&](const TrafficCar* a, const TrafficCar* b) { return effectiveLat(a) < effectiveLat(b); });
    const int me = static_cast<int>(std::find(group.begin(), group.end(), &self) - group.begin());
    m_group.clear();
    m_groupSide.clear();
    for (int k = 0; k < static_cast<int>(group.size()); ++k)
    {
        if (k == me)
            continue;
        m_group.push_back(group[k]->vehicle);
        m_groupSide.push_back(k < me ? -1 : 1);
    }
    // Four or more abreast does not fit: the outer cars share the outer lanes.
    *count = (std::min)(static_cast<int>(group.size()), 3);
    *index = me == 0 ? 0 : (me == static_cast<int>(group.size()) - 1 ? *count - 1 : (std::min)(me, *count - 2));
}

void AIDriver::PlanRace(const TrafficCar& self, float aimS, float desiredLateral, float dt)
{
    RacePlan& plan = m_state.race;
    const TrackPath& main = m_track->Main();
    const float v = self.speed;
    if (m_followBlend > 0.0f && main.Delta(m_followS, self.s) >= m_followBlend)
        m_followBlend = 0.0f;
    WatchPace(self, dt);

    // Side by side: each car of a group takes the lane of its lateral order.
    const TrackCorner* next = m_track->NextCorner(self.s);
    const bool rolling = next && v >= k_sideSpeed && !m_mistake.begun && m_traffic->Cars().size() >= 2;
    int count = 1, index = 0;
    if (rolling)
        SideBySide(self, &count, &index);
    else
    {
        m_group.clear();
        m_groupSide.clear();
    }
    // No room for side by side through the corners ahead (a chicane in lanes
    // is much slower than in single file): only a trailing car yields and
    // tucks in behind the leader, while the leading car holds its line until
    // clear. Judged over the corners linked to the one it is in or approaching.
    const TrackCorner* inCorner = m_track->CornerAt(self.s);
    const TrackCorner* ahead = inCorner ? inCorner : next;
    for (int n = 0; ahead && n < 4; ++n)
    {
        const TrackCorner* linked = m_track->NextCorner(ahead->end + 1.0f);
        if (!linked || linked == next || main.Delta(ahead->end, linked->start) > k_linkedGap)
            break;
        ahead = linked;
    }
    if (m_yieldUntil && main.Delta(self.s, m_yieldUntil->end) <= 0.0f)
    {
        m_yieldUntil = nullptr;
        m_yieldTo = nullptr;
    }
    const int heldCount = count >= 2 ? count : m_sideCount;
    const int heldIndex = count >= 2 ? index : m_sideIndex;
    if (heldCount >= 2 && ahead && !m_yieldUntil && m_lanes[heldCount - 2][heldIndex])
    {
        const int stations = static_cast<int>(Ahead(self.s, ahead->end) / main.Spacing()) + 1;
        TimeAlong(m_lanes[heldCount - 2][heldIndex], -1.0f, self.s, v, stations, 0.0f, self.s, m_timesA, m_speedsA);
        TimeAlong(nullptr, -1.0f, self.s, v, stations, 0.0f, self.s, m_timesB, m_speedsB);
        const float lane = m_timesA.back(), own = m_timesB.back();
        if (lane > k_sideMaxCost * own && lane - own > k_sideMinLoss)
        {
            // Only the trailing car yields (if dead-level within 0.5 m, the
            // outside car yields so both never converge onto optimal together).
            const TrafficCar* leader = nullptr;
            float bestLead = -1.0e9f;
            for (const Vehicle* partnerVehicle : m_group)
            {
                const TrafficCar* partner = m_traffic->Find(partnerVehicle);
                if (!partner)
                    continue;
                const float lead = main.Delta(self.s, partner->s);
                const bool tieOutside = fabsf(lead) <= 0.5f &&
                                        ahead->direction * (partner->lateral - self.lateral) > 0.0f;
                if ((lead > 0.5f || tieOutside) && lead > bestLead)
                {
                    bestLead = lead;
                    leader = partner;
                }
            }
            if (leader)
            {
                m_yieldUntil = ahead;
                m_yieldTo = leader->vehicle;
            }
        }
    }
    if (m_yieldUntil)
    {
        count = 1;
        m_group.clear();
        m_groupSide.clear();
        m_sideCount = 1;
    }
    if (count >= 2)
    {
        m_sideCount = count;
        m_sideIndex = index;
        m_sideHold = k_sideHoldTime;
        // Broken up in the run to a corner, under braking, or inside a corner,
        // the lanes hold through that corner's exit.
        if (inCorner)
            m_sideUntil = inCorner;
        else
        {
            const float toBrake = main.Delta(self.s, m_opportunities[next->number - 1].brakeS);
            const float toEnd = main.Delta(self.s, next->end);
            m_sideUntil = (toBrake < k_sideHoldReach * v && toEnd > 0.0f && toEnd < 0.5f * main.Length()) ? next : nullptr;
        }
    }
    else if (m_sideCount >= 2)
    {
        // With no car within a car length (nose to tail either way) the lane
        // has no neighbour left to keep clear of: a car that has pulled ahead
        // goes back to its own, faster line.
        bool neighbour = false;
        for (const TrafficCar& car : m_traffic->Cars())
        {
            if (car.vehicle == self.vehicle)
                continue;
            const float d = main.Delta(self.s, car.s);
            const float length = self.front + self.rear;
            if (d - self.front - car.rear < length && -d - self.rear - car.front < length &&
                fabsf(car.lateral - self.lateral) < k_sideLateral)
                neighbour = true;
        }
        if (!neighbour)
        {
            m_sideCount = 1;
            m_sideUntil = nullptr;
        }
        m_sideHold -= dt;
        const bool through = m_sideUntil && main.Delta(self.s, m_sideUntil->end) > 0.0f &&
                             main.Delta(self.s, m_sideUntil->end) < main.Length() * 0.5f;
        if (!rolling || (m_sideHold <= 0.0f && !through))
        {
            m_sideCount = 1;
            m_sideUntil = nullptr;
        }
    }

    PlanDuel(self, aimS, desiredLateral);

    // The line: the lane while side by side, else the move's.
    const RacingLine* line = nullptr;
    float blend = (std::max)(15.0f, k_laneChangeTime * v);
    const TrackCorner* corner = m_duel.corner;
    if (m_sideCount >= 2)
        line = m_lanes[m_sideCount - 2][m_sideIndex];
    else if (corner && m_duel.rival)
    {
        const int inside = corner->direction > 0 ? 1 : 0;
        switch (m_duel.move)
        {
        case RaceMove::Inside:
        case RaceMove::Divebomb:
            line = m_duel.line ? m_duel.line : m_lanes[0][inside];
            break;
        case RaceMove::Outside:
        case RaceMove::Concede:
            line = m_duel.line ? m_duel.line : m_lanes[0][1 - inside];
            break;
        case RaceMove::Cover:
            line = m_duel.line ? m_duel.line : m_covers[corner->number - 1];
            break;
        case RaceMove::LateBlock:
            line = m_duel.line ? m_duel.line : m_lanes[0][m_duel.side == corner->direction ? inside : 1 - inside];
            break;
        default:
            break; // cutback, attack: its own line
        }
        blend = m_duel.blendDistance;
        // Past the apex with the rival clear of it, or once an attacker is clear
        // of the rival's nose: back to its own (the optimal) line. The duel goes
        // on (the rival may fight back) but the line is the attacker's.
        const TrafficCar* rival = m_traffic->Find(m_duel.rival);
        const bool pastRival = rival && !Defending(m_duel.move) &&
                               -main.Delta(self.s, rival->s) - self.rear - rival->front > 0.0f;
        if (line && rival && (pastRival || (main.Delta(self.s, corner->apex) < 0.0f &&
                                            fabsf(main.Delta(self.s, rival->s)) > self.front + rival->rear + 6.0f)))
        {
            line = nullptr;
            blend = (std::max)(20.0f, v);
        }
    }
    // Going round an obstacle (stopped/spun/limping car from PlanTraffic):
    // follow the two-wide lane on that side and hold it to the corner's exit.
    if (!line && !m_duel.rival && m_passing && m_passSide != 0)
    {
        line = m_lanes[0][m_passSide < 0 ? 0 : 1];
        const TrackCorner* hold = m_track->CornerAt(self.s);
        if (!hold && corner && main.Delta(self.s, m_opportunities[corner->number - 1].brakeS) < k_laneChangeTime * v)
            hold = corner;
        m_passLane = line;
        m_passLaneUntil = hold;
    }
    else if (!line && !m_duel.rival && m_passLane)
    {
        const float left = m_passLaneUntil ? main.Delta(self.s, m_passLaneUntil->end) : -1.0f;
        if (left > 0.0f && left < 0.5f * main.Length())
            line = m_passLane;
        else
            m_passLane = nullptr;
    }
    if (line != m_passLane)
        m_passLane = nullptr;
    if (!rolling)
        line = nullptr;
    FollowLine(line, self.s, blend);
    plan.line = m_follow ? m_follow->name : m_line->name;
    plan.sideBySide = m_sideCount >= 2 ? m_sideCount : 0;
    plan.laneIndex = m_sideCount >= 2 ? m_sideIndex : -1;
    plan.lateral = FollowedLateral(aimS, plan.lateral);

    // Keep just a car's width plus clearance from the rival until they overlap
    // and settle into their side-by-side lanes, easing out smoothly with the
    // line blend so pulling out of the tow does not scrub speed in a sharp swerve.
    const TrafficCar* rival = m_traffic->Find(m_duel.rival);
    const RaceMove move = m_duel.move;
    if (rival && corner && m_sideCount < 2 &&
        (move == RaceMove::Inside || move == RaceMove::Outside || move == RaceMove::Divebomb))
    {
        const float side = static_cast<float>(move == RaceMove::Outside ? -corner->direction : corner->direction);
        const float bodyGap = side > 0.0f ? (rival->right + self.left) : (rival->left + self.right);
        const RacingLine* refLine = m_follow ? m_follow : m_line;
        const float lineShift = refLine->LateralAt(main, aimS) - refLine->LateralAt(main, rival->s);
        const float clear = rival->lateral + lineShift + side * (bodyGap + 0.45f);
        const float lo = StationValue(m_lines->lower, aimS), hi = StationValue(m_lines->upper, aimS);
        const float wanted = std::clamp(side > 0.0f ? (std::max)(plan.lateral, clear) : (std::min)(plan.lateral, clear),
                                        lo, hi);
        const float blendT = m_followBlend > 0.0f
                                 ? Smooth((std::max)(0.0f, main.Delta(m_followS, aimS)) / m_followBlend)
                                 : 1.0f;
        plan.lateral = plan.lateral + blendT * (wanted - plan.lateral);
    }
}

void AIDriver::PlanDuel(const TrafficCar& self, float aimS, float desiredLateral)
{
    RacePlan& plan = m_state.race;
    plan.lateral = desiredLateral;
    const TrackPath& main = m_track->Main();
    const float v = self.speed;
    const float aggression = m_profile.aggression;
    const float risk = RuleRisk();
    const TrackCorner* next = m_track->NextCorner(self.s);
    if (!next || v < 9.0f || m_mistake.begun || m_traffic->Cars().size() < 2)
    {
        m_duel = {};
        return;
    }

    const TrafficCar* rival = m_traffic->Find(m_duel.rival);
    if (rival)
    {
        const float d = main.Delta(self.s, rival->s);
        // The duel outlives the pass: the attacker (taking the optimal line as
        // soon as it is clear, see PlanRace) is only done with it once it has
        // pulled away by more than a car length. The car that gave way is
        // released as soon as the rival is clear of its nose, free to attack.
        const float lead = -d - self.rear - rival->front; // clear road the car is ahead by, if > 0
        const float behindClear = d - self.front - rival->rear;
        const bool cleared = Defending(m_duel.move) ? behindClear > 0.0f || d < -45.0f
                                                    : lead > self.front + self.rear || d > 45.0f;
        const float duelBrake = main.Delta(self.s, m_opportunities[m_duel.corner->number - 1].brakeS);
        const float apart = Defending(m_duel.move) ? -d - self.rear - rival->front : d - self.front - rival->rear;
        const float maxReach = Defending(m_duel.move) ? v * k_commitTime + 6.0f : v * k_maxCommitTime + 6.0f;
        const bool outOfReach = apart > maxReach;
        // A pass on the straight tucks back into the tow only when the car is
        // actually dropping back. At equal speed it is out of the wake and has
        // no more to gain, but it keeps its line to the braking zone, where
        // the prediction decides (dropping it far from braking just gives the
        // pass up, and the car behind that followed it out does the same).
        const bool stalled = !Defending(m_duel.move) && duelBrake > k_pullOutTime * v && apart > 0.0f &&
                             v - rival->speed < -k_dropBackSpeed && Ahead(m_duel.startS, self.s) > k_laneChangeTime * v;
        if (cleared || outOfReach || stalled || !Racing(*rival) ||
            Ahead(m_duel.startS, self.s) >= Ahead(m_duel.startS, m_duel.corner->end))
            rival = nullptr;
    }
    if (!rival)
        m_duel = {};

    // Set up the next straight from the previous corner's exit, including
    // when the start line lies between the two.
    const TrackCorner* inCorner = m_track->CornerAt(self.s);
    const TrackCorner* corner = rival ? m_duel.corner : next;
    if (!rival && inCorner && Ahead(corner->apex, self.s) <= Ahead(corner->apex, corner->end))
        corner = m_track->NextCorner(corner->end + 1.0f);
    if (m_defended && corner != m_defended)
        m_defended = nullptr;
    if (m_abandoned && corner != m_abandoned)
        m_abandoned = nullptr;
    const Opportunity& o = m_opportunities[corner->number - 1];
    const float toBrake = main.Delta(self.s, o.brakeS);
    const float inside = static_cast<float>(corner->direction);
    const int insideLane = corner->direction > 0 ? 1 : 0;
    const float look = (std::max)(35.0f, 1.25f * v);
    const bool braking = m_brake > 0.05f || toBrake < 0.0f;
    const float lo = StationValue(m_lines->lower, aimS);
    const float hi = StationValue(m_lines->upper, aimS);
    const float mid = 0.5f * (hi + lo);
    const float separation = 2.0f * m_lines->envelope.halfWidth + 0.8f;

    const TrafficCar* front = nullptr;
    const TrafficCar* rear = nullptr;
    // Search up to 1.4 s ahead (so long-corner high-aggression checks see the
    // rival, while normal corners enforce <= 1.0 s below) and 0.65 s behind.
    float gap = (std::max)(22.0f, 1.4f * v), behind = 0.65f * v;
    const bool beside = m_sideCount >= 2;
    bool clearAhead = true; // no car at all (slow, stopped or racing) within k_defendClear ahead
    for (const TrafficCar& car : m_traffic->Cars())
    {
        if (car.vehicle == self.vehicle)
            continue;
        const float d = main.Delta(self.s, car.s);
        const float clear = d - self.front - car.rear;
        if (clear > -1.0f && clear < k_defendClear * (std::max)(v, 10.0f))
            clearAhead = false;
        if (d > gap + self.front + car.rear || -d > behind + self.rear + car.front)
            continue;
        const float aheadGap = d - self.front - car.rear;
        const float rearGap = -d - self.rear - car.front;
        if (!Racing(car) ||
            car.lateral < StationValue(m_lines->lower, car.s) - 0.5f ||
            car.lateral > StationValue(m_lines->upper, car.s) + 0.5f)
            continue;
        if (aheadGap >= 0.0f && aheadGap < gap && car.speed >= 0.7f * (std::min)(v, TargetSpeed(car.s)))
        {
            gap = aheadGap;
            front = &car;
        }
        if (rearGap >= 0.0f && rearGap < behind)
        {
            behind = rearGap;
            rear = &car;
        }
    }
    if (!rival && !front && !rear)
        return;

    plan.corner = corner->number;
    const float closing = front ? v - front->speed : 0.0f;
    const float remaining = gap - std::clamp(closing, -4.0f, 12.0f) * std::clamp(toBrake / v, 0.0f, 3.0f);
    if (front)
        plan.chance = o.quality * Unit(0.85f + 0.08f * closing - remaining / 55.0f);
    const auto commit = [&](const TrafficCar* car, const TrackCorner* targetCorner, const RacingLine* moveLine,
                            RaceMove move, int side, float blendDist) {
        m_duel = { car->vehicle, targetCorner, moveLine, move, self.s, self.lateral, blendDist, side };
        if (!Defending(move))
            m_lastCutback = move == RaceMove::Cutback ? car->vehicle : nullptr;
        rival = car;
    };

    // Where a move into `corner` is decided: overlap at turn-in, lead by exit.
    const float exitSpeed = (std::max)(StationValue(m_speeds, corner->end), 10.0f);
    const Opportunity& after = m_opportunities[corner->number % m_opportunities.size()];
    float exitS = corner->end + k_exitTime * exitSpeed;
    if (after.drop > 1.0f && main.Delta(corner->end, after.brakeS) > 20.0f &&
        main.Delta(after.brakeS, exitS) > 0.0f)
        exitS = after.brakeS;
    const float carLength = self.front + self.rear;
    const float needIn = -(1.0f - k_overlapNeeded) * carLength;
    const float needOut = carLength * (k_exitLead + (k_exitLeadAggressive - k_exitLead) * aggression);

    const bool onApproach = !inCorner && fabsf(LineCurvature(self.s)) < 0.004f;
    const bool late = risk * m_profile.lateBlock > 0.35f;
    // Defend only against a car close enough to threaten AND not dropping back.
    const float defendGap = v * (k_defendTime + 0.12f * m_profile.defence) + 3.0f;
    const float moveDistance = std::clamp(toBrake, 15.0f, (std::max)(15.0f, k_laneChangeTime * v));

    // --- Defence ----------------------------------------------------------------
    // Choose wisely: never ruin exit momentum, never jump onto a line the car
    // cannot brake/stay on track for, and stay on optimal if the attacker
    // cannot realistically complete an inside pass anyway.
    if (!rival && onApproach && !beside && rear && aggression > 0.0f && !m_defended && clearAhead &&
        toBrake < k_defendWindow * v && toBrake > -0.25f * v &&
        o.quality > 0.25f && behind < defendGap && rear->speed >= v - 0.5f)
    {
        // Candidate defensive line: prefer the corner's solved cover line; if
        // none exists, consider the optimal-hugging inside lane only when it
        // preserves corner time and exit momentum.
        const RacingLine* defLine = m_covers[corner->number - 1];
        if (!defLine && m_lanes[0][insideLane])
        {
            const RacingLine* cand = m_lanes[0][insideLane];
            const float optExit = StationValue(m_speeds, corner->end);
            const float candExit = LineSpeed(cand, corner->end);
            const int stCount = static_cast<int>(Ahead(self.s, corner->end) / main.Spacing()) + 2;
            float candOver = 0.0f;
            TimeAlong(cand, -1.0f, self.s, v, stCount, 0.0f, o.slowS, m_timesA, m_speedsA, &candOver);
            TimeAlong(nullptr, -1.0f, self.s, v, stCount, 0.0f, o.slowS, m_timesB, m_speedsB, nullptr);
            if (candOver <= k_maxOverspeed && candExit >= optExit - k_defendMaxExitLoss &&
                m_timesA.back() <= m_timesB.back() + k_defendMaxTimeLoss)
                defLine = cand;
        }
        if (defLine || m_profile.defence < 0.2f || late)
        {
            float defDrop = 0.0f, defSlow = o.slowS;
            const float defBrakeS = defLine ? LineBrakePoint(defLine, *corner, &defDrop, &defSlow) : o.brakeS;
            const float toDefBrake = main.Delta(self.s, defBrakeS);
            const bool tooLate = braking || toDefBrake < k_lastMoveTime * v;
            const bool beaten = behind < 3.0f && inside * (rear->lateral - self.lateral) > 1.2f;
            const float defBlend = std::clamp(toDefBrake, 15.0f, (std::max)(15.0f, k_laneChangeTime * v));

            if (beaten || m_profile.defence < 0.2f)
            {
                // Hold the optimal-hugging outside lane cleanly (preserves
                // momentum and stays on track rather than dumping speed).
                const RacingLine* outLane = m_lanes[0][1 - insideLane];
                if (outLane && CanFollowLine(self, outLane, corner->end, 0.0f, o.slowS, k_aggressiveOverspeed))
                    commit(rear, corner, outLane, RaceMove::Concede, tooLate ? 0 : -corner->direction, moveDistance);
            }
            else if (!tooLate && defLine && (!late || inside * (rear->lateral - self.lateral) > 1.5f))
            {
                // Verify the defender can stay cleanly on track on `defLine`,
                // AND that covering does not ruin exit momentum onto a long
                // straight or waste speed against a non-threatening rival.
                const bool canMakeDef = CanFollowLine(self, defLine, corner->end, 0.0f, defSlow, k_maxOverspeed);
                const float optExit = StationValue(m_speeds, corner->end);
                const float defExit = LineSpeed(defLine, corner->end);
                const bool longExitStraight = o.exitRun > 2.5f * exitSpeed;
                const bool ruinsExit = longExitStraight && (optExit - defExit > k_defendMaxExitLoss);
                bool worthCovering = true;
                if (m_profile.defence < 0.35f && m_lanes[0][insideLane])
                {
                    // If staying on optimal already keeps the attacker from
                    // getting alongside, keep the faster optimal line.
                    float attIn = 0.0f, attOut = 0.0f;
                    PredictPass(self, nullptr, 0.0f, *rear, m_lanes[0][insideLane], corner->start, o.slowS, exitS,
                                &attIn, &attOut, nullptr);
                    // attIn is self's lead over rear; if self stays > 1 car
                    // length ahead at turn-in, no need to compromise our line.
                    if (attIn > carLength * (1.0f - k_overlapNeeded) + 0.5f && attOut > 0.5f * carLength)
                        worthCovering = false;
                }
                if (canMakeDef && !ruinsExit && worthCovering)
                    commit(rear, corner, defLine, RaceMove::Cover, corner->direction,
                           defLine == m_covers[corner->number - 1] ? (std::max)(15.0f, k_laneChangeTime * v) : defBlend);
            }
            else if (late && toBrake < 0.35f * look)
            {
                const RacingLine* blockLine = defLine ? defLine : m_lanes[0][insideLane];
                if (blockLine)
                {
                    const int stCount = static_cast<int>(Ahead(self.s, corner->end) / main.Spacing()) + 2;
                    float blockOver = 0.0f;
                    TimeAlong(blockLine, -1.0f, self.s, v, stCount, 0.0f, defSlow, m_timesA, m_speedsA, &blockOver);
                    if (blockOver <= 1.5f)
                        commit(rear, corner, blockLine, RaceMove::LateBlock, corner->direction, moveDistance);
                }
            }
            if (rival)
                m_defended = corner;
        }
    }

    // --- Attack / Overtake ------------------------------------------------------
    // Cars may initiate an overtake at any point (straight, corner approach, or
    // very long corner) when:
    //  1) They are within 1.0 s (or > 1.0 s ONLY in a very long corner with
    //     high aggression and confirmed stay-on-track confidence);
    //  2) They verify whether the defender is taking the inside or outside line
    //     and target the opposite line;
    //  3) Physics-accurate prediction confirms they stay on track and complete
    //     the overtake without compromising themselves (or at full aggression,
    //     compromise the defender to claim the position).
    if (!rival && front)
    {
        plan.move = RaceMove::Follow;
        if (beside || aggression <= 0.0f || corner == m_abandoned)
            return;

        const float timeGap = gap / (std::max)(v, 5.0f);
        const float towGap = v * k_towTime + 4.0f;
        const bool dive = risk * m_profile.divebomb > 0.35f && o.drop > 7.0f;
        const bool fullAgg = aggression >= k_fullAggression;
        const float cornerArc = Ahead(corner->start, corner->end);
        const bool veryLongCorner = cornerArc >= k_longCornerLength ||
                                    (cornerArc >= 80.0f && corner->angle >= k_longCornerAngle);
        const bool inLongCorner = inCorner != nullptr &&
                                  (Ahead(inCorner->start, inCorner->end) >= k_longCornerLength ||
                                   (Ahead(inCorner->start, inCorner->end) >= 80.0f && inCorner->angle >= k_longCornerAngle)) &&
                                  Ahead(self.s, inCorner->end) >= 60.0f &&
                                  aggression >= k_longCornerAggression;

        // Hard > 1.0 s gate: no overtakes above 1.0 s unless it is a very long
        // corner with high aggression and confirmed on-track confidence.
        const float normalReach = k_commitTime + (k_maxCommitTime - k_commitTime) * Smooth((aggression - 0.45f) / 0.55f);
        const float maxTimeGap = (veryLongCorner && aggression >= k_longCornerAggression)
                                     ? k_longCornerCommitTime
                                     : normalReach;
        const bool close = timeGap <= maxTimeGap && (timeGap <= k_maxCommitTime || (veryLongCorner && aggression >= k_longCornerAggression));

        plan.move = RaceMove::Attack;
        // Pull out once close enough to get alongside: a car closing fast
        // from further back, or one held in the tow by the car ahead (which
        // keeps the closing speed near zero) from the tow gap. Whether it will
        // get by is the prediction's call, with the tow's speed credited.
        const float pullOut = k_pullOutMargin + AttackTimeGap(v) * v + k_pullOutLead * (std::max)(closing, 0.0f);
        const bool inTow = m_held && gap < pullOut;
        const bool straightPass = onApproach && (closing > 0.8f || inTow) && gap < (std::min)(pullOut, k_maxCommitTime * v) &&
                                  fabsf(LineCurvature(self.s)) < 0.003f;
        const bool cornerApproach = onApproach && o.drop >= 2.0f && toBrake > 0.0f &&
                                    toBrake < (dive ? 0.7f : k_pullOutTime) * v;
        const bool canInitiate = (straightPass || cornerApproach || inLongCorner) && close && (!braking || dive);

        if (!canInitiate)
        {
            if (gap > towGap)
                return;
            // Delay the previous apex slightly, then unwind into the tow.
            if (inCorner && inCorner != corner)
            {
                const float progress = Ahead(inCorner->apex, self.s) / (std::max)(Ahead(inCorner->apex, inCorner->end), 1.0f);
                plan.lateral = std::clamp(desiredLateral + inCorner->direction * aggression * (1.0f - Smooth(progress)), lo, hi);
            }
            else if (toBrake > k_pullOutTime * v && fabsf(LineCurvature(aimS)) < 0.003f)
                plan.lateral = std::clamp(desiredLateral + std::clamp(front->lateral - desiredLateral, -1.0f, 1.0f), lo, hi);
            return;
        }

        // Target corner for this evaluation (the current long corner if
        // overtaking mid-corner, otherwise the upcoming corner).
        const TrackCorner* evalCorner = inLongCorner ? inCorner : corner;
        const Opportunity& evalOpp = m_opportunities[evalCorner->number - 1];
        const float evalInside = static_cast<float>(evalCorner->direction);
        const int evalInsideLane = evalCorner->direction > 0 ? 1 : 0;
        const float evalExitSpeed = (std::max)(StationValue(m_speeds, evalCorner->end), 10.0f);
        float evalExitS = evalCorner->end + k_exitTime * evalExitSpeed;
        const Opportunity& evalAfter = m_opportunities[evalCorner->number % m_opportunities.size()];
        if (evalAfter.drop > 1.0f && main.Delta(evalCorner->end, evalAfter.brakeS) > 20.0f &&
            main.Delta(evalAfter.brakeS, evalExitS) > 0.0f)
            evalExitS = evalAfter.brakeS;

        // Verify the defender's line at the reference station (front->s on a
        // straight/mid-corner, or braking zone on corner approach), NOT at aimS.
        const float refS = (cornerApproach && toBrake < 1.5f * v) ? evalOpp.brakeS : front->s;
        const float loRef = StationValue(m_lines->lower, refS);
        const float hiRef = StationValue(m_lines->upper, refS);
        const float frontPred = front->lateral + 0.5f * front->lateralSpeed;
        const float roomInside = evalInside * ((evalInside > 0 ? hiRef : loRef) - frontPred);
        const float roomOutside = evalInside * (frontPred - (evalInside > 0 ? loRef : hiRef));
        // Classify which side the defender is taking: the inside is the line
        // to fight for, so wherever a car's width of it is open the attacker
        // goes there and only goes outside when the defender has shut it.
        //   defenderInside:  no room inside.
        //   defenderOutside: the inside is open.
        const bool defenderInside = roomInside < separation;
        const bool defenderOutside = !defenderInside;

        const RacingLine* insideLine = m_lanes[0][evalInsideLane];
        const RacingLine* outsideLine = m_lanes[0][1 - evalInsideLane];
        const RacingLine* defenderCoverLine = m_covers[evalCorner->number - 1]
                                                  ? m_covers[evalCorner->number - 1]
                                                  : insideLine;
        const float maxAllowedOver = fullAgg ? k_aggressiveOverspeed : k_maxOverspeed;
        const float effectiveNeedOut = fullAgg ? carLength * k_exitLeadAggressive : needOut;

        // --- Straight-line pass (well before braking) ---------------------------
        if (straightPass && !cornerApproach && !inLongCorner && !dive)
        {
            // Take the opposite side of the defender (preferring the upcoming
            // corner's inside when the defender is on the outside).
            const bool tryInside = defenderOutside && roomInside >= separation && insideLine;
            const bool tryOutside = !tryInside && roomOutside >= separation && outsideLine;
            const RacingLine* chosen = tryInside ? insideLine : (tryOutside ? outsideLine : nullptr);
            const RacingLine* rivalLine = tryInside ? outsideLine : defenderCoverLine;
            if (chosen)
            {
                const float checkEnd = evalOpp.brakeS;
                const float towUntil = (std::max)(0.0f, toBrake - k_towEndTime * v);
                float leadBrake = -1e9f, leadExitOpt = -1e9f, leadBrakeSide = -1e9f, leadExit = -1e9f, over = 0.0f;
                // On the straight before overlap, a defender on the outside
                // stays on optimal; only once alongside is it forced onto rivalLine.
                const RacingLine* preOverlapRival = tryInside ? nullptr : defenderCoverLine;
                PredictPass(self, chosen, 0.0f, *front, preOverlapRival, checkEnd, evalOpp.slowS, evalExitS,
                            &leadBrake, &leadExitOpt, &over, k_towBonus, towUntil);
                if (leadBrake >= needIn)
                    PredictPass(self, chosen, 0.0f, *front, rivalLine, checkEnd, evalOpp.slowS, evalExitS,
                                &leadBrakeSide, &leadExit, nullptr, k_towBonus, towUntil);
                else
                    leadExit = leadExitOpt;
                const bool staysOnTrack = over <= maxAllowedOver &&
                                          CanFollowLine(self, chosen, evalCorner->end, 0.0f, evalOpp.slowS, maxAllowedOver);
                // Closing fast: it is going to reach the car whatever it does, so
                // going round only needs to get it alongside by the braking zone.
                const bool completesPass = leadBrake >= effectiveNeedOut ||
                                           (leadBrake >= needIn && (leadExit >= effectiveNeedOut || closing > k_fastClosing));
                // Out of the car's wake it carries speed over it (RaceSpeed): the
                // model times both cars at their own line speeds, so it cannot see
                // that. With the straight long enough for that to bring it
                // alongside before the braking zone, it pulls out and goes for it;
                // the corner is judged when it gets there.
                const float towSurplus = StationValue(m_speeds, self.s) + k_towClose - front->speed;
                const float towRun = toBrake - k_towEndTime * v;
                bool towOk = false;
                if (!(staysOnTrack && completesPass) && towSurplus >= k_towSurplus && towRun > 0.0f)
                {
                    const float towEndS = main.Wrap(self.s + towRun);
                    float leadTow = -1e9f, unused = 0.0f;
                    PredictPass(self, chosen, 0.0f, *front, preOverlapRival, towEndS, evalOpp.slowS, towEndS, &leadTow,
                                &unused, nullptr, k_towBonus, towRun);
                    towOk = leadTow + TowCredit(towSurplus, toBrake, v) >= needIn &&
                            CanFollowLine(self, chosen, towEndS, 0.0f, evalOpp.slowS, k_towPassOverspeed);
                }
                if ((staysOnTrack && completesPass) || towOk)
                {
                    const RaceMove m = tryInside ? RaceMove::Inside : RaceMove::Outside;
                    const int sgn = tryInside ? evalCorner->direction : -evalCorner->direction;
                    commit(front, evalCorner, chosen, m, sgn, (std::max)(18.0f, k_laneChangeTime * v));
                    m_duel.towPass = towOk && !(staysOnTrack && completesPass);
                    plan.passLead = leadExit;
                }
            }
        }
        else
        {
            // --- Corner-entry or very-long-corner overtake ----------------------
            // Strictly take the OPPOSITE side from the defender's line, verify
            // we can stay cleanly on track on that line's OWN braking point,
            // and verify we complete the overtake.
            float inIn = -1e9f, inOut = -1e9f, inOver = 1e9f;
            float outIn = -1e9f, outOut = -1e9f, outOver = 1e9f;
            float cutIn = -1e9f, cutOut = -1e9f, cutOver = 1e9f;
            float inDrop = 0.0f, inSlow = evalOpp.slowS;
            float outDrop = 0.0f, outSlow = evalOpp.slowS;
            const float inBrakeS = insideLine ? LineBrakePoint(insideLine, *evalCorner, &inDrop, &inSlow) : evalOpp.brakeS;
            const float outBrakeS = outsideLine ? LineBrakePoint(outsideLine, *evalCorner, &outDrop, &outSlow) : evalOpp.brakeS;
            const float toInBrake = main.Delta(self.s, inBrakeS);
            const float toOutBrake = main.Delta(self.s, outBrakeS);
            const float judgeInS = inLongCorner ? evalCorner->apex : evalCorner->start;

            bool insideFeasible = false;
            if (defenderOutside && roomInside >= separation && insideLine)
            {
                const bool enoughTime = inLongCorner || toInBrake > k_lastMoveTime * v;
                if (enoughTime || dive)
                {
                    // Until overlap is earned at turn-in, the outside defender
                    // stays on optimal; only if we actually reach overlap do
                    // we judge the corner exit with the defender forced outside.
                    float inOutOpt = -1e9f, inInSide = -1e9f;
                    PredictPass(self, insideLine, 0.0f, *front, nullptr, judgeInS, inSlow, evalExitS,
                                &inIn, &inOutOpt, &inOver);
                    if (inIn >= needIn)
                        PredictPass(self, insideLine, 0.0f, *front, outsideLine, judgeInS, inSlow, evalExitS,
                                    &inInSide, &inOut, nullptr);
                    else
                        inOut = inOutOpt;
                    insideFeasible = inOver <= maxAllowedOver &&
                                     CanFollowLine(self, insideLine, evalCorner->end, 0.0f, inSlow, maxAllowedOver);
                }
            }

            bool outsideFeasible = false;
            bool cutbackFeasible = false;
            const bool canCrossExit = inLongCorner || evalOpp.exitRun >= k_crossoverRunTime * evalExitSpeed;
            if (defenderInside && roomOutside >= separation && outsideLine && !braking && canCrossExit &&
                (inLongCorner || toOutBrake > k_lastMoveTime * v))
            {
                PredictPass(self, outsideLine, 0.0f, *front, defenderCoverLine, judgeInS, outSlow, evalExitS,
                            &outIn, &outOut, &outOver);
                outsideFeasible = outOver <= maxAllowedOver &&
                                  CanFollowLine(self, outsideLine, evalCorner->end, 0.0f, outSlow, maxAllowedOver);
                if (!inLongCorner)
                {
                    PredictPass(self, nullptr, 0.0f, *front, defenderCoverLine, judgeInS, evalOpp.slowS, evalExitS,
                                &cutIn, &cutOut, &cutOver);
                    cutbackFeasible = cutOver <= maxAllowedOver;
                }
            }

            plan.passLead = (std::max)({ inOut, outOut, cutOut });
            const bool insideWorks = insideFeasible && inIn >= needIn && inOut >= effectiveNeedOut;
            const bool outsideWorks = outsideFeasible && outIn >= needIn && outOut >= effectiveNeedOut;
            const bool cutbackWorks = cutbackFeasible && cutOut >= effectiveNeedOut &&
                                      front->vehicle != m_lastCutback && !straightPass;

            // A divebomb is a late-braking move the car can make on its own: its
            // line's own braking point (the latest that still takes the corner,
            // with no overspeed), never one that needs the rival to shed speed.
            if (dive && insideFeasible && defenderOutside && roomInside >= separation && insideLine && timeGap <= 0.85f)
            {
                commit(front, evalCorner, insideLine, RaceMove::Divebomb, evalCorner->direction,
                       std::clamp(toInBrake, 15.0f, (std::max)(15.0f, k_laneChangeTime * v)));
            }
            else if (insideWorks)
            {
                const float blendDist = inLongCorner
                                            ? (std::max)(20.0f, 0.9f * k_laneChangeTime * v)
                                            : std::clamp(toInBrake, 15.0f, (std::max)(15.0f, k_laneChangeTime * v));
                commit(front, evalCorner, insideLine, RaceMove::Inside, evalCorner->direction, blendDist);
                plan.passLead = inOut;
            }
            else if (outsideWorks || cutbackWorks)
            {
                const bool cutback = cutbackWorks && (!outsideWorks || cutOut > outOut);
                const float blendDist = inLongCorner
                                            ? (std::max)(20.0f, 0.9f * k_laneChangeTime * v)
                                            : std::clamp(toOutBrake, 15.0f, (std::max)(15.0f, k_laneChangeTime * v));
                commit(front, evalCorner, cutback ? nullptr : outsideLine,
                       cutback ? RaceMove::Cutback : RaceMove::Outside, -evalCorner->direction, blendDist);
                plan.passLead = cutback ? cutOut : outOut;
            }
        }
    }
    if (!rival)
        return;

    // An outside move gives way to the inside the moment a car's width of it
    // opens (the defender left it, or it was never covered): the inside is
    // fought for at any point while there is time to move across.
    if (!beside && !braking && rival == front && m_duel.move == RaceMove::Outside && m_duel.corner &&
        toBrake > k_lastMoveTime * v)
    {
        const TrackCorner* c = m_duel.corner;
        const int cInsideLane = c->direction > 0 ? 1 : 0;
        const float cInside = static_cast<float>(c->direction);
        const float loRef = StationValue(m_lines->lower, front->s);
        const float hiRef = StationValue(m_lines->upper, front->s);
        const float frontPred = front->lateral + 0.5f * front->lateralSpeed;
        const float roomIn = cInside * ((cInside > 0 ? hiRef : loRef) - frontPred);
        const RacingLine* inLine = m_lanes[0][cInsideLane];
        float inDrop = 0.0f, inSlow = m_opportunities[c->number - 1].slowS;
        if (roomIn >= separation && inLine)
        {
            LineBrakePoint(inLine, *c, &inDrop, &inSlow);
            if (CanFollowLine(self, inLine, c->end, 0.0f, inSlow,
                              aggression >= k_fullAggression ? k_aggressiveOverspeed : k_maxOverspeed))
                commit(front, c, inLine, RaceMove::Inside, c->direction,
                       std::clamp(toBrake, 15.0f, (std::max)(15.0f, k_laneChangeTime * v)));
        }
    }

    // Continuously re-verify a committed attack before braking/overlap:
    //  1) If the defender closed our chosen side before we got alongside, abort;
    //  2) If we can no longer reach overlap or stay within the braking envelope,
    //     drop back cleanly while there is still time.
    if (!beside && !braking && rival == front &&
        (m_duel.move == RaceMove::Inside || m_duel.move == RaceMove::Outside))
    {
        const int evalInsideLane = m_duel.corner->direction > 0 ? 1 : 0;
        const int lane = m_duel.move == RaceMove::Inside ? evalInsideLane : 1 - evalInsideLane;
        const float evalInside = static_cast<float>(m_duel.corner->direction);
        const float refS = front->s;
        const float loRef = StationValue(m_lines->lower, refS);
        const float hiRef = StationValue(m_lines->upper, refS);
        const float frontPred = front->lateral + 0.5f * front->lateralSpeed;
        const float myRoom = m_duel.move == RaceMove::Inside
                                 ? evalInside * ((evalInside > 0 ? hiRef : loRef) - frontPred)
                                 : evalInside * (frontPred - (evalInside > 0 ? loRef : hiRef));
        float leadIn = 0.0f, leadOut = 0.0f, over = 0.0f;
        const Opportunity& duelOpp = m_opportunities[m_duel.corner->number - 1];
        float slow = duelOpp.slowS;
        LineBrakePoint(m_lanes[0][lane], *m_duel.corner, nullptr, &slow);
        // A pass begun on the straight keeps the tow's credit until the braking zone.
        const float towUntil = toBrake > k_pullOutTime * v ? (std::max)(0.0f, toBrake - k_towEndTime * v) : 0.0f;
        // A tow pass is judged where the tow ends, not at a corner that may be a straight away.
        const float towRun = toBrake - k_towEndTime * v;
        const bool towing = m_duel.towPass && towRun > 0.0f;
        const float towEndS = main.Wrap(self.s + (std::max)(towRun, 1.0f));
        // Before overlap, an outside defender stays on optimal; only check
        // against the outside lane once we are judging an outside move.
        const RacingLine* preOverlapRival = m_duel.move == RaceMove::Inside ? nullptr : m_lanes[0][1 - lane];
        PredictPass(self, m_lanes[0][lane], 0.0f, *rival, preOverlapRival, towing ? towEndS : m_duel.corner->start, slow,
                    towing ? towEndS : exitS, &leadIn, &leadOut, &over, k_towBonus, towUntil);
        plan.passLead = leadOut;
        const bool blocked = myRoom < separation - 0.15f;
        const float credit = towing ? TowCredit(StationValue(m_speeds, self.s) + k_towClose - rival->speed, toBrake, v) : 0.0f;
        const float overLimit = aggression >= k_fullAggression ? k_aggressiveOverspeed : k_maxOverspeed;
        const bool cannotStop = !towing && over > overLimit + 0.25f;
        // Far from the braking zone the prediction cannot see what the car will
        // carry out of the tow: only a closed door or an impossible corner
        // ends the pass there, the lead is judged once the braking zone is near.
        const bool judged = toBrake < k_judgeTime * v;
        if (blocked || cannotStop || (judged && leadIn + credit < needIn - 0.5f * carLength))
        {
            m_abandoned = m_duel.corner;
            m_duel = {};
            plan.move = RaceMove::Follow;
            return;
        }
    }

    // A rule-breaker can follow a feint with a second block just as
    // braking starts. Never cross a car which has already drawn alongside,
    // and verify the car can still stay on track.
    if (late && m_duel.move == RaceMove::Cover && !beside && rival == rear &&
        toBrake < 0.2f * look && toBrake > -0.25f * v && inside * (rear->lateral - mid) < -1.0f)
    {
        const RacingLine* blockLine = m_lanes[0][1 - insideLane];
        if (blockLine && CanFollowLine(self, blockLine, corner->end, 0.0f, o.slowS, 0.8f))
            commit(rear, corner, blockLine, RaceMove::LateBlock, -corner->direction, moveDistance);
    }

    plan.move = m_duel.move;
    switch (plan.move)
    {
    // Clean moves never brake past their solved line's 100% physics envelope.
    case RaceMove::Inside:    plan.brakeOffset = 0.0f; break;
    case RaceMove::Outside:   plan.brakeOffset = -0.5f; break;
    case RaceMove::Divebomb:  plan.brakeOffset = 0.0f; break;
    case RaceMove::Cutback:   plan.brakeOffset = -4.0f; break;
    case RaceMove::LateBlock: plan.brakeOffset = 0.0f; break;
    case RaceMove::Concede:   plan.brakeOffset = m_profile.defence < 0.2f ? -1.5f : 0.0f; break;
    default: break;
    }
    plan.brakeOffset *= Unit(o.drop / 10.0f) * Unit(main.Delta(self.s, o.slowS) / look);
}

float AIDriver::RaceSpeed(float s) const
{
    const RacePlan& plan = m_state.race;
    if (m_sideCount >= 2 || plan.move == RaceMove::None || plan.move == RaceMove::Follow ||
        plan.corner <= 0 || plan.corner > static_cast<int>(m_opportunities.size()))
        return LineSpeed(m_follow, s);
    const Opportunity& o = m_opportunities[plan.corner - 1];
    const float speed = LineSpeed(m_follow, s - plan.brakeOffset);
    // Measure remaining distance against the followed line's own braking point
    // so we never hold extra throttle past an earlier-braking lane's brake point.
    const float followBrakeS = m_duel.corner ? LineBrakePoint(m_follow, *m_duel.corner) : o.brakeS;
    const float toBrake = m_track->Main().Delta(s, followBrakeS);
    // Don't lift away the tow or its speed advantage when pulling out.
    // Fade back to the profile well before the followed line's braking zone.
    if (!Defending(plan.move) && toBrake > 0.0f && fabsf(FollowedCurvature(s)) < 0.003f &&
        LineSpeed(m_follow, s + 5.0f) >= speed)
        return speed + 3.0f * Smooth(toBrake / (std::max)(speed, 10.0f));
    if (plan.move != RaceMove::Concede || m_profile.defence >= 0.2f)
        return speed;
    // Only a deliberately yielding driver eases slightly to hand over the apex
    // without dumping momentum.
    const float cornering = toBrake + plan.brakeOffset > 0.0f ? 0.0f :
        Unit((StationValue(m_speeds, o.brakeS) - speed) / (std::max)(o.drop, 1.0f));
    return speed * (1.0f - 0.03f * cornering);
}

float AIDriver::LaneSpeed(float s, float from, float lateral, float speed, float maxReach) const
{
    // The car only reaches `lateral` after the lane change: the stations just
    // ahead are taken at where it is then, not at the lane it is heading for
    // (an inside lane's tight corner would otherwise brake it early on the
    // straight, while it still sits on the outside).
    const float shift = (std::max)(15.0f, k_laneChangeTime * speed);
    const TrackPath& main = m_track->Main();
    const auto& st = main.Stations();
    const int count = static_cast<int>(st.size());
    const float braking = 0.8f * (m_lines->envelope.Valid() ? m_lines->envelope.Brake(speed) : 9.0f);
    const float reach = (std::min)({ speed * speed / (2.0f * braking) + 10.0f, 200.0f, maxReach });
    float cap = 1.0e4f;
    float d = 0.0f;
    for (int n = 0, i = (main.SegmentAt(main.Wrap(s)) + 1) % count; n < count && d <= reach; ++n, i = (i + 1) % count)
    {
        d = Ahead(s, st[i].s);
        // The centreline's curvature at the lateral it has by then: tighter on the inside.
        const float kc = st[i].curvature;
        const float at = from + Smooth((std::min)(d / shift, 1.0f)) * (lateral - from);
        const float scale = 1.0f - kc * at;
        if (scale < 0.2f)
            continue;
        const float lane = fabsf(kc / scale);
        const float line = (std::max)(fabsf(LineCurvature(st[i].s)), 1.0e-3f);
        if (lane < 2.5e-3f || lane <= 1.05f * line)
            continue;
        const float corner = TargetSpeed(st[i].s) * (std::max)(sqrtf(line / lane), 0.65f);
        cap = (std::min)(cap, sqrtf(corner * corner + 2.0f * braking * d));
    }
    return cap;
}

} // namespace SE
