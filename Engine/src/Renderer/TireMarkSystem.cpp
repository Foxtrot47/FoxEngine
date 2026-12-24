#include "Engine/Renderer/TireMarkSystem.h"

#include <algorithm>
#include <cmath>

namespace SE {

using namespace DirectX;

namespace {

constexpr float k_surfaceOffset   = 0.040f; // m above the road surface (pairs with the decal pipeline's depth bias)
constexpr float k_minSegmentLen   = 0.18f;  // m between emitted ribbon quads
constexpr float k_maxSegmentLen   = 4.0f;   // m; larger jumps (reset/teleport) break the trail
constexpr float k_vTilesPerMeter  = 1.25f;
constexpr float k_maxOpacity      = 0.85f;
constexpr float k_markThreshold   = 0.02f;

uint32_t PackWhiteAlpha(float alpha)
{
    const uint32_t a = static_cast<uint32_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f);
    return 0x00FFFFFFu | (a << 24);
}

XMVECTOR Load(const XMFLOAT3& v) { return XMLoadFloat3(&v); }
XMFLOAT3 Store(FXMVECTOR v) { XMFLOAT3 out; XMStoreFloat3(&out, v); return out; }

} // namespace

bool TireMarkSystem::Init(Rhi::Device& device, AssetHandle<Texture2D> texture)
{
    m_texture = std::move(texture);

    SubMeshInfo info;
    info.alphaMode  = AlphaMode::Transparent;
    info.decal      = true;
    info.decalOrder = 10;
    info.vertexTint = VertexTint::MultiplyAlpha;
    if (!m_mesh.CreateDynamicQuadMesh(device, k_maxSegments, info))
        return false;

    m_mats.clear();
    ForwardPipeline::SubMat mat;
    mat.albedo         = m_texture;
    mat.tint           = m_texture ? XMFLOAT3{ 1.0f, 1.0f, 1.0f } : XMFLOAT3{ 0.06f, 0.06f, 0.06f };
    mat.roughnessScale = 0.72f;
    mat.alphaMode      = AlphaMode::Transparent;
    mat.decal          = true;
    mat.decalOrder     = 10;
    mat.vertexTint     = VertexTint::MultiplyAlpha;
    m_mats.push_back(mat);

    m_positions.assign(static_cast<size_t>(k_maxSegments) * 4, MeshVertexPos{});
    m_attrs.assign(static_cast<size_t>(k_maxSegments) * 4, MeshVertexAttrs{});
    m_head  = 0;
    m_uploaded = 0;
    m_count = 0;
    m_dirty = false;
    m_ready = true;
    return true;
}

void TireMarkSystem::Clear()
{
    m_head  = 0;
    m_uploaded = 0;
    m_count = 0;
    m_dirty = true;
}

void TireMarkSystem::UpdateWheel(TrailState& trail, const WheelTelemetry& wt, float tireWidth)
{
    if (!m_ready)
        return;

    const bool grounded = wt.contact && wt.load > 200.0f;
    const float markIntensity = grounded && wt.smokeIntensity > k_markThreshold
        ? std::clamp(wt.smokeIntensity * 1.35f, 0.0f, 1.0f)
        : 0.0f;

    if (markIntensity <= 0.0f)
    {
        if (trail.active && trail.hasSegment && grounded)
        {
            const XMVECTOR n = XMVector3Normalize(Load(wt.contactNormal));
            const XMVECTOR pos = XMVectorAdd(Load(wt.contactPoint), XMVectorScale(n, k_surfaceOffset));
            const XMVECTOR delta = XMVectorSubtract(pos, Load(trail.lastPos));
            const float len = XMVectorGetX(XMVector3Length(delta));
            if (len > 0.05f && len < k_maxSegmentLen)
            {
                const XMVECTOR proj = XMVectorSubtract(delta, XMVectorScale(n, XMVectorGetX(XMVector3Dot(delta, n))));
                if (XMVectorGetX(XMVector3LengthSq(proj)) > 1e-6f)
                {
                    const XMVECTOR dir  = XMVector3Normalize(proj);
                    const XMVECTOR side = XMVector3Normalize(XMVector3Cross(n, dir));
                    const float halfW   = tireWidth * 0.46f;
                    const XMFLOAT3 curL = Store(XMVectorSubtract(pos, XMVectorScale(side, halfW)));
                    const XMFLOAT3 curR = Store(XMVectorAdd(pos, XMVectorScale(side, halfW)));
                    AppendQuad(trail.lastLeft, trail.lastRight, curL, curR,
                               Store(n), Store(side), Store(dir),
                               trail.vCoord, trail.vCoord + len * k_vTilesPerMeter,
                               trail.lastAlpha, 0.0f);
                }
            }
        }
        trail.active = false;
        trail.hasSegment = false;
        return;
    }

    const XMVECTOR n = XMVector3Normalize(Load(wt.contactNormal));
    const XMVECTOR posV = XMVectorAdd(Load(wt.contactPoint), XMVectorScale(n, k_surfaceOffset));
    const XMFLOAT3 pos = Store(posV);

    if (!trail.active)
    {
        trail.active     = true;
        trail.hasSegment = false;
        trail.lastPos    = pos;
        trail.lastAlpha  = 0.0f;
        trail.vCoord     = 0.0f;
        return;
    }

    const XMVECTOR delta = XMVectorSubtract(posV, Load(trail.lastPos));
    const float segLen = XMVectorGetX(XMVector3Length(delta));
    if (segLen > k_maxSegmentLen)
    {
        // Teleported or reset: start a fresh trail without stretching across the map.
        trail.hasSegment = false;
        trail.lastPos    = pos;
        trail.lastAlpha  = 0.0f;
        trail.vCoord     = 0.0f;
        return;
    }
    if (segLen < k_minSegmentLen)
        return;

    const XMVECTOR proj = XMVectorSubtract(delta, XMVectorScale(n, XMVectorGetX(XMVector3Dot(delta, n))));
    if (XMVectorGetX(XMVector3LengthSq(proj)) < 1e-6f)
        return;

    const XMVECTOR dir  = XMVector3Normalize(proj);
    const XMVECTOR side = XMVector3Normalize(XMVector3Cross(n, dir));
    const float halfW   = tireWidth * 0.46f;

    const XMFLOAT3 currL = Store(XMVectorSubtract(posV, XMVectorScale(side, halfW)));
    const XMFLOAT3 currR = Store(XMVectorAdd(posV, XMVectorScale(side, halfW)));
    XMFLOAT3 prevL = trail.lastLeft;
    XMFLOAT3 prevR = trail.lastRight;
    float prevAlpha = trail.lastAlpha;
    if (!trail.hasSegment)
    {
        const XMVECTOR prevV = Load(trail.lastPos);
        prevL = Store(XMVectorSubtract(prevV, XMVectorScale(side, halfW)));
        prevR = Store(XMVectorAdd(prevV, XMVectorScale(side, halfW)));
        prevAlpha = 0.0f;
    }

    const float v1 = trail.vCoord + segLen * k_vTilesPerMeter;
    const float alpha1 = markIntensity * k_maxOpacity;
    AppendQuad(prevL, prevR, currL, currR, Store(n), Store(side), Store(dir),
               trail.vCoord, v1, prevAlpha, alpha1);

    trail.lastPos    = pos;
    trail.lastLeft   = currL;
    trail.lastRight  = currR;
    trail.lastAlpha  = alpha1;
    trail.vCoord     = v1;
    trail.hasSegment = true;
}

void TireMarkSystem::AppendQuad(const XMFLOAT3& p0L, const XMFLOAT3& p0R,
                                const XMFLOAT3& p1L, const XMFLOAT3& p1R,
                                const XMFLOAT3& normal, const XMFLOAT3& side,
                                const XMFLOAT3& dir,
                                float v0, float v1, float alpha0, float alpha1)
{
    const uint32_t slot = m_head % k_maxSegments;
    const size_t base = static_cast<size_t>(slot) * 4;
    const uint32_t c0 = PackWhiteAlpha(alpha0);
    const uint32_t c1 = PackWhiteAlpha(alpha1);

    // Clockwise when viewed from +normal: p0L -> p1L -> p1R -> p0R.
    m_positions[base + 0] = { p0L.x, p0L.y, p0L.z };
    m_positions[base + 1] = { p1L.x, p1L.y, p1L.z };
    m_positions[base + 2] = { p1R.x, p1R.y, p1R.z };
    m_positions[base + 3] = { p0R.x, p0R.y, p0R.z };

    auto makeAttr = [&](float u, float v, uint32_t color) {
        MeshVertexAttrs a;
        a.nx = normal.x; a.ny = normal.y; a.nz = normal.z;
        a.u  = u;        a.v  = v;
        a.tx = side.x;   a.ty = side.y;   a.tz = side.z;
        a.bx = dir.x;    a.by = dir.y;    a.bz = dir.z;
        a.color = color;
        return a;
    };
    m_attrs[base + 0] = makeAttr(0.0f, v0, c0);
    m_attrs[base + 1] = makeAttr(0.0f, v1, c1);
    m_attrs[base + 2] = makeAttr(1.0f, v1, c1);
    m_attrs[base + 3] = makeAttr(1.0f, v0, c0);

    ++m_head;
    if (m_count < k_maxSegments)
        ++m_count;
    m_dirty = true;
}

void TireMarkSystem::Flush(Rhi::Device& device)
{
    if (!m_ready || !m_dirty)
        return;
    m_dirty = false;
    if (m_count == 0)
    {
        m_mesh.SetDynamicRange(0, AABB{});
        return;
    }
    const uint32_t vertCount = m_count * 4;
    AABB bounds;
    bounds.min = { m_positions[0].x, m_positions[0].y, m_positions[0].z };
    bounds.max = bounds.min;
    for (uint32_t i = 1; i < vertCount; ++i)
    {
        const auto& p = m_positions[i];
        bounds.min.x = (std::min)(bounds.min.x, p.x);
        bounds.min.y = (std::min)(bounds.min.y, p.y);
        bounds.min.z = (std::min)(bounds.min.z, p.z);
        bounds.max.x = (std::max)(bounds.max.x, p.x);
        bounds.max.y = (std::max)(bounds.max.y, p.y);
        bounds.max.z = (std::max)(bounds.max.z, p.z);
    }
    m_mesh.SetDynamicRange(m_count * 6, bounds);

    // Only the new ring slots, in two parts when they wrap around.
    uint32_t pending = (std::min)(m_head - m_uploaded, k_maxSegments);
    m_uploaded = m_head;
    while (pending > 0)
    {
        const uint32_t slot  = (m_head - pending) % k_maxSegments;
        const uint32_t count = (std::min)(pending, k_maxSegments - slot);
        m_mesh.UpdateDynamicVertices(device, slot * 4, &m_positions[size_t(slot) * 4], &m_attrs[size_t(slot) * 4],
                                     count * 4);
        pending -= count;
    }
}

void TireMarkSystem::Submit(ForwardPipeline& pipeline) const
{
    if (!m_ready || m_count == 0)
        return;
    pipeline.SubmitMesh(m_mesh, XMMatrixIdentity(), m_mats,
                        /*transparent=*/false, nullptr, /*receiveDecals=*/false);
}

} // namespace SE
