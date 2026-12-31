#include "Engine/Renderer/OcclusionCuller.h"
#include "Engine/Core/Logger.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

using namespace DirectX;

namespace SE {

namespace {

constexpr float k_maxCameraMove = 5.0f;  // metres; beyond it the capture is another place (camera cut)
constexpr float k_minBoxDepth   = 0.05f; // metres; a nearer box may cross the near plane
constexpr float k_relativeBias  = 0.002f; // a surface must not hide its own box
constexpr float k_absoluteBias  = 0.02f;  // metres
constexpr float k_pixelMargin   = 1.0f;   // the capture was jittered by up to half a pixel
constexpr int   k_maxLookup     = 8;      // texels per axis read by one query

} // namespace

void OcclusionGrid::Build(const View& view, const void* rows, uint32_t rowPitch, const std::vector<AABB>& moving)
{
    // Temporal jitter opens and closes sub-pixel gaps. While the camera rests, keep what
    // any of its frames saw, so that nothing behind such a gap flickers.
    const bool resting = !m_mips.empty() && std::memcmp(&m_view, &view, sizeof(View)) == 0;
    m_view = view;
    m_mips.resize(1);
    Mip& base = m_mips[0];
    base.width  = static_cast<int>(BlockCount(view.width));
    base.height = static_cast<int>(BlockCount(view.height));
    if (!resting)
        base.texels.assign(static_cast<size_t>(base.width) * base.height, { FLT_MAX, 0.0f });
    for (int y = 0; y < base.height; ++y)
    {
        const Range* src = reinterpret_cast<const Range*>(static_cast<const char*>(rows) +
                                                          static_cast<size_t>(y) * rowPitch);
        Range* dst = &base.texels[static_cast<size_t>(y) * base.width];
        for (int x = 0; x < base.width; ++x)
        {
            dst[x].nearest  = (std::min)(dst[x].nearest, src[x].nearest);
            dst[x].farthest = (std::max)(dst[x].farthest, src[x].farthest);
        }
    }
    for (const AABB& box : moving)
        Uncover(box);

    while (m_mips.back().width > 1 || m_mips.back().height > 1)
    {
        const Mip& src = m_mips.back();
        Mip dst;
        dst.width  = (src.width + 1) / 2;
        dst.height = (src.height + 1) / 2;
        dst.texels.assign(static_cast<size_t>(dst.width) * dst.height, { FLT_MAX, 0.0f });
        for (int y = 0; y < src.height; ++y)
            for (int x = 0; x < src.width; ++x)
            {
                const Range& s = src.texels[static_cast<size_t>(y) * src.width + x];
                Range& d = dst.texels[static_cast<size_t>(y / 2) * dst.width + x / 2];
                d.nearest  = (std::min)(d.nearest, s.nearest);
                d.farthest = (std::max)(d.farthest, s.farthest);
            }
        m_mips.push_back(std::move(dst));
    }
}

void OcclusionGrid::SetCurrentCamera(FXMMATRIX view, CXMMATRIX proj, const XMFLOAT3& eye)
{
    m_usable = !m_mips.empty();
    if (!m_usable)
        return;
    m_moved  = XMVectorGetX(XMVector3Length(XMLoadFloat3(&eye) - XMLoadFloat3(&m_view.eye)));
    m_usable = m_moved <= k_maxCameraMove;

    const XMMATRIX captured = XMLoadFloat4x4(&m_view.view);
    const XMVECTOR epsilon  = XMVectorReplicate(1e-5f);
    m_sameView = m_moved < 1e-4f && XMVector3NearEqual(captured.r[0], view.r[0], epsilon) &&
                 XMVector3NearEqual(captured.r[1], view.r[1], epsilon) &&
                 XMVector3NearEqual(captured.r[2], view.r[2], epsilon) &&
                 std::fabs(XMVectorGetX(proj.r[0]) - m_view.proj._11) < 1e-5f &&
                 std::fabs(XMVectorGetY(proj.r[1]) - m_view.proj._22) < 1e-5f;
}

OcclusionGrid::Footprint OcclusionGrid::Project(const AABB& world) const
{
    const XMMATRIX view = XMLoadFloat4x4(&m_view.view);
    const XMFLOAT3 c = world.Center(), e = world.Extents();
    const XMVECTOR center = XMVector3Transform(XMLoadFloat3(&c), view);
    const XMVECTOR axisX = view.r[0] * e.x, axisY = view.r[1] * e.y, axisZ = view.r[2] * e.z;
    const float reach = std::fabs(XMVectorGetZ(axisX)) + std::fabs(XMVectorGetZ(axisY)) + std::fabs(XMVectorGetZ(axisZ));
    Footprint out = {};
    out.nearest  = XMVectorGetZ(center) - reach;
    out.farthest = XMVectorGetZ(center) + reach;
    if (out.nearest < k_minBoxDepth)
        return out;

    XMVECTOR lo = XMVectorReplicate(FLT_MAX), hi = XMVectorReplicate(-FLT_MAX);
    for (int i = 0; i < 8; ++i)
    {
        const XMVECTOR corner = center + (i & 1 ? axisX : -axisX) + (i & 2 ? axisY : -axisY) +
                                (i & 4 ? axisZ : -axisZ);
        const XMVECTOR onScreen = corner / XMVectorSplatZ(corner);
        lo = XMVectorMin(lo, onScreen);
        hi = XMVectorMax(hi, onScreen);
    }
    const float width = static_cast<float>(m_view.width), height = static_cast<float>(m_view.height);
    const float scaleX = m_view.proj._11 * 0.5f * width, scaleY = m_view.proj._22 * 0.5f * height;
    out.minX = width * 0.5f + XMVectorGetX(lo) * scaleX - k_pixelMargin;
    out.maxX = width * 0.5f + XMVectorGetX(hi) * scaleX + k_pixelMargin;
    out.minY = height * 0.5f - XMVectorGetY(hi) * scaleY - k_pixelMargin;
    out.maxY = height * 0.5f - XMVectorGetY(lo) * scaleY + k_pixelMargin;
    return out;
}

void OcclusionGrid::Uncover(const AABB& moving)
{
    if (!moving.IsValid())
        return;
    const float width = static_cast<float>(m_view.width), height = static_cast<float>(m_view.height);
    Footprint box = Project(moving);
    if (box.farthest < 0.0f)
        return;
    if (box.nearest < k_minBoxDepth) // around the camera: it may be anywhere on the screen
    {
        box.minX = box.minY = 0.0f;
        box.maxX = width;
        box.maxY = height;
    }
    if (box.maxX < 0.0f || box.maxY < 0.0f || box.minX > width || box.minY > height)
        return;
    Mip& base = m_mips[0];
    const auto block = [](float pixel, int count) {
        return static_cast<int>(std::clamp(pixel / k_blockSize, 0.0f, static_cast<float>(count - 1)));
    };
    const int x0 = block(box.minX, base.width), x1 = block(box.maxX, base.width);
    const int y0 = block(box.minY, base.height), y1 = block(box.maxY, base.height);
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
        {
            Range& texel = base.texels[static_cast<size_t>(y) * base.width + x];
            if (texel.nearest <= box.farthest * (1.0f + k_relativeBias) + k_absoluteBias && texel.farthest >= box.nearest)
                texel.farthest = FLT_MAX;
        }
}

OcclusionGrid::Range OcclusionGrid::RangeOver(float minX, float minY, float maxX, float maxY) const
{
    const Mip& base = m_mips[0];
    const auto block = [](float pixel, int count) {
        return std::clamp(static_cast<int>(pixel / k_blockSize), 0, count - 1);
    };
    int x0 = block(minX, base.width),  x1 = block(maxX, base.width);
    int y0 = block(minY, base.height), y1 = block(maxY, base.height);

    size_t level = 0;
    while ((std::max)(x1 - x0, y1 - y0) >= k_maxLookup)
    {
        x0 >>= 1; x1 >>= 1; y0 >>= 1; y1 >>= 1;
        ++level;
    }

    const Mip& mip = m_mips[level];
    Range range = { FLT_MAX, 0.0f };
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
        {
            const Range& texel = mip.texels[static_cast<size_t>(y) * mip.width + x];
            range.nearest  = (std::min)(range.nearest, texel.nearest);
            range.farthest = (std::max)(range.farthest, texel.farthest);
        }
    return range;
}

bool OcclusionGrid::IsOccluded(const AABB& world) const
{
    if (!m_usable || !world.IsValid())
        return false;

    auto [nearest, boxFarthest, minX, minY, maxX, maxY] = Project(world);
    if (nearest - m_moved < k_minBoxDepth)
        return false;
    const float width = static_cast<float>(m_view.width), height = static_cast<float>(m_view.height);

    // What lay off the captured screen is unknown, and matters once the view has changed.
    if (!m_sameView && (minX < 0.0f || minY < 0.0f || maxX > width || maxY > height))
        return false;
    if (maxX < 0.0f || maxY < 0.0f || minX > width || minY > height)
        return false;

    // The nearest surface in front of the box slides the furthest across the screen as the
    // camera moves; what it may have uncovered must have been hiding the box too.
    if (m_moved > 0.0f)
    {
        const float slide = 0.5f * (std::max)(m_view.proj._11 * width, m_view.proj._22 * height) * m_moved /
                            (std::max)(RangeOver(minX, minY, maxX, maxY).nearest, k_minBoxDepth);
        minX -= slide; maxX += slide;
        minY -= slide; maxY += slide;
    }
    const float farthest = RangeOver(minX, minY, maxX, maxY).farthest;
    return farthest * (1.0f + k_relativeBias) + k_absoluteBias < nearest - m_moved;
}

bool OcclusionCuller::Init(Rhi::Device& device)
{
    m_reduce = device.CreatePipeline(
        Rhi::ComputePipelineDesc{ { "Engine/Shaders/DepthMinMax.hlsl", "CS_Main", {} }, "occlusion depth" });
    return m_reduce != nullptr;
}

void OcclusionCuller::Reset()
{
    m_grid.Clear();
    for (Slot& slot : m_slots)
        slot.readback.reset();
}

void OcclusionCuller::BeginFrame(FXMMATRIX view, CXMMATRIX proj, const XMFLOAT3& eye)
{
    const Slot* newest = nullptr;
    for (const Slot& slot : m_slots)
        if (slot.readback && (!newest || slot.frame > newest->frame) && slot.readback->Data())
            newest = &slot;
    if (newest)
    {
        m_grid.Build(newest->view, newest->readback->Data(), newest->readback->RowPitch(), newest->moving);
        const uint64_t read = newest->frame;
        for (Slot& slot : m_slots)
            if (slot.frame <= read)
                slot.readback.reset();
    }
    m_grid.SetCurrentCamera(view, proj, eye);
}

void OcclusionCuller::Capture(Rhi::Device& device, const Rhi::TexturePtr& depth, const OcclusionGrid::View& view,
                              const std::vector<AABB>& moving)
{
    const uint32_t blocksX = OcclusionGrid::BlockCount(view.width);
    const uint32_t blocksY = OcclusionGrid::BlockCount(view.height);
    if (!m_reduced || 2 * blocksX != m_reduced->Desc().width || blocksY != m_reduced->Desc().height)
    {
        Reset();
        Rhi::TextureDesc desc;
        desc.width  = 2 * blocksX; // a Range per block
        desc.height = blocksY;
        desc.format = Rhi::Format::R32_Float;
        desc.usage  = Rhi::Usage::Storage | Rhi::Usage::CopySource;
        desc.name   = "occlusion depth";
        m_reduced = device.CreateTexture(desc);
        if (!m_reduced)
        {
            SE_LOG_ERROR("OcclusionCuller: %ux%u target failed, occlusion culling is off", blocksX, blocksY);
            enabled = false;
            return;
        }
    }

    const auto slot = std::find_if(m_slots.begin(), m_slots.end(), [](const Slot& s) { return !s.readback; });
    if (slot == m_slots.end())
        return; // the GPU is further behind than the ring; the next frame tries again

    Rhi::CommandList& commands = device.Commands();
    const Rhi::Barrier write = { m_reduced.get(), nullptr, Rhi::State::Undefined, Rhi::State::Storage };
    commands.Barriers(&write, 1);
    commands.SetPipeline(m_reduce);
    commands.SetBindings(Rhi::Bindings()
                             .Constants(0, device.Constants(CBData{ view.proj._33, view.proj._43, view.width, view.height }))
                             .Texture(0, depth)
                             .StorageTexture(0, m_reduced));
    commands.Dispatch((blocksX + 7) / 8, (blocksY + 7) / 8, 1);
    const Rhi::Barrier read = { m_reduced.get(), nullptr, Rhi::State::Storage, Rhi::State::CopySource };
    commands.Barriers(&read, 1);
    slot->readback = commands.ReadTexture(*m_reduced);
    slot->view   = view;
    slot->moving = moving;
    slot->frame  = ++m_frame;
}

} // namespace SE
