#include "Engine/AI/RacingLine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <nlohmann/json.hpp>
#include "Engine/AI/TrackNav.h"
#include "Engine/Physics/Vehicle/VehicleDesc.h"

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace SE {

namespace {

constexpr float k_g = 9.81f;
constexpr float k_maxSpeed = 120.0f;  // m/s cap on straights
constexpr float k_minSpeed = 2.0f;
constexpr int k_stationsPerControl = 4; // line shape knots every 4 stations (~8 m)
constexpr float k_kerbHeightBucket = 0.02f;
constexpr float k_touchDepth = 0.3f;   // m of an unsettling kerb the outer tire may clip
constexpr float k_wallClearance = 0.3f;
constexpr float k_distanceScale = 2.0e-3f; // weight of the distance term against curvature^2
// Phases by pedal: braking takes more deceleration than lifting off gives (by
// this margin); full throttle takes at least this share of the range from
// lifted off to full throttle; anything in between is partial throttle.
constexpr float k_brakeMargin = 1.0f;    // m/s^2
constexpr float k_fullThrottleShare = 0.9f;
// The suspension rides out height changes shorter than this (m, Gaussian
// sigma): the load from crests and compressions follows the smoothed surface.
constexpr float k_heaveScale = 10.0f;
// Time charged per unit of integral (d curvature / ds)^2 ds (s m): a line
// steered back and forth costs the car more than its curvature alone shows,
// and the quasi-steady profile cannot be gamed by wiggles.
constexpr float k_curvatureRateCost = 100.0f;
constexpr float k_minGain = 1.0e-5f; // s a local change must save to be kept
// The car cannot follow curvature spikes shorter than itself: the cornering
// limit uses the curvature averaged over +-2 stations (weights 1 2 3 2 1).
constexpr int k_curvatureReach = 2;
// A driver holds a pedal phase at least this long; shorter runs merge into a neighbour.
constexpr float k_minPhaseTime = 0.3f; // s
// Lanes: the optimal line's shift for side-by-side running is smoothed over
// 2 * k_laneEase + 1 stations, k_laneEasePasses times.
constexpr int k_laneEase = 12;
constexpr int k_laneEasePasses = 8;
constexpr int k_laneSmooth = 5; // stations either side the lanes are finally eased over (twice)
// Cover lines: held to the inside from this long before the braking point
// (moving over during the second before that) to turn-in, for corners that
// shed at least k_coverMinDrop.
constexpr float k_coverLeadTime = 0.5f;  // s
constexpr float k_coverRampTime = 1.5f;  // s, eased over (a violent switch loses more than it defends)
constexpr float k_coverMinDrop = 3.0f;   // m/s
constexpr float k_coverAfter = 150.0f;   // m past the corner's end the search reshapes the line
constexpr float k_coverMaxCost = 0.4f;   // s a cover may cost over the optimal line
constexpr float k_coverMaxExitLoss = 3.0f; // m/s exit speed a cover may lose at most

struct V3
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
};
V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float Len(V3 a) { return sqrtf(Dot(a, a)); }
V3 FromXM(const DirectX::XMFLOAT3& v) { return { v.x, v.y, v.z }; }

int Wrap(int i, int n) { return ((i % n) + n) % n; }

bool Cancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(std::memory_order_relaxed); }

// --- Speed profile ----------------------------------------------------------

// Quasi-steady speed limit along a line, with incremental re-evaluation after
// a local change of the line (the optimizer's inner loop).
class ProfileEvaluator
{
public:
    ProfileEvaluator(const TrackPath& path, const VehicleEnvelope& e, const SpeedProfileScale& scale = {})
        : m_envelope(e)
    {
        const auto& st = path.Stations();
        m_count = static_cast<int>(st.size());
        m_p.resize(m_count);
        m_r.resize(m_count);
        m_u.resize(m_count);
        m_grip.resize(m_count);
        m_lateralGrip.resize(m_count);
        m_brakeShare.resize(m_count);
        for (int i = 0; i < m_count; ++i)
        {
            m_p[i] = FromXM(st[i].position);
            m_r[i] = FromXM(st[i].right);
            m_u[i] = FromXM(st[i].up);
            m_grip[i] = std::clamp(st[i].grip, 0.1f, 2.0f);
            const float stationGrip = scale.stationGrip.empty() ? 1.0f : scale.stationGrip[i];
            const float stationBraking = scale.stationBraking.empty() ? 1.0f : scale.stationBraking[i];
            m_lateralGrip[i] = scale.grip * stationGrip * m_grip[i];
            m_brakeShare[i] = scale.braking * stationBraking;
        }
        m_n.assign(m_count, 0.0f);
        m_kl.assign(m_count, 0.0f);
        m_kc.assign(m_count, 0.0f);
        m_kv.assign(m_count, 0.0f);
        m_bank.assign(m_count, 0.0f);
        m_along.assign(m_count, 0.0f);
        m_upY.assign(m_count, 1.0f);
        m_ds.assign(m_count, 0.0f);
        m_vlat.assign(m_count, k_maxSpeed);
        m_fwd.assign(m_count, 0.0f);
        m_bwd.assign(m_count, 0.0f);
        m_seg.assign(m_count, 0.0f);
        m_pen.assign(m_count, 0.0);
        m_mechLat = e.MechanicalLateral();
        m_mechBrake = e.MechanicalBrake();
        m_tractionShare = e.TractionShare();
        m_coast0 = e.Coast(0.0f);

        // Vertical curvature of the surface along the track, smoothed to the
        // suspension's scale (independent of the line: a lateral move on a
        // banked surface does not make a compression the car can use).
        std::vector<float> kv(m_count);
        for (int i = 0; i < m_count; ++i)
        {
            const V3 a = m_p[Wrap(i - 1, m_count)], b = m_p[i], c = m_p[(i + 1) % m_count];
            const float la = (std::max)(Len(b - a), 1e-3f), lb = (std::max)(Len(c - b), 1e-3f);
            kv[i] = Dot(((c - b) * (1.0f / lb) - (b - a) * (1.0f / la)) * (2.0f / (la + lb)), m_u[i]);
        }
        const float sigma = k_heaveScale / (std::max)(path.Spacing(), 0.1f);
        const int reach = static_cast<int>(3.0f * sigma) + 1;
        std::vector<float> weights(2 * reach + 1);
        float total = 0.0f;
        for (int k = -reach; k <= reach; ++k)
            total += weights[k + reach] = expf(-0.5f * (k / sigma) * (k / sigma));
        for (int i = 0; i < m_count; ++i)
        {
            float v = 0.0f;
            for (int k = -reach; k <= reach; ++k)
                v += weights[k + reach] * kv[Wrap(i + k, m_count)];
            m_kv[i] = v / total;
        }
    }

    int Count() const { return m_count; }
    float LapTime() const { return static_cast<float>(m_time); }

    // Returns the objective: lap time plus the steering-rate cost.
    double Evaluate(const std::vector<float>& n)
    {
        m_n = n;
        for (int i = 0; i < m_count; ++i)
            UpdateSegment(i);
        for (int i = 0; i < m_count; ++i)
            UpdateCurvature(i);
        for (int i = 0; i < m_count; ++i)
            UpdateLimit(i);
        m_penalty = 0.0;
        for (int i = 0; i < m_count; ++i)
            m_penalty += m_pen[i] = Penalty(i);
        int start = 0;
        for (int i = 1; i < m_count; ++i)
            if (m_vlat[i] < m_vlat[start])
                start = i;
        m_fwd[start] = m_vlat[start];
        for (int k = 1; k < 2 * m_count; ++k)
        {
            const int i = (start + k) % m_count;
            m_fwd[i] = ForwardStep(i);
        }
        m_bwd[start] = m_vlat[start];
        for (int k = 1; k < 2 * m_count; ++k)
        {
            const int i = Wrap(start - k, m_count);
            m_bwd[i] = BackwardStep(i);
        }
        m_time = 0.0;
        for (int i = 0; i < m_count; ++i)
        {
            m_seg[i] = SegmentTime(i);
            m_time += m_seg[i];
        }
        m_journal.clear();
        return m_time + m_penalty;
    }

    // Changes n on stations [first, first + length) (cyclic) and re-evaluates
    // what that affects; Commit keeps it, Revert undoes it.
    double Try(const float* values, int first, int length)
    {
        m_journal.clear();
        m_trialTime = m_time;
        m_trialPenalty = m_penalty;
        for (int k = 0; k < length; ++k)
        {
            const int i = Wrap(first + k, m_count);
            Save(i);
            m_n[i] = values[k];
        }
        // Geometry of the neighbours changes too.
        for (int k = -2; k <= length + 1; ++k)
        {
            const int i = Wrap(first + k, m_count);
            Save(i);
            UpdateSegment(i);
        }
        for (int k = -1; k <= length; ++k)
            UpdateCurvature(Wrap(first + k, m_count));
        for (int k = -1 - k_curvatureReach; k <= length + k_curvatureReach; ++k)
        {
            const int i = Wrap(first + k, m_count);
            Save(i);
            UpdateLimit(i);
        }
        for (int k = -2; k <= length + 1; ++k)
        {
            const int i = Wrap(first + k, m_count);
            m_trialPenalty -= m_pen[i];
            m_pen[i] = Penalty(i);
            m_trialPenalty += m_pen[i];
        }

        // Forward pass from the first changed limit until it merges with the old profile.
        const int changedEnd = length + 1 + k_curvatureReach;
        int k = -1 - k_curvatureReach;
        for (; k < m_count; ++k)
        {
            const int i = Wrap(first + k, m_count);
            Save(i);
            const float old = m_fwd[i];
            m_fwd[i] = ForwardStep(i);
            if (k > changedEnd && m_fwd[i] == old)
                break;
        }
        const int forwardEnd = k;
        k = length + k_curvatureReach;
        for (; k > -m_count; --k)
        {
            const int i = Wrap(first + k, m_count);
            Save(i);
            const float old = m_bwd[i];
            m_bwd[i] = BackwardStep(i);
            if (k < -2 - k_curvatureReach && m_bwd[i] == old)
                break;
        }
        const int backwardEnd = k;
        for (int j = backwardEnd - 1; j <= forwardEnd + 1; ++j)
        {
            const int i = Wrap(first + j, m_count);
            Save(i);
            m_trialTime -= m_seg[i];
            m_seg[i] = SegmentTime(i);
            m_trialTime += m_seg[i];
        }
        return m_trialTime + m_trialPenalty;
    }

    void Commit()
    {
        m_time = m_trialTime;
        m_penalty = m_trialPenalty;
        m_journal.clear();
    }

    void Revert()
    {
        for (auto it = m_journal.rbegin(); it != m_journal.rend(); ++it)
            Restore(*it);
        m_journal.clear();
    }

    float Speed(int i) const { return (std::min)(m_fwd[i], m_bwd[i]); }
    // The cornering limits and the braking for them, without what the engine reaches.
    float Ceiling(int i) const { return m_bwd[i]; }

    // Pedal phases with runs shorter than k_minPhaseTime merged away: into the
    // neighbours when both agree, into braking when it borders braking (trail
    // braking to the apex, or braking slightly earlier), else into the longer one.
    std::vector<LinePhase> Phases() const
    {
        std::vector<LinePhase> phase(m_count);
        std::vector<double> dt(m_count);
        for (int i = 0; i < m_count; ++i)
        {
            phase[i] = Phase(i);
            dt[i] = m_ds[i] / (std::max)(0.5 * (Speed(i) + Speed((i + 1) % m_count)), 0.1);
        }
        struct Run { LinePhase phase; int first, count; double time; };
        std::vector<Run> runs;
        for (;;)
        {
            int start = 0;
            while (start < m_count && phase[start] == phase[Wrap(start - 1, m_count)])
                ++start;
            if (start == m_count)
                break;
            runs.clear();
            for (int k = 0; k < m_count; ++k)
            {
                const int i = (start + k) % m_count;
                if (runs.empty() || runs.back().phase != phase[i])
                    runs.push_back({ phase[i], i, 0, 0.0 });
                runs.back().count += 1;
                runs.back().time += dt[i];
            }
            if (runs.size() < 3)
                break;
            size_t shortest = 0;
            for (size_t r = 1; r < runs.size(); ++r)
                if (runs[r].time < runs[shortest].time)
                    shortest = r;
            if (runs[shortest].time >= k_minPhaseTime)
                break;
            const Run& prev = runs[(shortest + runs.size() - 1) % runs.size()];
            const Run& next = runs[(shortest + 1) % runs.size()];
            LinePhase into = prev.time >= next.time ? prev.phase : next.phase;
            if (prev.phase == next.phase || prev.phase == LinePhase::Brake)
                into = prev.phase;
            else if (next.phase == LinePhase::Brake)
                into = next.phase;
            for (int k = 0; k < runs[shortest].count; ++k)
                phase[(runs[shortest].first + k) % m_count] = into;
        }
        return phase;
    }
    // What the pedals do over segment i: the acceleration the car must make
    // itself (slope removed) against what lifting off and full throttle give.
    LinePhase Phase(int i) const
    {
        const float v0 = Speed(i), v1 = Speed((i + 1) % m_count);
        const float accel = (v1 * v1 - v0 * v0) / (2.0f * m_ds[i]) - m_along[i];
        const float lifted = -m_envelope.Coast(v0);
        if (accel < lifted - k_brakeMargin)
            return LinePhase::Brake;
        const float full = m_envelope.Accel(v0);
        if (full <= lifted)
            return LinePhase::Throttle; // flat out at top speed
        return (accel - lifted) / (full - lifted) >= k_fullThrottleShare ? LinePhase::Throttle : LinePhase::Partial;
    }

private:
    struct Entry
    {
        int i;
        float n, kl, kc, bank, along, upY, ds, vlat, fwd, bwd;
        double seg, pen;
    };

    void Save(int i)
    {
        m_journal.push_back({ i, m_n[i], m_kl[i], m_kc[i], m_bank[i], m_along[i], m_upY[i], m_ds[i], m_vlat[i],
                              m_fwd[i], m_bwd[i], m_seg[i], m_pen[i] });
    }
    void Restore(const Entry& e)
    {
        const int i = e.i;
        m_n[i] = e.n;
        m_kl[i] = e.kl;
        m_kc[i] = e.kc;
        m_bank[i] = e.bank;
        m_along[i] = e.along;
        m_upY[i] = e.upY;
        m_ds[i] = e.ds;
        m_vlat[i] = e.vlat;
        m_fwd[i] = e.fwd;
        m_bwd[i] = e.bwd;
        m_seg[i] = e.seg;
        m_pen[i] = e.pen;
    }

    // Steering-rate cost of segment i (needs the curvature at both ends).
    double Penalty(int i) const
    {
        const double dk = m_kl[(i + 1) % m_count] - m_kl[i];
        return k_curvatureRateCost * dk * dk / m_ds[i];
    }

    V3 Q(int i) const { return m_p[i] + m_r[i] * m_n[i]; }

    // Segment i -> i+1 length.
    void UpdateSegment(int i) { m_ds[i] = (std::max)(Len(Q((i + 1) % m_count) - Q(i)), 1e-3f); }

    // Curvature, banking and gradient at station i (needs the lengths of segments i-1 and i).
    void UpdateCurvature(int i)
    {
        const int a = Wrap(i - 1, m_count), b = (i + 1) % m_count;
        const V3 qa = Q(a), q = Q(i), qb = Q(b);
        const float la = m_ds[a], lb = m_ds[i];
        const V3 ta = (q - qa) * (1.0f / la), tb = (qb - q) * (1.0f / lb);
        const V3 k = (tb - ta) * (2.0f / (la + lb));
        V3 t = ta + tb;
        t = t * (1.0f / (std::max)(Len(t), 1e-6f));
        m_kl[i] = Dot(k, m_r[i]);
        m_bank[i] = k_g * m_r[i].y;
        m_along[i] = -k_g * t.y;
        m_upY[i] = m_u[i].y;
    }

    // The curvature the car corners on at station i (averaged over its length)
    // and the cornering speed limit there (needs the raw curvature of the
    // stations within k_curvatureReach).
    void UpdateLimit(int i)
    {
        float sum = 0.0f, weights = 0.0f;
        for (int k = -k_curvatureReach; k <= k_curvatureReach; ++k)
        {
            const float w = static_cast<float>(k_curvatureReach + 1 - abs(k));
            sum += w * m_kl[Wrap(i + k, m_count)];
            weights += w;
        }
        m_kc[i] = sum / weights;

        float v = k_maxSpeed;
        const float kl = fabsf(m_kc[i]);
        if (kl > 1e-6f)
        {
            const float sign = m_kc[i] > 0.0f ? 1.0f : -1.0f;
            for (int it = 0; it < 8; ++it)
            {
                const float rhs = (LateralCap(i, v) - sign * m_bank[i]) / kl;
                const float nv = rhs > 0.0f ? (std::min)(sqrtf(rhs), k_maxSpeed) : k_minSpeed;
                if (fabsf(nv - v) < 0.01f)
                {
                    v = nv;
                    break;
                }
                v = nv;
            }
        }
        m_vlat[i] = (std::max)(v, k_minSpeed);
    }

    float LoadFactor(int i, float v) const { return std::clamp(m_upY[i] + v * v * m_kv[i] / k_g, 0.1f, 3.0f); }
    float LateralCap(int i, float v) const
    {
        return (std::max)(m_lateralGrip[i] *
                          (m_mechLat * powf(LoadFactor(i, v), m_envelope.loadExponent) +
                           (m_envelope.Lateral(v) - m_mechLat)), 0.5f);
    }
    // Share of the tires left for the longitudinal force after cornering.
    float Ellipse(int i, float v, float cap) const
    {
        const float ay = v * v * m_kc[i] + m_bank[i];
        const float r = (std::min)(fabsf(ay) / cap, 1.0f);
        return sqrtf(1.0f - r * r);
    }
    // Induced cornering drag from tire slip angles along the direction of motion.
    float CornerDrag(int i, float v, float cap) const
    {
        const float ay = fabsf(v * v * m_kc[i] + m_bank[i]);
        const float r = (std::min)(ay / cap, 1.0f);
        return ay * r * m_envelope.cornerDrag;
    }

    float ForwardStep(int i) const
    {
        const int a = Wrap(i - 1, m_count);
        const float v0 = m_fwd[a];
        const float cap = LateralCap(a, v0);
        const float cornerDrag = CornerDrag(a, v0, cap);
        const float aeroDrag = (std::max)(m_envelope.Coast(v0) - m_coast0, 0.0f);
        // Lateral(v) was measured holding steady speed on the skidpad, so at
        // r = 1 the car can still hold speed (tire net accel >= 0) unless the
        // engine itself cannot overcome aero + cornering drag.
        const float tire = (std::max)(cap * Ellipse(a, v0, cap) * m_tractionShare - aeroDrag - cornerDrag, 0.0f);
        const float engine = m_envelope.Accel(v0) - cornerDrag;
        const float accel = (std::min)(engine, tire) + m_along[a];
        const float v1 = sqrtf((std::max)(v0 * v0 + 2.0f * m_ds[a] * accel, k_minSpeed * k_minSpeed));
        return (std::min)(v1, m_vlat[i]);
    }

    float BackwardStep(int i) const
    {
        const int b = (i + 1) % m_count;
        const float v1 = m_bwd[b];
        const float cap = LateralCap(b, v1);
        const float f = LoadFactor(b, v1);
        const float aeroDrag = (std::max)(m_envelope.Coast(v1) - m_coast0, 0.0f);
        const float mechTire = (std::max)(m_mechBrake - m_coast0, 0.0f);
        const float downforceTire = (std::max)(m_envelope.Brake(v1) - aeroDrag - m_mechBrake, 0.0f);
        const float tireBrake = m_grip[b] * (mechTire * powf(f, m_envelope.loadExponent) + downforceTire);
        const float brakeCap = (std::max)(m_brakeShare[b] * (tireBrake + aeroDrag + m_coast0), 0.5f);
        const float decel = (std::max)(brakeCap * Ellipse(b, v1, cap) + CornerDrag(b, v1, cap) - m_along[b], 0.1f);
        const float v0 = sqrtf(v1 * v1 + 2.0f * m_ds[i] * decel);
        return (std::min)(v0, m_vlat[i]);
    }

    double SegmentTime(int i) const
    {
        const float v = Speed(i) + Speed((i + 1) % m_count);
        return 2.0 * m_ds[i] / (std::max)(v, 0.1f);
    }

    const VehicleEnvelope& m_envelope;
    int m_count = 0;
    std::vector<V3> m_p, m_r, m_u;
    std::vector<float> m_grip, m_lateralGrip, m_brakeShare, m_n, m_kl, m_kc, m_kv, m_bank, m_along, m_upY, m_ds, m_vlat, m_fwd, m_bwd;
    std::vector<double> m_seg, m_pen;
    std::vector<Entry> m_journal;
    double m_time = 0.0, m_trialTime = 0.0, m_penalty = 0.0, m_trialPenalty = 0.0;
    float m_mechLat = 0.0f, m_mechBrake = 0.0f, m_tractionShare = 0.5f, m_coast0 = 0.0f;
};

// --- Line shape: cubic B-spline over control offsets --------------------------

struct Basis
{
    int first; // control index of the first weight (unwrapped)
    float w[4];
};

class Spline
{
public:
    Spline(int stations, int controls) : m_stations(stations), m_controls(controls), m_basis(stations)
    {
        for (int i = 0; i < stations; ++i)
        {
            const float u = static_cast<float>(i) * controls / stations;
            const int j = static_cast<int>(floorf(u));
            const float t = u - j, t2 = t * t, t3 = t2 * t;
            Basis& b = m_basis[i];
            b.first = j - 1;
            b.w[0] = (1.0f - t) * (1.0f - t) * (1.0f - t) / 6.0f;
            b.w[1] = (3.0f * t3 - 6.0f * t2 + 4.0f) / 6.0f;
            b.w[2] = (-3.0f * t3 + 3.0f * t2 + 3.0f * t + 1.0f) / 6.0f;
            b.w[3] = t3 / 6.0f;
        }
    }
    int Controls() const { return m_controls; }
    int Stations() const { return m_stations; }
    const Basis& At(int station) const { return m_basis[station]; }
    float Value(const std::vector<float>& c, int station) const
    {
        const Basis& b = m_basis[station];
        float v = 0.0f;
        for (int k = 0; k < 4; ++k)
            v += b.w[k] * c[Wrap(b.first + k, m_controls)];
        return v;
    }
    // Stations whose value depends on controls [lo, hi] (unwrapped; may extend past the ends).
    void StationRange(int lo, int hi, int& first, int& length) const
    {
        const float perControl = static_cast<float>(m_stations) / m_controls;
        // One station of slack on each side: recomputing an unaffected station is harmless.
        first = static_cast<int>(floorf((lo - 2) * perControl)) - 1;
        const int last = static_cast<int>(ceilf((hi + 2) * perControl)) + 1;
        length = (std::min)(last - first + 1, m_stations);
    }

private:
    int m_stations, m_controls;
    std::vector<Basis> m_basis;
};

// --- Banded cyclic box QP ---------------------------------------------------------

// Symmetric matrix coupling indices within `band` of each other, cyclically.
struct CyclicBand
{
    int size = 0, band = 0;
    std::vector<double> values; // (2 band + 1) per row
    CyclicBand(int n, int b) : size(n), band(b), values(static_cast<size_t>(n) * (2 * b + 1), 0.0) {}
    int Offset(int a, int b) const
    {
        int d = b - a;
        if (d > size / 2) d -= size;
        if (d < -size / 2) d += size;
        return d;
    }
    double At(int a, int b) const
    {
        const int d = Offset(a, b);
        return d < -band || d > band ? 0.0 : values[static_cast<size_t>(a) * (2 * band + 1) + d + band];
    }
    void Add(int a, int b, double v)
    {
        const int d = Offset(a, b);
        values[static_cast<size_t>(a) * (2 * band + 1) + d + band] += v;
    }
};

// Banded Cholesky (half bandwidth p) of a dense-stored band; L(i, i-d) at l[i*(p+1)+d].
bool BandCholesky(int n, int p, std::vector<double>& l)
{
    for (int i = 0; i < n; ++i)
        for (int d = (std::min)(p, i); d >= 0; --d)
        {
            const int j = i - d;
            double s = l[static_cast<size_t>(i) * (p + 1) + d];
            const int kStart = (std::max)(i - p, j - p) < 0 ? 0 : (std::max)(i - p, j - p);
            for (int k = kStart; k < j; ++k)
                s -= l[static_cast<size_t>(i) * (p + 1) + (i - k)] * l[static_cast<size_t>(j) * (p + 1) + (j - k)];
            if (d == 0)
            {
                if (s <= 0.0)
                    return false;
                l[static_cast<size_t>(i) * (p + 1)] = sqrt(s);
            }
            else
                l[static_cast<size_t>(i) * (p + 1) + d] = s / l[static_cast<size_t>(j) * (p + 1)];
        }
    return true;
}

void BandSolve(int n, int p, const std::vector<double>& l, double* x)
{
    for (int i = 0; i < n; ++i)
    {
        double s = x[i];
        for (int k = (std::max)(0, i - p); k < i; ++k)
            s -= l[static_cast<size_t>(i) * (p + 1) + (i - k)] * x[k];
        x[i] = s / l[static_cast<size_t>(i) * (p + 1)];
    }
    for (int i = n - 1; i >= 0; --i)
    {
        double s = x[i];
        for (int k = i + 1; k <= (std::min)(n - 1, i + p); ++k)
            s -= l[static_cast<size_t>(k) * (p + 1) + (k - i)] * x[k];
        x[i] = s / l[static_cast<size_t>(i) * (p + 1)];
    }
}

bool DenseSolve(int n, std::vector<double>& a, double* x)
{
    for (int i = 0; i < n; ++i)
        for (int j = 0; j <= i; ++j)
        {
            double s = a[static_cast<size_t>(i) * n + j];
            for (int k = 0; k < j; ++k)
                s -= a[static_cast<size_t>(i) * n + k] * a[static_cast<size_t>(j) * n + k];
            if (i == j)
            {
                if (s <= 0.0)
                    return false;
                a[static_cast<size_t>(i) * n + i] = sqrt(s);
            }
            else
                a[static_cast<size_t>(i) * n + j] = s / a[static_cast<size_t>(j) * n + j];
        }
    for (int i = 0; i < n; ++i)
    {
        double s = x[i];
        for (int k = 0; k < i; ++k)
            s -= a[static_cast<size_t>(i) * n + k] * x[k];
        x[i] = s / a[static_cast<size_t>(i) * n + i];
    }
    for (int i = n - 1; i >= 0; --i)
    {
        double s = x[i];
        for (int k = i + 1; k < n; ++k)
            s -= a[static_cast<size_t>(k) * n + i] * x[k];
        x[i] = s / a[static_cast<size_t>(i) * n + i];
    }
    return true;
}

// Solves H[F,F] x = r over the free indices: the ones before the last `band`
// original indices form a band, the rest a dense border (Schur complement).
bool SolveFree(const CyclicBand& h, const std::vector<int>& free, std::vector<double>& rhs)
{
    const int n = static_cast<int>(free.size());
    const int p = h.band;
    int na = 0;
    while (na < n && free[na] < h.size - p)
        ++na;
    const int nb = n - na;

    std::vector<double> l(static_cast<size_t>(na) * (p + 1), 0.0);
    for (int i = 0; i < na; ++i)
        for (int d = 0; d <= (std::min)(p, i); ++d)
            l[static_cast<size_t>(i) * (p + 1) + d] = h.At(free[i], free[i - d]);
    if (!BandCholesky(na, p, l))
        return false;
    if (nb == 0)
    {
        BandSolve(na, p, l, rhs.data());
        return true;
    }
    // Y = A^-1 C, S = D - C^T Y.
    std::vector<double> y(static_cast<size_t>(nb) * na);
    for (int b = 0; b < nb; ++b)
    {
        double* col = &y[static_cast<size_t>(b) * na];
        for (int i = 0; i < na; ++i)
            col[i] = h.At(free[i], free[na + b]);
        BandSolve(na, p, l, col);
    }
    std::vector<double> s(static_cast<size_t>(nb) * nb);
    for (int a = 0; a < nb; ++a)
        for (int b = 0; b < nb; ++b)
        {
            double v = h.At(free[na + a], free[na + b]);
            const double* col = &y[static_cast<size_t>(b) * na];
            for (int i = 0; i < na; ++i)
                v -= h.At(free[i], free[na + a]) * col[i];
            s[static_cast<size_t>(a) * nb + b] = v;
        }
    std::vector<double> ra(rhs.begin(), rhs.begin() + na);
    BandSolve(na, p, l, ra.data()); // A^-1 r_a
    std::vector<double> xb(nb);
    for (int a = 0; a < nb; ++a)
    {
        double v = rhs[na + a];
        for (int i = 0; i < na; ++i)
            v -= h.At(free[i], free[na + a]) * ra[i];
        xb[a] = v;
    }
    if (!DenseSolve(nb, s, xb.data()))
        return false;
    for (int i = 0; i < na; ++i)
    {
        double v = ra[i];
        for (int b = 0; b < nb; ++b)
            v -= y[static_cast<size_t>(b) * na + i] * xb[b];
        rhs[i] = v;
    }
    for (int b = 0; b < nb; ++b)
        rhs[na + b] = xb[b];
    return true;
}

// min 1/2 x'Hx + f'x subject to lo <= x <= hi (primal-dual active set).
bool SolveBoxQP(const CyclicBand& h, const std::vector<double>& f, const std::vector<float>& lo,
                const std::vector<float>& hi, std::vector<float>& x)
{
    const int n = h.size;
    std::vector<double> g(n);
    std::vector<int8_t> state(n, 0), previous(n, 2); // -1 at lower, 1 at upper, 0 free
    for (int iteration = 0; iteration < 60; ++iteration)
    {
        for (int i = 0; i < n; ++i)
        {
            double v = f[i];
            for (int d = -h.band; d <= h.band; ++d)
                v += h.values[static_cast<size_t>(i) * (2 * h.band + 1) + d + h.band] * x[Wrap(i + d, n)];
            g[i] = v;
        }
        bool changed = false;
        for (int i = 0; i < n; ++i)
        {
            const double c = 1.0 / h.At(i, i);
            const double trial = x[i] - c * g[i];
            state[i] = trial < lo[i] ? -1 : trial > hi[i] ? 1 : 0;
            changed = changed || state[i] != previous[i];
        }
        if (!changed)
            return true;
        previous = state;
        std::vector<int> freeIdx;
        for (int i = 0; i < n; ++i)
        {
            if (state[i] < 0) x[i] = lo[i];
            else if (state[i] > 0) x[i] = hi[i];
            else freeIdx.push_back(i);
        }
        std::vector<double> rhs(freeIdx.size());
        for (size_t k = 0; k < freeIdx.size(); ++k)
        {
            const int i = freeIdx[k];
            double v = -f[i];
            for (int d = -h.band; d <= h.band; ++d)
            {
                const int j = Wrap(i + d, n);
                if (state[j] != 0)
                    v -= h.values[static_cast<size_t>(i) * (2 * h.band + 1) + d + h.band] * x[j];
            }
            rhs[k] = v;
        }
        if (!freeIdx.empty() && !SolveFree(h, freeIdx, rhs))
            return false;
        for (size_t k = 0; k < freeIdx.size(); ++k)
            x[freeIdx[k]] = std::clamp(static_cast<float>(rhs[k]), lo[freeIdx[k]], hi[freeIdx[k]]);
    }
    return true; // not converged: the last iterate is feasible
}

// Weighted curvature^2 + distance^2 line through the corridor, as controls.
bool SolveShape(const TrackPath& path, const Spline& spline, const std::vector<float>& lo,
                const std::vector<float>& hi, float distanceWeight, std::vector<float>& controls)
{
    const auto& st = path.Stations();
    const int n = spline.Stations(), m = spline.Controls();
    const float h = path.Spacing();
    const double w2 = (1.0 - distanceWeight) / (h * h * h * h);
    const double w1 = distanceWeight * k_distanceScale / (h * h);

    // Terms are sums over stations of |g + sum_j G_j c_j|^2.
    struct Term { int control; V3 coeff; };
    std::vector<Term> terms;
    const auto addStation = [&](int i, float scale) {
        const Basis& b = spline.At(i);
        const V3 r = FromXM(st[i].right);
        for (int k = 0; k < 4; ++k)
            terms.push_back({ Wrap(b.first + k, m), r * (scale * b.w[k]) });
    };
    CyclicBand H(m, 0);
    {
        // Band: the widest control span of one station term.
        int band = 0;
        for (int i = 0; i < n; ++i)
        {
            const int a = spline.At(Wrap(i - 1, n)).first, b = spline.At((i + 1) % n).first + 3;
            band = (std::max)(band, (b - a + m) % m);
        }
        H = CyclicBand(m, (std::min)(band, m / 2 - 1));
    }
    std::vector<double> f(m, 0.0);
    const auto accumulate = [&](V3 g, double weight) {
        // Merge duplicate controls first.
        std::map<int, V3> merged;
        for (const Term& t : terms)
            merged[t.control] = merged[t.control] + t.coeff;
        for (const auto& [j, cj] : merged)
        {
            f[j] += weight * Dot(cj, g);
            for (const auto& [k, ck] : merged)
                H.Add(j, k, weight * Dot(cj, ck));
        }
    };
    for (int i = 0; i < n; ++i)
    {
        const int a = Wrap(i - 1, n), b = (i + 1) % n;
        const V3 pa = FromXM(st[a].position), p = FromXM(st[i].position), pb = FromXM(st[b].position);
        terms.clear();
        addStation(a, 1.0f);
        addStation(i, -2.0f);
        addStation(b, 1.0f);
        accumulate(pb - p * 2.0f + pa, w2);
        if (w1 > 0.0)
        {
            terms.clear();
            addStation(b, 1.0f);
            addStation(i, -1.0f);
            accumulate(pb - p, w1);
        }
    }
    double meanDiagonal = 0.0;
    for (int j = 0; j < m; ++j)
        meanDiagonal += H.At(j, j) / m;
    for (int j = 0; j < m; ++j)
        H.Add(j, j, 1e-6 * meanDiagonal);

    controls.assign(m, 0.0f);
    for (int j = 0; j < m; ++j)
        controls[j] = std::clamp(0.0f, lo[j], hi[j]);
    return SolveBoxQP(H, f, lo, hi, controls);
}

// --- Bounds -------------------------------------------------------------------------

float Reach(const TrackSide& side, const KerbClass* kerb, const VehicleEnvelope& e, float margin)
{
    const float wheelOuter = e.halfTrack + e.tireHalfWidth;
    float reach = side.legal - wheelOuter; // outer tire edge on the line
    if (side.kerb.Present() && kerb)
    {
        switch (kerb->response.use)
        {
        case KerbUse::Ride:
            // Outer wheels on the kerb; the inner tire still touches the line.
            reach = (std::min)(side.kerb.outer - wheelOuter, side.legal + e.halfTrack);
            break;
        case KerbUse::Touch:
            reach = (std::min)(side.kerb.inner + k_touchDepth, side.kerb.outer) - wheelOuter;
            break;
        case KerbUse::Avoid:
            reach = side.kerb.inner - wheelOuter;
            break;
        }
        reach = (std::max)(reach, (std::min)(side.legal, side.kerb.inner) - wheelOuter);
    }
    reach = (std::min)(reach, side.drivable - e.halfWidth - 0.1f);
    if (side.wall < TrackSide::k_noWall)
        reach = (std::min)(reach, side.wall - e.halfWidth - k_wallClearance);
    return reach - margin;
}

int KerbBucket(float height) { return static_cast<int>(floorf(height / k_kerbHeightBucket + 0.5f)); }

uint64_t Fnv(const void* data, size_t size, uint64_t hash)
{
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}
template <typename T>
uint64_t FnvValue(const T& value, uint64_t hash) { return Fnv(&value, sizeof(T), hash); }

// Minimum time by local search: smooth bumps of several widths on the controls
// [from, from + span) (cyclic), each kept when the objective gets lower.
// `evaluator` holds the profile of `controls`, whose objective is `best`.
// False when cancelled.
bool Improve(const Spline& spline, const std::vector<float>& lower, const std::vector<float>& upper,
             const std::vector<float>& clo, const std::vector<float>& chi, int from, int span, int maxEvaluations,
             double best, ProfileEvaluator& evaluator, std::vector<float>& controls, const std::atomic<bool>* cancel)
{
    const int n = spline.Stations(), m = spline.Controls();
    span = (std::min)(span, m);
    int evaluations = 1; // the caller's evaluation of the start
    std::vector<float> trial(m), values;
    for (float step : { 0.4f, 0.2f, 0.1f, 0.05f })
    {
        for (int sweep = 0; sweep < 6 && evaluations < maxEvaluations; ++sweep)
        {
            const double sweepStart = best;
            for (int width : { 8, 4, 2, 0 })
                for (int jj = 0; jj < span && evaluations < maxEvaluations; ++jj)
                {
                    const int j = Wrap(from + jj, m);
                    if ((jj & 63) == 0 && Cancelled(cancel))
                        return false;
                    for (float sign : { 1.0f, -1.0f })
                    {
                        bool moved = false;
                        for (int k = -width; k <= width; ++k)
                        {
                            const int c = Wrap(j + k, m);
                            const float weight = 1.0f - static_cast<float>(abs(k)) / (width + 1);
                            trial[c] = std::clamp(controls[c] + sign * step * weight, clo[c], chi[c]);
                            moved = moved || trial[c] != controls[c];
                        }
                        if (!moved)
                            continue;
                        int first = 0, length = 0;
                        spline.StationRange(j - width, j + width, first, length);
                        values.resize(length);
                        for (int k = -width; k <= width; ++k)
                            std::swap(trial[Wrap(j + k, m)], controls[Wrap(j + k, m)]);
                        for (int k = 0; k < length; ++k)
                        {
                            const int i = Wrap(first + k, n);
                            values[k] = std::clamp(spline.Value(controls, i), lower[i], upper[i]);
                        }
                        const double time = evaluator.Try(values.data(), first, length);
                        ++evaluations;
                        if (time < best - k_minGain)
                        {
                            evaluator.Commit();
                            best = time;
                            break;
                        }
                        evaluator.Revert();
                        for (int k = -width; k <= width; ++k)
                            std::swap(trial[Wrap(j + k, m)], controls[Wrap(j + k, m)]);
                    }
                }
            if (sweepStart - best < 1e-3f)
                break;
        }
    }
    return true;
}

// Per control, the bounds of the stations around it (the spline stays within
// the station bounds near each control).
void ControlBounds(int n, int m, const std::vector<float>& lower, const std::vector<float>& upper,
                   std::vector<float>& clo, std::vector<float>& chi)
{
    clo.resize(m);
    chi.resize(m);
    for (int j = 0; j < m; ++j)
    {
        float lo = -1e9f, hi = 1e9f;
        const float centre = static_cast<float>(j) * n / m;
        const float halfSpan = 1.5f * n / m;
        for (int i = static_cast<int>(floorf(centre - halfSpan)); i <= static_cast<int>(ceilf(centre + halfSpan)); ++i)
        {
            lo = (std::max)(lo, lower[Wrap(i, n)]);
            hi = (std::min)(hi, upper[Wrap(i, n)]);
        }
        if (lo > hi)
            lo = hi = 0.5f * (lo + hi);
        clo[j] = lo;
        chi[j] = hi;
    }
}

float SampleStations(const TrackPath& path, const std::vector<float>& values, float s)
{
    const auto& st = path.Stations();
    if (values.size() != st.size() || st.empty())
        return 0.0f;
    s = path.Wrap(s);
    const int count = static_cast<int>(st.size());
    const int i = path.SegmentAt(s);
    const int j = (i + 1) % count;
    float length = st[j].s - st[i].s;
    if (length <= 0.0f)
        length += path.Length();
    const float t = length > 0.0f ? std::clamp((s - st[i].s) / length, 0.0f, 1.0f) : 0.0f;
    return values[i] + (values[j] - values[i]) * t;
}

} // namespace

float RacingLine::LateralAt(const TrackPath& path, float s) const { return SampleStations(path, lateral, s); }
float RacingLine::SpeedAt(const TrackPath& path, float s) const { return SampleStations(path, speed, s); }

const RacingLine* RacingLineSet::Find(const std::string& name) const
{
    for (const RacingLine& line : lines)
        if (line.name == name)
            return &line;
    return nullptr;
}

const RacingLine* RacingLineSet::Lane(int count, int index) const
{
    return Find("lane" + std::to_string(count) + "_" + std::to_string(index));
}

const RacingLine* RacingLineSet::Cover(int number) const
{
    return Find("cover" + std::to_string(number));
}

float CornerBrakePoint(const TrackPath& main, const TrackCorner& corner, const std::vector<float>& speed,
                       float* drop, float* slowestS)
{
    const auto& st = main.Stations();
    const int count = static_cast<int>(st.size());
    const float span = main.Wrap(corner.end - corner.start);
    int slowest = (main.SegmentAt(main.Wrap(corner.start)) + 1) % count; // first station inside
    for (int n = 0, i = slowest; n < count && main.Wrap(st[i].s - corner.start) <= span; ++n, i = (i + 1) % count)
        if (speed[i] < speed[slowest])
            slowest = i;
    // Walk back up to 200 m for the highest approach speed before `slowest`,
    // allowing small flat spots over crests and hills without stopping early
    // (stops once the speed drops well below the peak seen).
    int peak = slowest;
    float walked = 0.0f;
    for (int n = 0, i = slowest; n < count / 2 && walked < 200.0f; ++n)
    {
        const int j = (i + count - 1) % count;
        walked += main.Wrap(st[i].s - st[j].s);
        if (speed[j] > speed[peak] + 0.05f)
            peak = j;
        else if (peak != slowest && speed[j] < speed[peak] - 1.5f)
            break;
        i = j;
    }
    *drop = speed[peak] - speed[slowest];
    *slowestS = st[slowest].s;
    return *drop > 1.0f ? st[peak].s : main.Wrap(corner.start - 40.0f);
}

const char* LinePhaseName(LinePhase phase)
{
    switch (phase)
    {
    case LinePhase::Throttle: return "throttle";
    case LinePhase::Partial: return "partial";
    case LinePhase::Brake: return "brake";
    }
    return "throttle";
}

float ComputeSpeedProfile(const TrackPath& main, const std::vector<float>& lateral, const VehicleEnvelope& envelope,
                          std::vector<float>* speed, std::vector<LinePhase>* phase, const SpeedProfileScale& scale)
{
    ProfileEvaluator evaluator(main, envelope, scale);
    evaluator.Evaluate(lateral);
    const float time = evaluator.LapTime();
    if (speed)
    {
        speed->resize(lateral.size());
        for (int i = 0; i < evaluator.Count(); ++i)
            (*speed)[i] = evaluator.Speed(i);
    }
    if (phase)
        *phase = evaluator.Phases();
    return time;
}

std::vector<float> ComputeSpeedCeiling(const TrackPath& main, const std::vector<float>& lateral,
                                       const VehicleEnvelope& envelope, const SpeedProfileScale& scale)
{
    ProfileEvaluator evaluator(main, envelope, scale);
    evaluator.Evaluate(lateral);
    std::vector<float> ceiling(lateral.size());
    for (int i = 0; i < evaluator.Count(); ++i)
        ceiling[i] = evaluator.Ceiling(i);
    return ceiling;
}

bool ComputeRacingLines(const TrackNav& track, const SurfaceTable& surfaces, const VehicleDesc& desc,
                        const VehicleEnvelope& envelope, const RacingLineOptions& options, RacingLineSet& out,
                        std::string* error, const std::atomic<bool>* cancel)
{
    const auto started = std::chrono::steady_clock::now();
    const TrackPath& main = track.Main();
    const auto fail = [&](const std::string& message) {
        if (error)
            *error = message;
        return false;
    };
    if (!main.Closed() || main.Stations().size() < 16)
        return fail("the main loop is too short");
    if (!envelope.Valid())
        return fail("invalid vehicle envelope");
    const auto& st = main.Stations();
    const int n = static_cast<int>(st.size());
    out.lines.clear();
    out.kerbs.clear();
    out.envelope = envelope;

    // Kerb classes: every (surface, height) met, crossed once in simulation.
    std::map<std::pair<SurfaceId, int>, std::vector<float>> widths;
    for (const TrackStation& station : st)
        for (const TrackSide& side : station.sides)
            if (side.kerb.Present())
                widths[{ side.kerb.surface, KerbBucket(side.kerb.height) }].push_back(side.kerb.outer - side.kerb.inner);
    std::map<std::pair<SurfaceId, int>, size_t> kerbIndex;
    for (auto& [key, list] : widths)
    {
        if (Cancelled(cancel))
            return fail("cancelled");
        std::nth_element(list.begin(), list.begin() + list.size() / 2, list.end());
        KerbClass kerb;
        kerb.surface = key.first;
        kerb.height = key.second * k_kerbHeightBucket;
        kerb.width = (std::min)(list[list.size() / 2], 2.0f);
        kerb.stations = static_cast<int>(list.size());
        kerb.response = AssessKerb(desc, surfaces.Get(kerb.surface), kerb.height, kerb.width);
        kerbIndex[key] = out.kerbs.size();
        out.kerbs.push_back(kerb);
    }
    const auto kerbFor = [&](const TrackSide& side) -> const KerbClass* {
        if (!side.kerb.Present())
            return nullptr;
        const auto it = kerbIndex.find({ side.kerb.surface, KerbBucket(side.kerb.height) });
        return it == kerbIndex.end() ? nullptr : &out.kerbs[it->second];
    };

    out.lower.resize(n);
    out.upper.resize(n);
    for (int i = 0; i < n; ++i)
    {
        const TrackSide& left = st[i].Side(TrackSideIndex::Left);
        const TrackSide& right = st[i].Side(TrackSideIndex::Right);
        float lo = -Reach(left, kerbFor(left), envelope, options.margin);
        float hi = Reach(right, kerbFor(right), envelope, options.margin);
        if (lo > hi)
            lo = hi = 0.5f * (lo + hi);
        out.lower[i] = lo;
        out.upper[i] = hi;
    }

    // Controls stay within the bounds of the stations around them.
    const int m = (std::max)(n / k_stationsPerControl, 8);
    const Spline spline(n, m);
    std::vector<float> clo, chi;
    ControlBounds(n, m, out.lower, out.upper, clo, chi);

    const auto toStations = [&](const std::vector<float>& controls, const std::vector<float>& lower,
                                const std::vector<float>& upper) {
        std::vector<float> lateral(n);
        for (int i = 0; i < n; ++i)
            lateral[i] = std::clamp(spline.Value(controls, i), lower[i], upper[i]);
        return lateral;
    };
    const auto finishWithin = [&](const std::string& name, const std::vector<float>& controls,
                                  const std::vector<float>& lower, const std::vector<float>& upper) {
        RacingLine line;
        line.name = name;
        line.lateral = toStations(controls, lower, upper);
        line.lapTime = ComputeSpeedProfile(main, line.lateral, envelope, &line.speed, &line.phase);
        out.lines.push_back(std::move(line));
    };
    const auto finish = [&](const char* name, const std::vector<float>& controls) {
        finishWithin(name, controls, out.lower, out.upper);
    };

    std::vector<float> geometric, tight;
    if (!SolveShape(main, spline, clo, chi, 0.0f, geometric) ||
        !SolveShape(main, spline, clo, chi, options.tightWeight, tight))
        return fail("racing line solve failed");
    if (Cancelled(cancel))
        return fail("cancelled");

    // Minimum time: local search from the geometric line.
    std::vector<float> controls = geometric;
    ProfileEvaluator evaluator(main, envelope);
    if (!Improve(spline, out.lower, out.upper, clo, chi, 0, m, options.maxEvaluations,
                 evaluator.Evaluate(toStations(controls, out.lower, out.upper)), evaluator, controls, cancel))
        return fail("cancelled");

    finish("optimal", controls);
    finish("geometric", geometric);
    finish("tight", tight);

    // Each lane and cover line starts from a smooth seed within its control
    // bounds `[lo, hi]` (with controls outside [from, from + span) pinned to
    // the optimal line for localized covers), then searched for lap time.
    const auto solveControls = [&](const std::string& name, const std::vector<float>& lower,
                                   const std::vector<float>& upper, const std::vector<float>& lo,
                                   const std::vector<float>& hi, int from, int span, int evaluations) {
        std::vector<float> pinnedLo = lo, pinnedHi = hi;
        if (span < m)
            for (int j = 0; j < m; ++j)
                if (Wrap(j - from, m) >= span)
                    pinnedLo[j] = pinnedHi[j] = std::clamp(controls[j], lo[j], hi[j]);
        std::vector<float> shaped;
        if (!SolveShape(main, spline, pinnedLo, pinnedHi, 0.0f, shaped))
            return false;
        double startObj = evaluator.Evaluate(toStations(shaped, lower, upper));
        if (span < m)
        {
            std::vector<float> clamped(m);
            for (int j = 0; j < m; ++j)
                clamped[j] = std::clamp(controls[j], lo[j], hi[j]);
            const double clampedObj = evaluator.Evaluate(toStations(clamped, lower, upper));
            if (clampedObj < startObj)
            {
                shaped = std::move(clamped);
                startObj = clampedObj;
            }
            else
                startObj = evaluator.Evaluate(toStations(shaped, lower, upper));
        }
        if (!Improve(spline, lower, upper, lo, hi, from, span, evaluations, startObj, evaluator, shaped, cancel))
            return false;
        finishWithin(name, shaped, lower, upper);
        return true;
    };
    const auto solveWithin = [&](const std::string& name, const std::vector<float>& lower,
                                 const std::vector<float>& upper, int from, int span, int evaluations) {
        std::vector<float> lo, hi;
        ControlBounds(n, m, lower, upper, lo, hi);
        return solveControls(name, lower, upper, lo, hi, from, span, evaluations);
    };

    // Lanes: the optimal line shifted sideways by just enough for k cars to run
    // side by side (a car's width plus clearance between neighbours), pushed
    // back inside the bounds where the track is narrow. A free search per lane
    // wanders far from the optimal line, and a car that follows one lifts and
    // brakes where the optimal line would not.
    const std::vector<float> optimalLateral = out.lines.front().lateral; // out.lines grows below
    const float slot = 2.0f * envelope.halfWidth + options.laneClearance;
    std::vector<float> lower(n), upper(n);
    for (int k = 2; k <= 3; ++k)
    {
        // The first lane's lateral: the block of k lanes centred on the optimal
        // line, slid inward where the bounds are narrow. The slide is eased
        // over k_laneEase stations so the lanes' curvature stays the optimal
        // line's, and put back inside the bounds (a block always fits where
        // the track is wider than it).
        const float block = (k - 1) * slot;
        std::vector<float> lo(n), hi(n), first(n), eased(n);
        // The slide is the offset from the optimal line, eased on its own so
        // the lane keeps the optimal line's own shape (and curvature) around it.
        for (int i = 0; i < n; ++i)
        {
            const float low = out.lower[i], high = (std::max)(out.upper[i] - block, low);
            lo[i] = low - optimalLateral[i];
            hi[i] = high - optimalLateral[i];
            first[i] = std::clamp(-0.5f * block, lo[i], hi[i]);
        }
        // Easing and clamping alternate, so the slide follows the bounds
        // without the kink a single clamp leaves where they start to bind (a
        // kink is a curvature spike: the lane's speed profile drops there and
        // a car on the lane brakes for it down the whole straight).
        const auto ease = [&](int reach) {
            for (int i = 0; i < n; ++i)
            {
                float sum = 0.0f;
                for (int d = -reach; d <= reach; ++d)
                    sum += first[Wrap(i + d, n)];
                eased[i] = sum / static_cast<float>(2 * reach + 1);
            }
            first.swap(eased);
        };
        for (int pass = 0; pass < k_laneEasePasses; ++pass)
        {
            ease(k_laneEase);
            for (int i = 0; i < n; ++i)
                first[i] = std::clamp(first[i], lo[i], hi[i]);
        }
        std::vector<std::vector<float>> lanes(k, std::vector<float>(n));
        for (int i = 0; i < n; ++i)
            for (int lane = 0; lane < k; ++lane)
                lanes[lane][i] = std::clamp(optimalLateral[i] + first[i] + lane * slot, out.lower[i], out.upper[i]);
        // A lane pressed against a bound takes the bound's own kinks (the
        // probed edge is not smooth): a short easing takes them out, at the
        // cost of a few centimetres either way of the bound.
        std::vector<float> smooth(n);
        for (auto& lateral : lanes)
            for (int pass = 0; pass < 2; ++pass)
            {
                for (int i = 0; i < n; ++i)
                {
                    float sum = 0.0f;
                    for (int d = -k_laneSmooth; d <= k_laneSmooth; ++d)
                        sum += lateral[Wrap(i + d, n)];
                    smooth[i] = sum / static_cast<float>(2 * k_laneSmooth + 1);
                }
                lateral.swap(smooth);
            }
        for (int lane = 0; lane < k; ++lane)
        {
            RacingLine line;
            line.name = "lane" + std::to_string(k) + "_" + std::to_string(lane);
            line.lateral = std::move(lanes[lane]);
            line.lapTime = ComputeSpeedProfile(main, line.lateral, envelope, &line.speed, &line.phase);
            out.lines.push_back(std::move(line));
        }
    }

    // Covers: within a car's width of the inside bound over the corner's
    // braking zone, so no car fits beside it on the inside.
    const std::vector<float> optimalSpeed = out.lines.front().speed; // out.lines grows below
    const float coverWidth = 2.0f * envelope.halfWidth + options.laneClearance; // no car fits inside it
    for (const TrackCorner& corner : track.Corners())
    {
        float drop = 0.0f, slowestS = 0.0f;
        const float brakeS = CornerBrakePoint(main, corner, optimalSpeed, &drop, &slowestS);
        if (drop < k_coverMinDrop)
            continue;
        const float speed = SampleStations(main, optimalSpeed, brakeS);
        const float holdFrom = brakeS - k_coverLeadTime * speed;
        const float rampFrom = holdFrom - k_coverRampTime * speed;
        // Turn-in: the corner's start, or a quarter of the way into the
        // braking zone when braking starts inside the corner (or just before it).
        float turnIn = corner.start;
        if (main.Wrap(corner.start - rampFrom) < main.Wrap(brakeS - rampFrom) + 10.0f)
            turnIn = brakeS + 0.25f * main.Wrap(slowestS - brakeS);
        const float holdLength = main.Wrap(turnIn - holdFrom);
        const float rampLength = main.Wrap(holdFrom - rampFrom);
        lower = out.lower;
        upper = out.upper;
        for (int i = 0; i < n; ++i)
        {
            const float d = main.Wrap(st[i].s - rampFrom);
            if (d > rampLength + holdLength)
                continue;
            const float w = d < rampLength ? d / (std::max)(rampLength, 1.0f) : 1.0f;
            if (corner.direction > 0)
                lower[i] += w * (std::max)(0.0f, upper[i] - coverWidth - lower[i]);
            else
                upper[i] -= w * (std::max)(0.0f, upper[i] - (lower[i] + coverWidth));
        }
        // Reshape from before the ramp to past the corner's end.
        const int first = main.SegmentAt(main.Wrap(rampFrom - 40.0f));
        const int last = main.SegmentAt(main.Wrap(corner.end + k_coverAfter));
        const int from = first * m / n;
        const int span = Wrap(last - first, n) * m / n + 2;
        if (!solveWithin("cover" + std::to_string(corner.number), lower, upper, from, span,
                         options.coverEvaluations))
            return fail("cover solve failed or cancelled");
        // A cover far slower than the racing line or ruining exit momentum is
        // no defence: the car behind runs into it or cuts back past it.
        const float exitOpt = SampleStations(main, optimalSpeed, corner.end);
        const float exitCover = out.lines.back().SpeedAt(main, corner.end);
        if (out.lines.back().lapTime > out.lines.front().lapTime + k_coverMaxCost ||
            exitCover < exitOpt - k_coverMaxExitLoss)
            out.lines.pop_back();
    }
    out.computeSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - started).count();
    return true;
}

std::string RacingLineKey(const TrackPath& main, const SurfaceTable& surfaces, const std::string& vehicleKey,
                          const RacingLineOptions& options)
{
    uint64_t hash = Fnv(vehicleKey.data(), vehicleKey.size(), 1469598103934665603ull);
    hash = FnvValue(RacingLineSet::k_version, hash);
    hash = FnvValue(options.margin, hash);
    hash = FnvValue(options.tightWeight, hash);
    hash = FnvValue(options.maxEvaluations, hash);
    hash = FnvValue(options.coverEvaluations, hash);
    hash = FnvValue(options.laneClearance, hash);
    hash = FnvValue(k_distanceScale, hash);
    hash = FnvValue(k_stationsPerControl, hash);
    hash = FnvValue(k_touchDepth, hash);
    for (const TrackStation& s : main.Stations())
    {
        hash = FnvValue(s.position, hash);
        hash = FnvValue(s.right, hash);
        hash = FnvValue(s.up, hash);
        hash = FnvValue(s.grip, hash);
        for (const TrackSide& side : s.sides)
        {
            hash = FnvValue(side.legal, hash);
            hash = FnvValue(side.drivable, hash);
            hash = FnvValue(side.wall, hash);
            hash = FnvValue(side.kerb.inner, hash);
            hash = FnvValue(side.kerb.outer, hash);
            hash = FnvValue(side.kerb.height, hash);
            if (side.kerb.Present())
            {
                const SurfaceProperties& p = surfaces.Get(side.kerb.surface);
                hash = FnvValue(p.grip, hash);
                hash = FnvValue(p.bumpAmplitude, hash);
                hash = FnvValue(p.bumpWavelength, hash);
                hash = FnvValue(p.sink, hash);
                hash = FnvValue(p.rollingResistance, hash);
            }
        }
    }
    char text[40];
    std::snprintf(text, sizeof(text), "%016llx-l%d", static_cast<unsigned long long>(hash), RacingLineSet::k_version);
    return text;
}

bool SaveRacingLines(const std::string& path, const RacingLineSet& set)
{
    const auto rounded = [](const std::vector<float>& values, float unit) {
        json a = json::array();
        for (float v : values)
            a.push_back(std::round(v / unit) * unit);
        return a;
    };
    json j;
    j["format"] = "FoxRacingLines";
    j["key"] = set.key;
    j["computeSeconds"] = set.computeSeconds;
    j["lower"] = rounded(set.lower, 0.001f);
    j["upper"] = rounded(set.upper, 0.001f);
    json kerbs = json::array();
    for (const KerbClass& k : set.kerbs)
        kerbs.push_back({ { "surface", SurfaceName(k.surface) }, { "height", k.height }, { "width", k.width },
                          { "stations", k.stations }, { "use", KerbUseName(k.response.use) },
                          { "maxLoadRatio", k.response.maxLoadRatio }, { "loadShake", k.response.loadShake },
                          { "airborne", k.response.airborne }, { "maxYawRate", k.response.maxYawRate },
                          { "gripRatio", k.response.gripRatio } });
    j["kerbs"] = kerbs;
    json lines = json::array();
    for (const RacingLine& line : set.lines)
    {
        // One digit per station (LinePhase).
        std::string phase(line.phase.size(), '0');
        for (size_t i = 0; i < line.phase.size(); ++i)
            phase[i] = static_cast<char>('0' + static_cast<int>(line.phase[i]));
        lines.push_back({ { "name", line.name }, { "lapTime", line.lapTime }, { "lateral", rounded(line.lateral, 0.001f) },
                          { "speed", rounded(line.speed, 0.01f) }, { "phase", phase } });
    }
    j["lines"] = lines;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file)
        return false;
    file << j.dump();
    return static_cast<bool>(file);
}

bool LoadRacingLines(const std::string& path, const std::string& key, size_t stations, RacingLineSet& out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    std::ostringstream text;
    text << file.rdbuf();
    const json j = json::parse(text.str(), nullptr, false);
    if (j.is_discarded() || !j.is_object() || j.value("format", std::string()) != "FoxRacingLines" ||
        j.value("key", std::string()) != key)
        return false;
    const auto floats = [&](const json& parent, const char* name, std::vector<float>& v) {
        v.clear();
        if (!parent.contains(name) || !parent[name].is_array() || parent[name].size() != stations)
            return false;
        for (const auto& x : parent[name])
        {
            if (!x.is_number())
                return false;
            v.push_back(x.get<float>());
        }
        return true;
    };
    RacingLineSet set;
    set.key = key;
    set.computeSeconds = j.value("computeSeconds", 0.0f);
    if (!floats(j, "lower", set.lower) || !floats(j, "upper", set.upper) || !j.contains("lines") ||
        !j["lines"].is_array() || !j.contains("kerbs") || !j["kerbs"].is_array())
        return false;
    for (const json& k : j["kerbs"])
    {
        if (!k.is_object())
            return false;
        KerbClass kerb;
        kerb.surface = InternSurface(k.value("surface", std::string()));
        kerb.height = k.value("height", 0.0f);
        kerb.width = k.value("width", 0.0f);
        kerb.stations = k.value("stations", 0);
        const std::string use = k.value("use", std::string("ride"));
        kerb.response.use = use == "avoid" ? KerbUse::Avoid : use == "touch" ? KerbUse::Touch : KerbUse::Ride;
        kerb.response.maxLoadRatio = k.value("maxLoadRatio", 0.0f);
        kerb.response.loadShake = k.value("loadShake", 0.0f);
        kerb.response.airborne = k.value("airborne", 0.0f);
        kerb.response.maxYawRate = k.value("maxYawRate", 0.0f);
        kerb.response.gripRatio = k.value("gripRatio", 1.0f);
        set.kerbs.push_back(kerb);
    }
    for (const json& l : j["lines"])
    {
        if (!l.is_object())
            return false;
        RacingLine line;
        line.name = l.value("name", std::string());
        line.lapTime = l.value("lapTime", 0.0f);
        if (line.name.empty() || !floats(l, "lateral", line.lateral) || !floats(l, "speed", line.speed))
            return false;
        const std::string phase = l.value("phase", std::string());
        if (phase.size() != stations)
            return false;
        line.phase.resize(stations);
        for (size_t i = 0; i < stations; ++i)
        {
            if (phase[i] < '0' || phase[i] > '2')
                return false;
            line.phase[i] = static_cast<LinePhase>(phase[i] - '0');
        }
        set.lines.push_back(std::move(line));
    }
    out = std::move(set);
    return true;
}

} // namespace SE
