#include "Engine/Renderer/RacingLineAssist.h"

#include <algorithm>
#include <cmath>
#include "Engine/AI/TrackNav.h"
#include "Engine/Physics/PhysicsWorld.h"

namespace SE {

using namespace DirectX;

namespace {

constexpr int k_stationsPerArrow = 2;     // ~4 m between chevrons
constexpr uint32_t k_maxQuads = 256;      // per shade: two per chevron
// Seen from a chase camera the ground is foreshortened about 5:1 along the
// line, so the arms are deep along it.
constexpr float k_arrowWidth = 2.2f;      // m, tail to tail
constexpr float k_arrowLength = 1.5f;     // m, tails to tip
constexpr float k_arrowThickness = 1.2f;  // m, of each arm along the line
constexpr float k_surfaceOffset = 0.04f;  // m above the ground hit
constexpr float k_probeAbove = 3.0f;      // m: ground ray starts this far above the line
constexpr float k_opacity = 0.95f;
constexpr float k_nearStart = 4.0f;       // m ahead of the car: first chevron fades in
constexpr float k_nearFull = 12.0f;
constexpr float k_lookAheadTime = 3.5f;   // s of driving shown ahead
constexpr float k_minLookAhead = 60.0f;   // m
constexpr float k_maxLookAhead = 300.0f;  // m
constexpr float k_farFade = 0.3f;         // share of the look-ahead fading out
// Share of the car's limits the arrows plan with: at full pedal, laps recorded in
// LMU brake at 92 % (median) of what the envelope allows.
constexpr float k_driverGrip = 0.97f;
constexpr float k_driverBraking = 0.92f;

// Share of a chevron's speed ceiling where the colour starts turning from green,
// and where it is fully red (yellow at the ceiling itself).
constexpr float k_greenBelow = 0.94f;
constexpr float k_redAbove = 1.04f;

// Linear albedo and glow.
constexpr XMFLOAT3 k_green = { 0.00f, 0.45f, 0.03f };
constexpr XMFLOAT3 k_yellow = { 0.85f, 0.50f, 0.00f };
constexpr XMFLOAT3 k_red = { 0.75f, 0.00f, 0.00f };
// Kept moderate: brighter saturates to pastel through the tone map.
constexpr float k_glow = 0.6f;
// A chevron takes the mean ceiling of the stations this near: single-station
// kinks in the line do not change its colour.
constexpr int k_ceilingWindow = 2;

XMVECTOR Load(const XMFLOAT3& v) { return XMLoadFloat3(&v); }
XMFLOAT3 Store(FXMVECTOR v)
{
    XMFLOAT3 out;
    XMStoreFloat3(&out, v);
    return out;
}

XMFLOAT3 ShadeColor(float urgency)
{
    const bool upper = urgency > 0.5f;
    return Store(XMVectorLerp(Load(upper ? k_yellow : k_green), Load(upper ? k_red : k_yellow),
                              upper ? 2.0f * urgency - 1.0f : 2.0f * urgency));
}

uint32_t PackWhiteAlpha(float alpha)
{
    const uint32_t a = static_cast<uint32_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f);
    return 0x00FFFFFFu | (a << 24);
}

} // namespace

bool RacingLineAssist::Init(ID3D11Device* device, AssetManager& assets)
{
    // A plain transparent mesh 4 cm above the ground, not a mesh decal: through the
    // decal pass's depth and raster state the chevrons broke into dashes.
    SubMeshInfo info;
    info.alphaMode = AlphaMode::Transparent;
    info.vertexTint = VertexTint::MultiplyAlpha;
    // Every sampled slot gets a texture: a null one leaves the previous draw's bound.
    const AssetHandle<Texture2D> white = assets.GetDefaultWhite();
    const AssetHandle<Texture2D> flatNormal = assets.GetDefaultNormal();
    for (int shade = 0; shade < k_shades; ++shade)
    {
        const XMFLOAT3 color = ShadeColor(static_cast<float>(shade) / (k_shades - 1));
        Layer& layer = m_layers[shade];
        if (!layer.mesh.CreateDynamicQuadMesh(device, k_maxQuads, info))
            return false;
        ForwardPipeline::SubMat mat;
        mat.albedo = white;
        mat.roughness = white;
        mat.normal = flatNormal;
        mat.tint = color;
        mat.roughnessScale = 0.6f;
        mat.receiveShadows = false; // a driving aid, not paint: no shadow from the car over it
        mat.alphaMode = AlphaMode::Transparent;
        mat.vertexTint = VertexTint::MultiplyAlpha;
        mat.emissive = white;
        mat.emissiveColor = color;
        mat.emissiveIntensity = k_glow;
        layer.materials = { mat };
        layer.positions.assign(static_cast<size_t>(k_maxQuads) * 4, MeshVertexPos {});
        layer.attrs.assign(static_cast<size_t>(k_maxQuads) * 4, MeshVertexAttrs {});
    }
    m_ready = true;
    return true;
}

float RacingLineAssist::Urgency(float carSpeed, float ceiling)
{
    const float share = carSpeed / (std::max)(ceiling, 0.1f);
    const float t = share < 1.0f ? 0.5f * (share - k_greenBelow) / (1.0f - k_greenBelow)
                                 : 0.5f + 0.5f * (share - 1.0f) / (k_redAbove - 1.0f);
    return std::clamp(t, 0.0f, 1.0f);
}

void RacingLineAssist::Clear()
{
    m_arrows.clear();
    m_set.reset();
    m_visible = false;
}

void RacingLineAssist::Build(const TrackPath& main, const std::shared_ptr<const RacingLineSet>& set,
                             const PhysicsWorld& physics)
{
    if (IsBuiltFor(set.get()))
        return;
    Clear();
    const RacingLine* line = set ? set->Optimal() : nullptr;
    const auto& st = main.Stations();
    const size_t n = st.size();
    if (!line || line->lateral.size() != n || n < 3)
        return;
    SpeedProfileScale scale;
    scale.grip = k_driverGrip;
    scale.braking = k_driverBraking;
    const std::vector<float> ceiling = ComputeSpeedCeiling(main, line->lateral, set->envelope, scale);
    const auto point = [&](size_t i) {
        return XMVectorAdd(Load(st[i].position), XMVectorScale(Load(st[i].right), line->lateral[i]));
    };
    for (size_t i = 0; i < n; i += k_stationsPerArrow)
    {
        const TrackStation& station = st[i];
        const XMVECTOR centre = point(i);
        XMVECTOR up = Load(station.up);
        XMVECTOR ground = centre;
        Ray ray;
        ray.origin = Store(XMVectorAdd(centre, XMVectorScale(up, k_probeAbove)));
        ray.direction = Store(XMVectorNegate(up));
        PhysicsWorld::RaycastHit hit;
        if (physics.Raycast(ray, hit, 2.0f * k_probeAbove, k_invalidBody, /*ignoreVehicles=*/true))
        {
            ground = Load(hit.point);
            if (XMVectorGetX(XMVector3Dot(Load(hit.normal), up)) > 0.7f)
                up = XMVector3Normalize(Load(hit.normal));
        }
        const XMVECTOR along = XMVectorSubtract(point((i + 1) % n), point((i + n - 1) % n));
        XMVECTOR forward = XMVectorSubtract(along, XMVectorScale(up, XMVectorGetX(XMVector3Dot(along, up))));
        if (XMVectorGetX(XMVector3LengthSq(forward)) < 1e-6f)
            continue;
        forward = XMVector3Normalize(forward);
        XMVECTOR side = XMVector3Normalize(XMVector3Cross(up, forward));
        if (XMVectorGetX(XMVector3Dot(side, Load(station.right))) < 0.0f)
            side = XMVectorNegate(side);

        Arrow arrow;
        arrow.s = station.s;
        for (int k = -k_ceilingWindow; k <= k_ceilingWindow; ++k)
            arrow.ceiling += ceiling[(i + n + k) % n] / (2 * k_ceilingWindow + 1);
        arrow.centre = Store(XMVectorAdd(ground, XMVectorScale(up, k_surfaceOffset)));
        arrow.forward = Store(forward);
        arrow.side = Store(side);
        arrow.normal = Store(up);
        m_arrows.push_back(arrow);
    }
    m_set = set;
    m_lapLength = main.Length();
}

void RacingLineAssist::AppendArrow(Layer& layer, const Arrow& arrow, float alpha)
{
    if (layer.quads + 2 > k_maxQuads)
        return;
    const XMVECTOR c = Load(arrow.centre);
    const XMVECTOR f = Load(arrow.forward);
    const XMVECTOR r = Load(arrow.side);
    const auto at = [&](float x, float y) { return Store(XMVectorAdd(c, XMVectorAdd(XMVectorScale(r, x), XMVectorScale(f, y)))); };
    const float w = 0.5f * k_arrowWidth, l = 0.5f * k_arrowLength, t = k_arrowThickness;
    // Two arms of a chevron pointing along the line; each quad clockwise seen from above.
    const XMFLOAT3 arms[2][4] = {
        { at(-w, -l - t), at(-w, -l), at(0.0f, l), at(0.0f, l - t) },
        { at(0.0f, l - t), at(0.0f, l), at(w, -l), at(w, -l - t) },
    };
    const uint32_t color = PackWhiteAlpha(alpha);
    for (const auto& quad : arms)
    {
        const size_t base = static_cast<size_t>(layer.quads) * 4;
        for (int k = 0; k < 4; ++k)
        {
            layer.positions[base + k] = { quad[k].x, quad[k].y, quad[k].z };
            MeshVertexAttrs& a = layer.attrs[base + k];
            a.nx = arrow.normal.x; a.ny = arrow.normal.y; a.nz = arrow.normal.z;
            a.tx = arrow.side.x;   a.ty = arrow.side.y;   a.tz = arrow.side.z;
            a.bx = arrow.forward.x; a.by = arrow.forward.y; a.bz = arrow.forward.z;
            a.u = (k == 2 || k == 3) ? 1.0f : 0.0f;
            a.v = (k == 1 || k == 2) ? 1.0f : 0.0f;
            a.color = color;
        }
        ++layer.quads;
    }
}

void RacingLineAssist::Upload(ID3D11DeviceContext* ctx)
{
    if (!m_ready)
        return;
    for (Layer& layer : m_layers)
        layer.quads = 0;
    AABB bounds;
    bool any = false;
    if (m_visible && !m_arrows.empty())
    {
        const float lookAhead = std::clamp(m_carSpeed * k_lookAheadTime, k_minLookAhead, k_maxLookAhead);
        const float fadeStart = lookAhead * (1.0f - k_farFade);
        for (const Arrow& arrow : m_arrows)
        {
            float ahead = std::fmod(arrow.s - m_carS, m_lapLength);
            if (ahead < 0.0f)
                ahead += m_lapLength;
            if (ahead < k_nearStart || ahead > lookAhead)
                continue;
            float alpha = k_opacity * std::clamp((ahead - k_nearStart) / (k_nearFull - k_nearStart), 0.0f, 1.0f);
            if (ahead > fadeStart)
                alpha *= 1.0f - (ahead - fadeStart) / (lookAhead - fadeStart);
            if (alpha <= 0.01f)
                continue;
            const int shade = static_cast<int>(Urgency(m_carSpeed, arrow.ceiling) * (k_shades - 1) + 0.5f);
            AppendArrow(m_layers[shade], arrow, alpha);
            const float reach = k_arrowWidth + k_arrowThickness;
            const AABB box = AABB::FromCenterExtents(arrow.centre, { reach, reach, reach });
            if (!any)
                bounds = box;
            else
            {
                bounds.min = { (std::min)(bounds.min.x, box.min.x), (std::min)(bounds.min.y, box.min.y),
                               (std::min)(bounds.min.z, box.min.z) };
                bounds.max = { (std::max)(bounds.max.x, box.max.x), (std::max)(bounds.max.y, box.max.y),
                               (std::max)(bounds.max.z, box.max.z) };
            }
            any = true;
        }
    }
    for (Layer& layer : m_layers)
        layer.mesh.UpdateDynamicSubMesh(ctx, layer.positions.data(), layer.attrs.data(), layer.quads * 4,
                                        layer.quads * 6, bounds);
}

void RacingLineAssist::Submit(ForwardPipeline& pipeline) const
{
    if (!m_ready)
        return;
    for (const Layer& layer : m_layers)
        if (layer.quads > 0)
            pipeline.SubmitMesh(layer.mesh, XMMatrixIdentity(), layer.materials,
                                /*transparent=*/false, nullptr, /*receiveDecals=*/false);
}

} // namespace SE
