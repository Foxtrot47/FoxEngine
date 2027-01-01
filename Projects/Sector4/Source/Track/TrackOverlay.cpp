#include "Track/TrackOverlay.h"
#include <algorithm>
#include <array>
#include <vector>
#include "AI/TrackNav.h"
#include "Engine/Renderer/ForwardPipeline.h"
#include "Track/RacingLinePlanner.h"

using namespace DirectX;

namespace Sector4 {

void DrawTrackOverlay(ForwardPipeline& pipeline, const XMFLOAT3& eyePosition, const TrackNav& track, const RacingLinePlanner& lines)
{
    constexpr float k_range = 400.0f; // m from the camera
    static constexpr float k_lift = 0.08f; // above the ground, against z-fighting
    const XMVECTOR eye = XMLoadFloat3(&eyePosition);
    const auto at = [&](const TrackStation& st, float lateral, float lift = k_lift) {
        XMFLOAT3 out;
        XMStoreFloat3(&out, XMVectorAdd(XMLoadFloat3(&st.position),
                                        XMVectorAdd(XMVectorScale(XMLoadFloat3(&st.right), lateral),
                                                    XMVectorScale(XMLoadFloat3(&st.up), lift))));
        return out;
    };
    const auto inRange = [&](const TrackStation& st) {
        return XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(XMLoadFloat3(&st.position), eye))) < k_range * k_range;
    };

    std::vector<XMFLOAT3> centre, legal, kerb, drivable, wall;
    const auto addPath = [&](const TrackPath& path, std::vector<XMFLOAT3>& centreLines, std::vector<XMFLOAT3>& legalLines) {
        const auto& st = path.Stations();
        const size_t count = st.size();
        const size_t segments = path.Closed() ? count : count - 1;
        const auto edge = [&](std::vector<XMFLOAT3>& out, const TrackStation& a, const TrackStation& b, float la, float lb) {
            out.push_back(at(a, la));
            out.push_back(at(b, lb));
        };
        for (size_t i = 0; i < segments; ++i)
        {
            const TrackStation& a = st[i];
            const TrackStation& b = st[(i + 1) % count];
            if (!inRange(a))
                continue;
            centreLines.push_back(at(a, 0.0f));
            centreLines.push_back(at(b, 0.0f));
            for (int side = 0; side < 2; ++side)
            {
                const float sign = side == 0 ? -1.0f : 1.0f;
                const TrackSide& sa = a.sides[side];
                const TrackSide& sb = b.sides[side];
                edge(legalLines, a, b, sign * sa.legal, sign * sb.legal);
                if (sa.kerb.Present() && sb.kerb.Present())
                    edge(kerb, a, b, sign * sa.kerb.outer, sign * sb.kerb.outer);
                // Drivable edges and walls sit on barrier faces: draw them just inside.
                constexpr float k_inset = 0.1f;
                edge(drivable, a, b, sign * (sa.drivable - k_inset), sign * (sb.drivable - k_inset));
                if (sa.wall < TrackSide::k_noWall && sb.wall < TrackSide::k_noWall)
                {
                    wall.push_back(at(a, sign * (sa.wall - k_inset), 0.5f));
                    wall.push_back(at(b, sign * (sb.wall - k_inset), 0.5f));
                }
            }
        }
    };
    addPath(track.Main(), centre, legal);
    std::vector<XMFLOAT3> pitCentre, pitLegal;
    if (const TrackPath* pit = track.PitLane())
        addPath(*pit, pitCentre, pitLegal);

    // Corners: a post at the apex and bars across the legal band at entry and
    // exit, coloured by type.
    std::array<std::vector<XMFLOAT3>, 4> corners;
    const TrackPath& main = track.Main();
    for (const TrackCorner& c : track.Corners())
    {
        std::vector<XMFLOAT3>& lines = corners[static_cast<int>(c.type)];
        const TrackStation apex = main.Sample(c.apex);
        if (!inRange(apex))
            continue;
        const float inside = c.direction > 0 ? apex.Side(TrackSideIndex::Right).legal
                                             : -apex.Side(TrackSideIndex::Left).legal;
        lines.push_back(at(apex, inside, 0.0f));
        lines.push_back(at(apex, inside, 4.0f));
        for (const float s : { c.start, c.end })
        {
            const TrackStation st = main.Sample(s);
            lines.push_back(at(st, -st.Side(TrackSideIndex::Left).legal));
            lines.push_back(at(st, st.Side(TrackSideIndex::Right).legal));
        }
    }
    std::vector<XMFLOAT3> start;
    {
        const TrackStation& st = main.Stations().front();
        if (inRange(st))
        {
            start.push_back(at(st, -st.Side(TrackSideIndex::Left).drivable, 0.15f));
            start.push_back(at(st, st.Side(TrackSideIndex::Right).drivable, 0.15f));
        }
    }

    pipeline.DrawLines(drivable, { 1.0f, 0.45f, 0.0f });
    pipeline.DrawLines(legal, { 0.1f, 1.0f, 0.2f });
    pipeline.DrawLines(kerb, { 1.0f, 0.1f, 0.1f });
    pipeline.DrawLines(wall, { 1.0f, 0.1f, 1.0f });
    pipeline.DrawLines(centre, { 0.9f, 0.9f, 0.9f });
    pipeline.DrawLines(pitCentre, { 0.2f, 0.5f, 1.0f });
    pipeline.DrawLines(pitLegal, { 0.2f, 0.5f, 1.0f });
    pipeline.DrawLines(start, { 0.0f, 1.0f, 1.0f });
    const XMFLOAT3 cornerColors[4] = { { 1.0f, 0.0f, 0.0f }, { 1.0f, 0.55f, 0.0f }, { 1.0f, 1.0f, 0.0f }, { 0.3f, 1.0f, 0.3f } };
    for (int type = 0; type < 4; ++type)
        pipeline.DrawLines(corners[type], cornerColors[type]);

    // Planned optimal lines, coloured by speed: red slow through yellow to blue fast.
    constexpr int k_speedBins = 6;
    constexpr float k_slow = 15.0f, k_fast = 75.0f; // m/s
    std::array<std::vector<XMFLOAT3>, k_speedBins> bins;
    for (const auto& [path, set] : lines.GetAll())
    {
        const RacingLine* line = set->Optimal();
        const auto& st = main.Stations();
        if (!line || line->lateral.size() != st.size())
            continue;
        for (size_t i = 0; i < st.size(); ++i)
        {
            if (!inRange(st[i]))
                continue;
            const size_t j = (i + 1) % st.size();
            const float t = std::clamp((line->speed[i] - k_slow) / (k_fast - k_slow), 0.0f, 0.999f);
            auto& bin = bins[static_cast<int>(t * k_speedBins)];
            bin.push_back(at(st[i], line->lateral[i], 0.12f));
            bin.push_back(at(st[j], line->lateral[j], 0.12f));
        }
    }
    const XMFLOAT3 speedColors[k_speedBins] = { { 1.0f, 0.0f, 0.0f }, { 1.0f, 0.5f, 0.0f }, { 1.0f, 1.0f, 0.0f },
                                                 { 0.4f, 1.0f, 0.2f }, { 0.0f, 0.9f, 1.0f }, { 0.2f, 0.3f, 1.0f } };
    for (int b = 0; b < k_speedBins; ++b)
        pipeline.DrawLines(bins[b], speedColors[b]);
}

} // namespace Sector4
