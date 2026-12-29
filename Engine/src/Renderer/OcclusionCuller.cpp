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

void OcclusionGrid::Build(const View& view, const void* rows, uint32_t rowPitch)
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

void OcclusionGrid::SetCurrentCamera(FXMMATRIX view, const XMFLOAT3& eye)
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
                 XMVector3NearEqual(captured.r[2], view.r[2], epsilon);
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

    // The box's screen rectangle and nearest depth, seen by the captured camera.
    const XMMATRIX view = XMLoadFloat4x4(&m_view.view);
    const XMFLOAT3 c = world.Center(), e = world.Extents();
    const XMVECTOR center = XMVector3Transform(XMLoadFloat3(&c), view);
    const XMVECTOR axisX = view.r[0] * e.x, axisY = view.r[1] * e.y, axisZ = view.r[2] * e.z;
    const float nearest = XMVectorGetZ(center) - std::fabs(XMVectorGetZ(axisX)) -
                          std::fabs(XMVectorGetZ(axisY)) - std::fabs(XMVectorGetZ(axisZ));
    if (nearest - m_moved < k_minBoxDepth)
        return false;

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
    float minX = width * 0.5f + XMVectorGetX(lo) * scaleX - k_pixelMargin;
    float maxX = width * 0.5f + XMVectorGetX(hi) * scaleX + k_pixelMargin;
    float minY = height * 0.5f - XMVectorGetY(hi) * scaleY - k_pixelMargin;
    float maxY = height * 0.5f - XMVectorGetY(lo) * scaleY + k_pixelMargin;

    // What lay off the captured screen is unknown, and matters once the view has changed.
    if (!m_sameView && (minX < 0.0f || minY < 0.0f || maxX > width || maxY > height))
        return false;
    if (maxX < 0.0f || maxY < 0.0f || minX > width || minY > height)
        return false;

    // The nearest surface in front of the box slides the furthest across the screen as the
    // camera moves; what it may have uncovered must have been hiding the box too.
    if (m_moved > 0.0f)
    {
        const float slide = (std::max)(scaleX, scaleY) * m_moved /
                            (std::max)(RangeOver(minX, minY, maxX, maxY).nearest, k_minBoxDepth);
        minX -= slide; maxX += slide;
        minY -= slide; maxY += slide;
    }
    const float farthest = RangeOver(minX, minY, maxX, maxY).farthest;
    return farthest * (1.0f + k_relativeBias) + k_absoluteBias < nearest - m_moved;
}

bool OcclusionCuller::Init(ID3D11Device* device, ShaderLibrary& shaders)
{
    m_shader = shaders.GetCS(L"Engine/Shaders/DepthMinMax.hlsl");
    return m_shader && m_cb.Create(device);
}

void OcclusionCuller::Reset()
{
    m_grid.Clear();
    for (Slot& slot : m_slots)
        slot.frame = 0;
}

void OcclusionCuller::BeginFrame(ID3D11DeviceContext* ctx, FXMMATRIX view, const XMFLOAT3& eye)
{
    Slot* newest = nullptr;
    D3D11_MAPPED_SUBRESOURCE newestMap = {};
    for (Slot& slot : m_slots)
    {
        if (slot.frame == 0 || (newest && slot.frame < newest->frame))
            continue;
        D3D11_MAPPED_SUBRESOURCE map = {};
        if (ctx->Map(slot.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map) != S_OK)
            continue;
        if (newest)
            ctx->Unmap(newest->staging.Get(), 0);
        newest = &slot;
        newestMap = map;
    }
    if (newest)
    {
        m_grid.Build(newest->view, newestMap.pData, newestMap.RowPitch);
        ctx->Unmap(newest->staging.Get(), 0);
        const uint64_t read = newest->frame;
        for (Slot& slot : m_slots)
            if (slot.frame <= read)
                slot.frame = 0;
    }
    m_grid.SetCurrentCamera(view, eye);
}

bool OcclusionCuller::CreateTargets(ID3D11DeviceContext* ctx, uint32_t blocksX, uint32_t blocksY)
{
    Reset();
    m_blocksX = m_blocksY = 0;
    ComPtr<ID3D11Device> device;
    ctx->GetDevice(&device);

    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = blocksX;
    td.Height           = blocksY;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R32G32_FLOAT;
    td.SampleDesc.Count = 1;
    td.BindFlags        = D3D11_BIND_UNORDERED_ACCESS;
    HRESULT hr = device->CreateTexture2D(&td, nullptr, m_reduced.ReleaseAndGetAddressOf());
    if (SUCCEEDED(hr))
        hr = device->CreateUnorderedAccessView(m_reduced.Get(), nullptr, m_reducedUAV.ReleaseAndGetAddressOf());

    td.Usage          = D3D11_USAGE_STAGING;
    td.BindFlags      = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (Slot& slot : m_slots)
        if (SUCCEEDED(hr))
            hr = device->CreateTexture2D(&td, nullptr, slot.staging.ReleaseAndGetAddressOf());
    if (FAILED(hr))
    {
        SE_LOG_ERROR("OcclusionCuller: %ux%u targets failed (0x%08X), occlusion culling is off",
                     blocksX, blocksY, hr);
        enabled = false;
        return false;
    }
    m_blocksX = blocksX;
    m_blocksY = blocksY;
    return true;
}

void OcclusionCuller::Capture(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depthSRV,
                              const OcclusionGrid::View& view)
{
    const uint32_t blocksX = OcclusionGrid::BlockCount(view.width);
    const uint32_t blocksY = OcclusionGrid::BlockCount(view.height);
    if ((blocksX != m_blocksX || blocksY != m_blocksY) && !CreateTargets(ctx, blocksX, blocksY))
        return;

    const auto slot = std::find_if(m_slots.begin(), m_slots.end(),
                                   [](const Slot& s) { return s.frame == 0; });
    if (slot == m_slots.end())
        return; // the GPU is further behind than the ring; the next frame tries again

    m_cb.Update(ctx, { view.proj._33, view.proj._43, view.width, view.height });
    m_cb.BindCS(ctx, 0);
    ctx->CSSetShader(m_shader->Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, 1, &depthSRV);
    ctx->CSSetUnorderedAccessViews(0, 1, m_reducedUAV.GetAddressOf(), nullptr);
    ctx->Dispatch((blocksX + 7) / 8, (blocksY + 7) / 8, 1);

    ID3D11ShaderResourceView*  nullSRV = nullptr;
    ID3D11UnorderedAccessView* nullUAV = nullptr;
    ctx->CSSetShaderResources(0, 1, &nullSRV);
    ctx->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
    ctx->CSSetShader(nullptr, nullptr, 0);

    ctx->CopyResource(slot->staging.Get(), m_reduced.Get());
    slot->view  = view;
    slot->frame = ++m_frame;
}

} // namespace SE
