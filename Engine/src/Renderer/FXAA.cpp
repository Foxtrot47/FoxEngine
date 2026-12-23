#include "Engine/Renderer/FXAA.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/Logger.h"

namespace SE {

bool FXAA::Init(Rhi::Device& device, ShaderLibrary& shaders)
{
    m_perm = shaders.Get("Engine/Shaders/FXAA.hlsl");
    if (!m_perm) { SE_LOG_ERROR("FXAA: failed to load shader"); return false; }

    if (!m_cb.Create(device))           return false;
    if (!m_quad.Init(device, shaders))  return false;

    return true;
}

void FXAA::Apply(ID3D11DeviceContext* ctx,
                 ID3D11ShaderResourceView* ldrSRV,
                 uint32_t width, uint32_t height)
{
    CBData cb = {};
    cb.rcpFrameX       = 1.0f / static_cast<float>(width);
    cb.rcpFrameY       = 1.0f / static_cast<float>(height);
    cb.subpixQuality   = subpixQuality;
    cb.edgeThreshold   = edgeThreshold;
    cb.edgeThresholdMin = edgeThresholdMin;

    m_cb.Update(ctx, cb);
    m_cb.BindPS(ctx, 0);

    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(width);
    vp.Height   = static_cast<float>(height);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);

    ctx->PSSetShaderResources(0, 1, &ldrSRV);

    m_quad.Draw(ctx, m_perm);

    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSRV);
}

} // namespace SE
