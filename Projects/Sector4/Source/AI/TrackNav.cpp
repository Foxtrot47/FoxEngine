#include "AI/TrackNav.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <nlohmann/json.hpp>
#include "Engine/Physics/PhysicsWorld.h"

using namespace DirectX;

namespace Sector4 {

namespace {

using json = nlohmann::json;

// Curvature: heading change between the stations this many either side.
constexpr int   k_curvatureWindow = 5;
// Corners: enter above this curvature, leave below the lower one (1/m).
constexpr float k_cornerEnter = 1.0f / 350.0f;
constexpr float k_cornerLeave = 1.0f / 500.0f;
constexpr float k_cornerMergeGap = 20.0f;         // m between same-direction parts of one corner
constexpr float k_cornerMinAngle = 0.1745f;       // rad (10 deg); gentler bends are straights
constexpr float k_chicaneGap = 30.0f;             // m between opposite corners of a chicane
constexpr float k_chicaneMaxRadius = 130.0f;
constexpr float k_hairpinMinAngle = 2.09f;        // rad (120 deg)
constexpr float k_hairpinMaxRadius = 40.0f;
// Probe: downward rays every k_probeStep out to k_probeRange either side.
constexpr float k_probeStep = 0.5f;
constexpr float k_probeRange = 40.0f;
constexpr float k_probeAbove = 2.5f;              // ray origin above the centreline
constexpr float k_probeDepth = 6.0f;
constexpr float k_wallStep = 0.25f;               // m rise between samples that is a barrier
constexpr float k_dropStep = 1.0f;                // m fall that ends the drivable ground
constexpr float k_wallRayHeight = 0.6f;           // horizontal wall ray above the ground
constexpr float k_wallMaxUp = 0.5f;               // |normal . up| below this is a wall face
constexpr int   k_refineSteps = 5;
// Edges widen or narrow at most this many metres per metre along s: a side
// road or paved junction crossing the band clips to a small bump, while pit
// lane merges (tapers of a few degrees) pass.
constexpr float k_edgeSlope = 0.3f;
// Hints when the source gives no widths.
constexpr float k_defaultHalfWidth = 6.0f;

XMVECTOR Load(const XMFLOAT3& v) { return XMLoadFloat3(&v); }
XMFLOAT3 Store(FXMVECTOR v) { XMFLOAT3 out; XMStoreFloat3(&out, v); return out; }
float Dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }
float Length(FXMVECTOR v) { return XMVectorGetX(XMVector3Length(v)); }
float Lerp(float a, float b, float t) { return a + (b - a) * t; }

XMVECTOR SafeNormalize(FXMVECTOR v, FXMVECTOR fallback)
{
    const float length = Length(v);
    return length > 1.0e-6f ? XMVectorScale(v, 1.0f / length) : fallback;
}

bool Fail(std::string* error, const std::string& message)
{
    if (error) *error = message;
    return false;
}

bool ReadVec3Array(const json& parent, const char* key, const std::string& at,
                   std::vector<XMFLOAT3>& out, std::string* error)
{
    const json& a = parent[key];
    if (!a.is_array())
        return Fail(error, at + "." + key + ": expected an array of [x, y, z]");
    out.reserve(a.size());
    for (size_t i = 0; i < a.size(); ++i)
    {
        const json& v = a[i];
        if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number())
            return Fail(error, at + "." + key + "[" + std::to_string(i) + "]: expected [x, y, z]");
        out.push_back({ v[0].get<float>(), v[1].get<float>(), v[2].get<float>() });
    }
    return true;
}

bool ReadFloatArray(const json& parent, const char* key, const std::string& at, size_t count,
                    std::vector<float>& out, std::string* error)
{
    const json& a = parent[key];
    if (!a.is_array() || a.size() != count)
        return Fail(error, at + "." + key + ": expected " + std::to_string(count) + " numbers (one per main point)");
    out.reserve(count);
    for (const json& v : a)
    {
        if (!v.is_number())
            return Fail(error, at + "." + key + ": expected numbers");
        out.push_back(v.get<float>());
    }
    return true;
}

bool ReadPath(const json& p, const std::string& at, size_t minPoints, TrackSourcePath& out, std::string* error)
{
    if (!p.is_object())
        return Fail(error, at + ": expected an object");
    for (const auto& item : p.items())
        if (item.key() != "points" && item.key() != "right" && item.key() != "up" && item.key() != "widths")
            return Fail(error, at + "." + item.key() + ": unknown key");
    if (!p.contains("points"))
        return Fail(error, at + ".points: missing");
    if (!ReadVec3Array(p, "points", at, out.points, error))
        return false;
    if (out.points.size() < minPoints)
        return Fail(error, at + ".points: expected at least " + std::to_string(minPoints) + " points");
    const size_t n = out.points.size();
    for (const char* key : { "right", "up" })
    {
        if (!p.contains(key))
            continue;
        std::vector<XMFLOAT3>& v = std::string(key) == "right" ? out.right : out.up;
        if (!ReadVec3Array(p, key, at, v, error))
            return false;
        if (v.size() != n)
            return Fail(error, at + "." + key + ": expected one entry per point");
    }
    if (p.contains("widths"))
    {
        const json& w = p["widths"];
        if (!w.is_array() || w.size() != n)
            return Fail(error, at + ".widths: expected one entry per point");
        out.widths.reserve(n);
        for (size_t i = 0; i < n; ++i)
        {
            std::array<float, 6> row {};
            if (!w[i].is_array() || w[i].size() != row.size())
                return Fail(error, at + ".widths[" + std::to_string(i) +
                                   "]: expected [legalL, legalR, drivableL, drivableR, wallL, wallR]");
            for (size_t k = 0; k < row.size(); ++k)
            {
                if (!w[i][k].is_number() || w[i][k].get<float>() < 0.0f)
                    return Fail(error, at + ".widths[" + std::to_string(i) + "]: expected non-negative numbers");
                row[k] = w[i][k].get<float>();
            }
            out.widths.push_back(row);
        }
    }
    return true;
}

// Position along a source polyline by chord length: point index and fraction.
struct SourceParam
{
    int index = 0;
    float t = 0.0f;
};

class SourceCurve
{
public:
    SourceCurve(const TrackSourcePath& path, bool closed) : m_path(path), m_closed(closed)
    {
        const int n = static_cast<int>(path.points.size());
        const int segments = closed ? n : n - 1;
        m_cumulative.resize(segments + 1, 0.0f);
        for (int i = 0; i < segments; ++i)
            m_cumulative[i + 1] = m_cumulative[i] + Length(XMVectorSubtract(Load(path.points[(i + 1) % n]),
                                                                            Load(path.points[i])));
    }

    float Total() const { return m_cumulative.back(); }

    SourceParam Locate(float s) const
    {
        const int segments = static_cast<int>(m_cumulative.size()) - 1;
        s = std::clamp(s, 0.0f, Total());
        const auto it = std::upper_bound(m_cumulative.begin(), m_cumulative.end(), s);
        const int i = std::clamp(static_cast<int>(it - m_cumulative.begin()) - 1, 0, segments - 1);
        const float length = m_cumulative[i + 1] - m_cumulative[i];
        return { i, length > 0.0f ? (s - m_cumulative[i]) / length : 0.0f };
    }

    // Centripetal Catmull-Rom through the points (no overshoot on uneven spacing).
    XMVECTOR Position(SourceParam p) const
    {
        const XMVECTOR p0 = Point(p.index - 1), p1 = Point(p.index), p2 = Point(p.index + 1), p3 = Point(p.index + 2);
        const auto knot = [](FXMVECTOR a, FXMVECTOR b) { return (std::max)(sqrtf(Length(XMVectorSubtract(b, a))), 1.0e-3f); };
        const float t0 = 0.0f, t1 = t0 + knot(p0, p1), t2 = t1 + knot(p1, p2), t3 = t2 + knot(p2, p3);
        const float t = Lerp(t1, t2, p.t);
        const auto mix = [](FXMVECTOR a, FXMVECTOR b, float ta, float tb, float tt) {
            return XMVectorAdd(XMVectorScale(a, (tb - tt) / (tb - ta)), XMVectorScale(b, (tt - ta) / (tb - ta)));
        };
        const XMVECTOR a1 = mix(p0, p1, t0, t1, t), a2 = mix(p1, p2, t1, t2, t), a3 = mix(p2, p3, t2, t3, t);
        const XMVECTOR b1 = mix(a1, a2, t0, t2, t), b2 = mix(a2, a3, t1, t3, t);
        return mix(b1, b2, t1, t2, t);
    }

    template <typename T, typename F>
    auto Attribute(const std::vector<T>& values, SourceParam p, F&& lerp) const
    {
        return lerp(values[Index(p.index)], values[Index(p.index + 1)], p.t);
    }

private:
    int Index(int i) const
    {
        const int n = static_cast<int>(m_path.points.size());
        return m_closed ? ((i % n) + n) % n : std::clamp(i, 0, n - 1);
    }
    XMVECTOR Point(int i) const
    {
        const int n = static_cast<int>(m_path.points.size());
        if (!m_closed && (i < 0 || i >= n))
        {
            // Reflect the end segment so the curve ends straight.
            const int end = i < 0 ? 0 : n - 1, inner = i < 0 ? 1 : n - 2;
            return XMVectorSubtract(XMVectorScale(Load(m_path.points[end]), 2.0f), Load(m_path.points[inner]));
        }
        return Load(m_path.points[Index(i)]);
    }

    const TrackSourcePath& m_path;
    bool m_closed;
    std::vector<float> m_cumulative;
};

XMFLOAT3 LerpVec(const XMFLOAT3& a, const XMFLOAT3& b, float t)
{
    return Store(XMVectorLerp(Load(a), Load(b), t));
}

std::array<float, 6> LerpWidths(const std::array<float, 6>& a, const std::array<float, 6>& b, float t)
{
    std::array<float, 6> out {};
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = Lerp(a[i], b[i], t);
    return out;
}

// Resamples a source path into stations; params receives each station's source position.
void Resample(const TrackSourcePath& source, bool closed, std::vector<SourceParam>& params,
              std::vector<TrackStation>& stations, float& length, float& spacing)
{
    const SourceCurve curve(source, closed);
    const float total = curve.Total();
    const int intervals = (std::max)(closed ? 4 : 1, static_cast<int>(std::lround(total / TrackNav::k_stationSpacing)));
    const int count = closed ? intervals : intervals + 1;
    const float step = total / intervals;
    stations.assign(count, TrackStation {});
    params.resize(count);
    for (int k = 0; k < count; ++k)
    {
        params[k] = curve.Locate(k * step);
        stations[k].position = Store(curve.Position(params[k]));
    }

    // Arc length of the resampled polyline.
    length = 0.0f;
    for (int k = 0; k < count; ++k)
    {
        stations[k].s = length;
        if (k + 1 < count || closed)
            length += Length(XMVectorSubtract(Load(stations[(k + 1) % count].position), Load(stations[k].position)));
    }
    spacing = length / intervals;

    const XMVECTOR worldUp = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
    for (int k = 0; k < count; ++k)
    {
        const int prev = closed ? (k + count - 1) % count : (std::max)(k - 1, 0);
        const int next = closed ? (k + 1) % count : (std::min)(k + 1, count - 1);
        const XMVECTOR forward = SafeNormalize(XMVectorSubtract(Load(stations[next].position),
                                                                Load(stations[prev].position)),
                                               XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f));
        XMVECTOR up = worldUp;
        if (!source.up.empty())
            up = SafeNormalize(Load(curve.Attribute(source.up, params[k], LerpVec)), worldUp);
        XMVECTOR right = source.right.empty() ? XMVector3Cross(up, forward)
                                              : Load(curve.Attribute(source.right, params[k], LerpVec));
        right = SafeNormalize(XMVectorSubtract(right, XMVectorScale(forward, Dot(right, forward))),
                              XMVector3Cross(worldUp, forward));
        up = SafeNormalize(XMVector3Cross(forward, right), worldUp);
        TrackStation& st = stations[k];
        st.forward = Store(forward);
        st.right = Store(right);
        st.up = Store(up);

        std::array<float, 6> widths { k_defaultHalfWidth, k_defaultHalfWidth, k_defaultHalfWidth,
                                      k_defaultHalfWidth, TrackSide::k_noWall, TrackSide::k_noWall };
        if (!source.widths.empty())
            widths = curve.Attribute(source.widths, params[k], LerpWidths);
        for (int side = 0; side < 2; ++side)
        {
            TrackSide& ts = st.sides[side];
            ts.legal = widths[side];
            ts.drivable = (std::max)(widths[2 + side], ts.legal);
            ts.wall = widths[4 + side] > 0.0f ? (std::max)(widths[4 + side], ts.drivable) : TrackSide::k_noWall;
        }
    }

    // Signed curvature from the heading change across a window.
    const int window = closed ? (std::min)(k_curvatureWindow, (count - 1) / 2) : k_curvatureWindow;
    for (int k = 0; k < count; ++k)
    {
        const int a = closed ? (k + count - window) % count : (std::max)(k - window, 0);
        const int b = closed ? (k + window) % count : (std::min)(k + window, count - 1);
        const XMVECTOR up = Load(stations[k].up);
        const auto flat = [&](const XMFLOAT3& f) {
            const XMVECTOR v = Load(f);
            return SafeNormalize(XMVectorSubtract(v, XMVectorScale(up, Dot(v, up))), v);
        };
        const XMVECTOR f1 = flat(stations[a].forward), f2 = flat(stations[b].forward);
        const float angle = atan2f(Dot(XMVector3Cross(f1, f2), up), Dot(f1, f2));
        float ds = stations[b].s - stations[a].s;
        if (closed && ds <= 0.0f)
            ds += length;
        stations[k].curvature = ds > 0.0f ? angle / ds : 0.0f;
    }
}

TrackSide LerpSide(const TrackSide& a, const TrackSide& b, float t)
{
    TrackSide out;
    out.legal = Lerp(a.legal, b.legal, t);
    out.drivable = Lerp(a.drivable, b.drivable, t);
    out.wall = (a.wall >= TrackSide::k_noWall || b.wall >= TrackSide::k_noWall) ? (t < 0.5f ? a.wall : b.wall)
                                                                                 : Lerp(a.wall, b.wall, t);
    if (a.kerb.Present() && b.kerb.Present())
    {
        out.kerb.inner = Lerp(a.kerb.inner, b.kerb.inner, t);
        out.kerb.outer = Lerp(a.kerb.outer, b.kerb.outer, t);
        out.kerb.height = Lerp(a.kerb.height, b.kerb.height, t);
        out.kerb.surface = t < 0.5f ? a.kerb.surface : b.kerb.surface;
    }
    else
        out.kerb = t < 0.5f ? a.kerb : b.kerb;
    return out;
}

// Ground classes met by the probe, from the centreline outward.
enum class Ground : uint8_t { Void, Wall, Legal, Kerb, Off };

struct GroundSample
{
    Ground ground = Ground::Void;
    float height = 0.0f; // along the station's up, relative to its position
    SurfaceId surface = k_defaultSurface;
};

class Prober
{
public:
    Prober(const PhysicsWorld& world, const SurfaceTable& surfaces) : m_world(world), m_surfaces(surfaces) {}

    // Downward ray at lateral offset n; reference is the last accepted height.
    GroundSample Sample(const TrackStation& st, float side, float n, float reference) const
    {
        const XMVECTOR up = Load(st.up);
        Ray ray;
        ray.origin = Store(XMVectorAdd(Load(st.position),
                                       XMVectorAdd(XMVectorScale(Load(st.right), side * n),
                                                   XMVectorScale(up, reference + k_probeAbove))));
        ray.direction = Store(XMVectorNegate(up));
        PhysicsWorld::RaycastHit hit;
        GroundSample out;
        if (!m_world.Raycast(ray, hit, k_probeAbove + k_probeDepth, k_invalidBody, /*ignoreVehicles=*/true))
            return out;
        out.height = reference + k_probeAbove - hit.t;
        out.surface = hit.surface;
        if (out.height - reference > k_wallStep)
            out.ground = Ground::Wall;
        else if (reference - out.height > k_dropStep)
            out.ground = Ground::Void;
        else
        {
            const SurfaceProperties& p = m_surfaces.Get(hit.surface);
            out.ground = p.type == SurfaceType::Kerb ? Ground::Kerb : p.legal ? Ground::Legal : Ground::Off;
        }
        return out;
    }

    // Horizontal ray at wall height: distance to a steep face, k_noWall otherwise.
    float WallDistance(const TrackStation& st, float side, float height) const
    {
        const XMVECTOR up = Load(st.up);
        Ray ray;
        ray.origin = Store(XMVectorAdd(Load(st.position), XMVectorScale(up, height + k_wallRayHeight)));
        ray.direction = Store(XMVectorScale(Load(st.right), side));
        PhysicsWorld::RaycastHit hit;
        if (m_world.Raycast(ray, hit, k_probeRange, k_invalidBody, /*ignoreVehicles=*/true) &&
            fabsf(Dot(Load(hit.normal), up)) < k_wallMaxUp)
            return hit.t;
        return TrackSide::k_noWall;
    }

    // How uneven a kerb band is to a tire crossing it: its step up from the
    // road surface extended across it (the road's crossfall continued from its
    // last half metre) at the inner edge, or the highest lump above the chord
    // between its inner and outer samples, whichever is larger. A kerb that
    // follows the camber or rises as a smooth incline away from the road is flat.
    float KerbHeight(const TrackStation& st, float side, const TrackKerb& kerb, float base) const
    {
        constexpr float k_edgeInset = 0.05f, k_slopeRun = 0.5f;
        const float nA = kerb.inner - k_edgeInset, nB = nA - k_slopeRun;
        const GroundSample a = Sample(st, side, nA, base);
        const GroundSample b = Sample(st, side, nB, base);
        const float slope = a.ground == Ground::Legal && b.ground == Ground::Legal ? (a.height - b.height) / k_slopeRun : 0.0f;
        const float roadAt = a.ground == Ground::Legal ? a.height : base;
        constexpr int k_samples = 12;
        float n[k_samples], h[k_samples];
        int count = 0;
        for (int i = 0; i < k_samples; ++i)
        {
            const float at = Lerp(kerb.inner, kerb.outer, (i + 0.5f) / k_samples);
            const GroundSample g = Sample(st, side, at, base);
            if (g.ground != Ground::Kerb)
                continue;
            n[count] = at;
            h[count] = g.height - (roadAt + slope * (at - nA));
            ++count;
        }
        if (count == 0)
            return 0.0f;
        float top = (std::max)(h[0], 0.0f);
        const float span = n[count - 1] - n[0];
        for (int i = 1; i + 1 < count && span > 0.0f; ++i)
            top = (std::max)(top, h[i] - Lerp(h[0], h[count - 1], (n[i] - n[0]) / span));
        return top;
    }

    // Outermost offset in (inside, outside) whose class still satisfies keep.
    template <typename Keep>
    float Refine(const TrackStation& st, float side, float inside, float outside, float reference, Keep&& keep) const
    {
        for (int i = 0; i < k_refineSteps; ++i)
        {
            const float mid = 0.5f * (inside + outside);
            if (keep(Sample(st, side, mid, reference).ground))
                inside = mid;
            else
                outside = mid;
        }
        return inside;
    }

    // Measures one side; false when there is no ground under the centreline.
    bool ProbeSide(const TrackStation& st, float side, TrackSide& out, float& gripSum, int& gripCount) const
    {
        const GroundSample centre = Sample(st, side, 0.0f, 0.0f);
        if (centre.ground == Ground::Void || centre.ground == Ground::Wall)
            return false;
        if (centre.ground == Ground::Legal)
        {
            gripSum += m_surfaces.Get(centre.surface).grip;
            ++gripCount;
        }
        const float wallRay = WallDistance(st, side, centre.height);
        const float range = (std::min)(k_probeRange, wallRay);
        const auto drivable = [](Ground g) { return g == Ground::Legal || g == Ground::Kerb || g == Ground::Off; };

        TrackSide result;
        result.wall = wallRay;
        float reference = centre.height;
        float kerbBase = 0.0f;
        float n = 0.0f;
        // Outward: the legal band, then a kerb band if one follows it, then the
        // rest of the drivable ground.
        enum class Phase { Legal, Kerb, Rest };
        Phase phase = centre.ground == Ground::Legal ? Phase::Legal : Phase::Rest;
        while (true)
        {
            const float next = n + k_probeStep;
            if (next > range)
            {
                // Still on the band at the range: a wall ray hit bounds it there.
                const float end = range < k_probeRange ? range : n;
                if (phase == Phase::Legal) result.legal = end;
                if (phase == Phase::Kerb)
                {
                    result.kerb.outer = end;
                    result.kerb.height = KerbHeight(st, side, result.kerb, kerbBase);
                }
                result.drivable = end;
                break;
            }
            const GroundSample sample = Sample(st, side, next, reference);
            if (phase == Phase::Legal && sample.ground == Ground::Legal)
            {
                gripSum += m_surfaces.Get(sample.surface).grip;
                ++gripCount;
            }
            if (phase == Phase::Legal && sample.ground != Ground::Legal)
            {
                result.legal = Refine(st, side, n, next, reference, [](Ground g) { return g == Ground::Legal; });
                phase = Phase::Rest;
                if (sample.ground == Ground::Kerb)
                {
                    result.kerb.inner = result.legal;
                    result.kerb.surface = sample.surface;
                    kerbBase = reference;
                    phase = Phase::Kerb;
                }
            }
            else if (phase == Phase::Kerb && sample.ground != Ground::Kerb)
            {
                result.kerb.outer = Refine(st, side, n, next, reference, [](Ground g) { return g == Ground::Kerb; });
                result.kerb.height = KerbHeight(st, side, result.kerb, kerbBase);
                phase = Phase::Rest;
            }
            if (!drivable(sample.ground))
            {
                result.drivable = Refine(st, side, n, next, reference, drivable);
                if (sample.ground == Ground::Wall)
                    result.wall = (std::min)(result.wall, result.drivable);
                break;
            }
            reference = sample.height;
            n = next;
        }
        if (!result.kerb.Present())
            result.kerb = TrackKerb {};
        out = result;
        return true;
    }

private:
    const PhysicsWorld& m_world;
    const SurfaceTable& m_surfaces;
};

// Lower envelope of a side's probed edges with slope k_edgeSlope along the
// path; stations that kept their hints neither limit nor get limited.
template <typename Get>
void LimitEdgeSlope(std::vector<TrackStation>& stations, const std::vector<bool>& probed, bool closed,
                    float spacing, Get&& edge)
{
    const int count = static_cast<int>(stations.size());
    const float step = k_edgeSlope * spacing;
    const int span = closed ? 2 * count : count; // twice round a loop carries across the wrap
    for (int direction : { 1, -1 })
    {
        float limit = TrackSide::k_noWall;
        for (int k = 0; k < span; ++k)
        {
            const int i = direction > 0 ? k % count : (count - 1 - k % count);
            if (!probed[i])
            {
                limit = TrackSide::k_noWall;
                continue;
            }
            float& e = edge(stations[i]);
            e = (std::min)(e, limit);
            limit = e + step;
        }
    }
}

int ProbePath(std::vector<TrackStation>& stations, bool closed, float spacing, const Prober& prober)
{
    int missing = 0;
    std::vector<bool> probed(stations.size(), false);
    for (size_t i = 0; i < stations.size(); ++i)
    {
        TrackStation& st = stations[i];
        TrackSide left, right;
        float gripSum = 0.0f;
        int gripCount = 0;
        if (prober.ProbeSide(st, -1.0f, left, gripSum, gripCount) &&
            prober.ProbeSide(st, 1.0f, right, gripSum, gripCount))
        {
            st.sides[static_cast<int>(TrackSideIndex::Left)] = left;
            st.sides[static_cast<int>(TrackSideIndex::Right)] = right;
            st.grip = gripCount > 0 ? gripSum / static_cast<float>(gripCount) : 1.0f;
            probed[i] = true;
        }
        else
            ++missing;
    }
    for (int side = 0; side < 2; ++side)
    {
        LimitEdgeSlope(stations, probed, closed, spacing, [side](TrackStation& st) -> float& { return st.sides[side].legal; });
        LimitEdgeSlope(stations, probed, closed, spacing, [side](TrackStation& st) -> float& { return st.sides[side].drivable; });
        for (TrackStation& st : stations)
        {
            TrackSide& s = st.sides[side];
            s.drivable = (std::max)(s.drivable, s.legal);
            if (s.kerb.Present() && s.kerb.inner > s.legal + k_probeStep)
                s.kerb = TrackKerb {}; // the band it bordered was clipped away
        }
    }
    return missing;
}

} // namespace

const char* CornerTypeName(CornerType type)
{
    static const char* const k_names[] = { "hairpin", "slow", "medium", "fast" };
    return k_names[static_cast<int>(type)];
}

// --- TrackPath ----------------------------------------------------------------

float TrackPath::Wrap(float s) const
{
    if (!m_closed)
        return std::clamp(s, 0.0f, m_length);
    s = fmodf(s, m_length);
    return s < 0.0f ? s + m_length : s;
}

float TrackPath::Delta(float a, float b) const
{
    float d = b - a;
    if (m_closed)
    {
        d = fmodf(d, m_length);
        if (d >= 0.5f * m_length) d -= m_length;
        else if (d < -0.5f * m_length) d += m_length;
    }
    return d;
}

int TrackPath::SegmentAt(float s) const
{
    s = Wrap(s);
    const auto it = std::upper_bound(m_stations.begin(), m_stations.end(), s,
                                     [](float value, const TrackStation& st) { return value < st.s; });
    const int last = static_cast<int>(m_stations.size()) - (m_closed ? 1 : 2);
    return std::clamp(static_cast<int>(it - m_stations.begin()) - 1, 0, last);
}

TrackProjection TrackPath::Project(XMFLOAT3 position, int hint) const
{
    const int count = static_cast<int>(m_stations.size());
    const int segments = m_closed ? count : count - 1;
    const XMVECTOR p = Load(position);
    int best = -1;
    float bestT = 0.0f, bestD2 = 0.0f;
    const auto test = [&](int i) {
        const XMVECTOR a = Load(m_stations[i].position);
        const XMVECTOR ab = XMVectorSubtract(Load(m_stations[(i + 1) % count].position), a);
        const float len2 = Dot(ab, ab);
        const float t = len2 > 0.0f ? std::clamp(Dot(XMVectorSubtract(p, a), ab) / len2, 0.0f, 1.0f) : 0.0f;
        const XMVECTOR d = XMVectorSubtract(p, XMVectorAdd(a, XMVectorScale(ab, t)));
        const float d2 = Dot(d, d);
        if (best < 0 || d2 < bestD2)
        {
            best = i;
            bestT = t;
            bestD2 = d2;
        }
    };
    bool found = false;
    if (hint >= 0 && hint < segments)
    {
        // A car moves at most a few stations per query: look 16 m back and 48 m ahead.
        constexpr int k_back = 8, k_ahead = 24;
        int first = hint - k_back, last = hint + k_ahead;
        if (!m_closed)
        {
            first = (std::max)(first, 0);
            last = (std::min)(last, segments - 1);
        }
        for (int i = first; i <= last; ++i)
            test(m_closed ? (i % segments + segments) % segments : i);
        // A minimum on the window's edge may continue beyond it.
        const int firstWrapped = m_closed ? (first % segments + segments) % segments : first;
        const int lastWrapped = m_closed ? (last % segments + segments) % segments : last;
        found = !((best == firstWrapped && bestT == 0.0f && (m_closed || first > 0)) ||
                  (best == lastWrapped && bestT == 1.0f && (m_closed || last < segments - 1)));
    }
    if (!found)
    {
        best = -1;
        for (int i = 0; i < segments; ++i)
            test(i);
    }

    // The nearest chord point is off the station frames' lateral lines by up to
    // half a segment's heading change; find t where p is square to forward(t),
    // so Project inverts Point exactly.
    const auto along = [&](int i, float t) {
        const TrackStation& a = m_stations[i];
        const TrackStation& b = m_stations[(i + 1) % count];
        const XMVECTOR q = XMVectorLerp(Load(a.position), Load(b.position), t);
        return Dot(XMVectorSubtract(p, q), XMVectorLerp(Load(a.forward), Load(b.forward), t));
    };
    for (int move = 0; move < 2; ++move)
    {
        if (along(best, 0.0f) < 0.0f && (m_closed || best > 0))
            best = (best + segments - 1) % segments;
        else if (along(best, 1.0f) > 0.0f && (m_closed || best < segments - 1))
            best = (best + 1) % segments;
        else
            break;
    }
    {
        float lo = 0.0f, hi = 1.0f;
        const float f0 = along(best, 0.0f), f1 = along(best, 1.0f);
        if (f0 >= 0.0f && f1 <= 0.0f)
        {
            for (int i = 0; i < 12; ++i)
            {
                const float mid = 0.5f * (lo + hi);
                (along(best, mid) > 0.0f ? lo : hi) = mid;
            }
            bestT = 0.5f * (lo + hi);
        }
        else
            bestT = f0 < 0.0f ? 0.0f : 1.0f; // beyond an open path's end
    }

    const TrackStation& a = m_stations[best];
    const TrackStation& b = m_stations[(best + 1) % count];
    float segmentLength = b.s - a.s;
    if (m_closed && segmentLength <= 0.0f)
        segmentLength += m_length;
    const XMVECTOR q = XMVectorLerp(Load(a.position), Load(b.position), bestT);
    const XMVECTOR d = XMVectorSubtract(p, q);
    const XMVECTOR right = XMVector3Normalize(XMVectorLerp(Load(a.right), Load(b.right), bestT));
    const XMVECTOR up = XMVector3Normalize(XMVectorLerp(Load(a.up), Load(b.up), bestT));
    TrackProjection out;
    out.s = Wrap(a.s + bestT * segmentLength);
    out.lateral = Dot(d, right);
    out.height = Dot(d, up);
    out.distance = XMVectorGetX(XMVector3Length(d));
    out.segment = best;
    return out;
}

TrackStation TrackPath::Sample(float s) const
{
    s = Wrap(s);
    const int count = static_cast<int>(m_stations.size());
    const int i = SegmentAt(s);
    const TrackStation& a = m_stations[i];
    const TrackStation& b = m_stations[(i + 1) % count];
    float segmentLength = b.s - a.s;
    if (m_closed && segmentLength <= 0.0f)
        segmentLength += m_length;
    const float t = segmentLength > 0.0f ? std::clamp((s - a.s) / segmentLength, 0.0f, 1.0f) : 0.0f;
    TrackStation out;
    out.position = LerpVec(a.position, b.position, t);
    out.forward = Store(XMVector3Normalize(XMVectorLerp(Load(a.forward), Load(b.forward), t)));
    out.right = Store(XMVector3Normalize(XMVectorLerp(Load(a.right), Load(b.right), t)));
    out.up = Store(XMVector3Normalize(XMVectorLerp(Load(a.up), Load(b.up), t)));
    out.s = s;
    out.curvature = Lerp(a.curvature, b.curvature, t);
    out.grip = Lerp(a.grip, b.grip, t);
    for (int side = 0; side < 2; ++side)
        out.sides[side] = LerpSide(a.sides[side], b.sides[side], t);
    return out;
}

XMFLOAT3 TrackPath::Point(float s, float lateral, float height) const
{
    const TrackStation st = Sample(s);
    return Store(XMVectorAdd(Load(st.position), XMVectorAdd(XMVectorScale(Load(st.right), lateral),
                                                            XMVectorScale(Load(st.up), height))));
}

// --- TrackNav -----------------------------------------------------------------

bool TrackNav::ReadSource(const std::string& path, TrackSource& out, std::string* error)
{
    std::ifstream file(path);
    if (!file)
        return Fail(error, path + ": cannot open");
    const json root = json::parse(file, nullptr, false, true);
    if (root.is_discarded() || !root.is_object())
        return Fail(error, path + ": invalid JSON");
    for (const auto& item : root.items())
        if (item.key() != "format" && item.key() != "version" && item.key() != "name" && item.key() != "main" &&
            item.key() != "pitLane" && item.key() != "lines" && item.key() != "_notes")
            return Fail(error, path + ": " + item.key() + ": unknown key");
    if (!root.contains("format") || root["format"] != "FoxTrack")
        return Fail(error, path + ": format: expected \"FoxTrack\"");
    if (!root.contains("version") || root["version"] != 1)
        return Fail(error, path + ": version: expected 1");
    TrackSource source;
    if (root.contains("name"))
    {
        if (!root["name"].is_string())
            return Fail(error, path + ": name: expected a string");
        source.name = root["name"].get<std::string>();
    }
    if (!root.contains("main"))
        return Fail(error, path + ": main: missing");
    if (!ReadPath(root["main"], path + ": main", 4, source.main, error))
        return false;
    if (root.contains("pitLane"))
    {
        source.pitLane.emplace();
        if (!ReadPath(root["pitLane"], path + ": pitLane", 2, *source.pitLane, error))
            return false;
    }
    if (root.contains("lines"))
    {
        const json& lines = root["lines"];
        if (!lines.is_object())
            return Fail(error, path + ": lines: expected an object of named lines");
        for (const auto& entry : lines.items())
        {
            const std::string at = path + ": lines." + entry.key();
            const json& l = entry.value();
            if (!l.is_object() || !l.contains("lateral"))
                return Fail(error, at + ": expected { \"lateral\": [...], \"speed\": [...] }");
            for (const auto& item : l.items())
                if (item.key() != "lateral" && item.key() != "speed")
                    return Fail(error, at + "." + item.key() + ": unknown key");
            TrackSource::Line line;
            line.name = entry.key();
            if (!ReadFloatArray(l, "lateral", at, source.main.points.size(), line.lateral, error))
                return false;
            if (l.contains("speed") && !ReadFloatArray(l, "speed", at, source.main.points.size(), line.speed, error))
                return false;
            source.lines.push_back(std::move(line));
        }
    }
    out = std::move(source);
    return true;
}

bool TrackNav::Load(const std::string& path, std::string* error)
{
    TrackSource source;
    if (!ReadSource(path, source, error))
        return false;
    if (!Build(source, error))
    {
        if (error) *error = path + ": " + *error;
        return false;
    }
    return true;
}

bool TrackNav::Build(const TrackSource& source, std::string* error)
{
    const auto validatePath = [&](const TrackSourcePath& path, const char* name, size_t minPoints) {
        if (path.points.size() < minPoints)
            return Fail(error, std::string(name) + ": expected at least " + std::to_string(minPoints) + " points");
        const size_t n = path.points.size();
        if (!path.right.empty() && path.right.size() != n)
            return Fail(error, std::string(name) + ".right: expected one entry per point");
        if (!path.up.empty() && path.up.size() != n)
            return Fail(error, std::string(name) + ".up: expected one entry per point");
        if (!path.widths.empty() && path.widths.size() != n)
            return Fail(error, std::string(name) + ".widths: expected one entry per point");
        return true;
    };
    if (!validatePath(source.main, "main", 4))
        return false;
    for (const TrackSource::Line& line : source.lines)
    {
        if (line.lateral.size() != source.main.points.size())
            return Fail(error, "lines." + line.name + ".lateral: expected one entry per main point");
        if (!line.speed.empty() && line.speed.size() != source.main.points.size())
            return Fail(error, "lines." + line.name + ".speed: expected one entry per main point");
    }
    if (source.pitLane && !validatePath(*source.pitLane, "pitLane", 2))
        return false;
    TrackNav nav;
    nav.m_name = source.name;
    std::vector<SourceParam> params;
    Resample(source.main, true, params, nav.m_main.m_stations, nav.m_main.m_length, nav.m_main.m_spacing);
    nav.m_main.m_closed = true;
    if (nav.m_main.m_length <= 0.0f)
        return Fail(error, "main: the points have no length");

    for (const TrackSource::Line& line : source.lines)
    {
        TrackReferenceLine out;
        out.name = line.name;
        const SourceCurve curve(source.main, true);
        const auto lerp = [](float a, float b, float t) { return Lerp(a, b, t); };
        for (const SourceParam& p : params)
        {
            out.lateral.push_back(curve.Attribute(line.lateral, p, lerp));
            if (!line.speed.empty())
                out.speed.push_back(curve.Attribute(line.speed, p, lerp));
        }
        nav.m_lines.push_back(std::move(out));
    }

    if (source.pitLane)
    {
        std::vector<SourceParam> pitParams;
        Resample(*source.pitLane, false, pitParams, nav.m_pitLane.m_stations,
                 nav.m_pitLane.m_length, nav.m_pitLane.m_spacing);
        nav.m_pitLane.m_closed = false;
        if (nav.m_pitLane.m_length <= 0.0f)
            return Fail(error, "pitLane: the points have no length");
        nav.m_pitLeave = nav.m_main.Project(nav.m_pitLane.m_stations.front().position).s;
        nav.m_pitJoin = nav.m_main.Project(nav.m_pitLane.m_stations.back().position).s;
    }
    nav.DetectCorners();
    *this = std::move(nav);
    return true;
}

TrackProbeStats TrackNav::Probe(const PhysicsWorld& world, const SurfaceTable& surfaces)
{
    const auto start = std::chrono::steady_clock::now();
    const Prober prober(world, surfaces);
    TrackProbeStats stats;
    stats.stations = static_cast<int>(m_main.m_stations.size() + m_pitLane.m_stations.size());
    stats.missingGround = ProbePath(m_main.m_stations, true, m_main.m_spacing, prober) +
                          ProbePath(m_pitLane.m_stations, false, m_pitLane.m_spacing, prober);
    stats.seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
    m_probed = true;
    return stats;
}

void TrackNav::DetectCorners()
{
    m_corners.clear();
    const std::vector<TrackStation>& st = m_main.m_stations;
    const int count = static_cast<int>(st.size());
    // Start the scan on a straight so no corner is split by the wrap.
    int origin = 0;
    for (int i = 0; i < count; ++i)
        if (fabsf(st[i].curvature) < k_cornerLeave)
        {
            origin = i;
            break;
        }

    struct Region { int first, last, direction; };
    std::vector<Region> regions;
    bool inside = false;
    Region current {};
    for (int k = 0; k <= count; ++k)
    {
        const int i = (origin + k) % count;
        const float c = k < count ? st[i].curvature : 0.0f;
        const int direction = c > 0.0f ? 1 : -1;
        if (inside && (fabsf(c) < k_cornerLeave || direction != current.direction))
        {
            regions.push_back(current);
            inside = false;
        }
        if (!inside && k < count && fabsf(c) > k_cornerEnter)
        {
            current = { origin + k, origin + k, direction };
            inside = true;
        }
        if (inside)
            current.last = origin + k;
    }

    // Join same-direction parts separated by a short straighter stretch.
    std::vector<Region> merged;
    for (const Region& r : regions)
    {
        if (!merged.empty() && merged.back().direction == r.direction &&
            (r.first - merged.back().last) * m_main.m_spacing < k_cornerMergeGap)
            merged.back().last = r.last;
        else
            merged.push_back(r);
    }
    if (merged.size() >= 2 && merged.back().direction == merged.front().direction &&
        (merged.front().first + count - merged.back().last) * m_main.m_spacing < k_cornerMergeGap)
    {
        merged.back().last = merged.front().last + count;
        merged.erase(merged.begin());
    }

    for (const Region& r : merged)
    {
        TrackCorner corner;
        // Apex: centroid weighted by curvature squared (the middle of a constant
        // radius, toward the tight end of a tightening one).
        float angle = 0.0f, peak = 0.0f, weight = 0.0f, weighted = 0.0f;
        for (int k = r.first; k <= r.last; ++k)
        {
            const TrackStation& s = st[k % count];
            angle += s.curvature * m_main.m_spacing;
            peak = (std::max)(peak, fabsf(s.curvature));
            weight += s.curvature * s.curvature;
            weighted += s.curvature * s.curvature * static_cast<float>(k - r.first);
        }
        const float apexOffset = weight > 0.0f ? weighted / weight * m_main.m_spacing : 0.0f;
        corner.angle = fabsf(angle);
        if (corner.angle < k_cornerMinAngle)
            continue;
        corner.direction = r.direction;
        corner.start = st[r.first % count].s;
        corner.end = st[r.last % count].s;
        corner.apex = m_main.Wrap(corner.start + apexOffset);
        corner.radius = 1.0f / peak;
        if (corner.angle > k_hairpinMinAngle && corner.radius < k_hairpinMaxRadius)
            corner.type = CornerType::Hairpin;
        else if (corner.radius < 60.0f)
            corner.type = CornerType::Slow;
        else if (corner.radius < 130.0f)
            corner.type = CornerType::Medium;
        else
            corner.type = CornerType::Fast;
        m_corners.push_back(corner);
    }

    std::sort(m_corners.begin(), m_corners.end(),
              [](const TrackCorner& a, const TrackCorner& b) { return a.start < b.start; });
    const int corners = static_cast<int>(m_corners.size());
    for (int i = 0; i < corners; ++i)
    {
        m_corners[i].number = i + 1;
        if (corners < 2)
            continue;
        TrackCorner& a = m_corners[i];
        TrackCorner& b = m_corners[(i + 1) % corners];
        if (a.direction != b.direction && m_main.Wrap(b.start - a.end) < k_chicaneGap &&
            a.radius < k_chicaneMaxRadius && b.radius < k_chicaneMaxRadius)
            a.chicane = b.chicane = true;
    }
}

const TrackCorner* TrackNav::CornerAt(float s) const
{
    s = m_main.Wrap(s);
    for (const TrackCorner& c : m_corners)
        if (m_main.Wrap(s - c.start) <= m_main.Wrap(c.end - c.start))
            return &c;
    return nullptr;
}

const TrackCorner* TrackNav::NextCorner(float s) const
{
    if (m_corners.empty())
        return nullptr;
    if (const TrackCorner* c = CornerAt(s))
        return c;
    s = m_main.Wrap(s);
    for (const TrackCorner& c : m_corners)
        if (c.start > s)
            return &c;
    return &m_corners.front();
}

bool TrackNav::InPitLane(XMFLOAT3 position) const
{
    if (m_pitLane.Empty())
        return false;
    const TrackProjection pit = m_pitLane.Project(position);
    if (pit.distance >= m_main.Project(position).distance)
        return false;
    const TrackStation st = m_pitLane.Sample(pit.s);
    const TrackSide& side = st.Side(pit.lateral < 0.0f ? TrackSideIndex::Left : TrackSideIndex::Right);
    return fabsf(pit.lateral) <= side.drivable;
}

const TrackReferenceLine* TrackNav::Line(const std::string& name) const
{
    for (const TrackReferenceLine& line : m_lines)
        if (line.name == name)
            return &line;
    return nullptr;
}

} // namespace Sector4
