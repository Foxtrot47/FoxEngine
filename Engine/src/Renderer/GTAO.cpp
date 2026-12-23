#include "Engine/Renderer/GTAO.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/HResult.h"
#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace SE {

namespace {

const ShaderPermutation* GetPass(ShaderLibrary& shaders, const char* pass)
{
    const ShaderPermutation* perm =
        shaders.Get("Engine/Shaders/GTAO.hlsl", { { "GTAO_PASS", pass } });
    if (!perm) SE_LOG_ERROR("GTAO: failed to compile GTAO.hlsl (pass %s)", pass);
    return perm;
}

} // namespace

bool GTAO::Init(Rhi::Device& device, ShaderLibrary& shaders,
                uint32_t width, uint32_t height)
{
    m_linearizePerm  = GetPass(shaders, "0");
    m_downsamplePerm = GetPass(shaders, "1");
    m_mainPerm       = GetPass(shaders, "2");
    m_denoisePerm    = GetPass(shaders, "3");
    m_applyPerm      = GetPass(shaders, "4");
    m_temporalPerm   = GetPass(shaders, "5");
    if (!m_linearizePerm || !m_downsamplePerm || !m_mainPerm || !m_denoisePerm || !m_applyPerm ||
        !m_temporalPerm)
        return false;

    if (!m_cb.Create(device)) return false;
    if (!m_quad.Init(device, shaders)) return false;
    if (!CreateTargets(device, width, height)) return false;

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD   = D3D11_FLOAT32_MAX;
    SE_HR(D3D11(device)->CreateSamplerState(&sd, m_pointSampler.GetAddressOf()));

    // Multiply blend: Final = DestColor * SrcColor. Reading and writing hdrRT in one pass
    // would be an SRV/RTV hazard, so the AO is composited by the blender.
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable           = TRUE;
    bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlend             = D3D11_BLEND_SRC_COLOR;
    bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    SE_HR(D3D11(device)->CreateBlendState(&bd, m_multiplyBlend.GetAddressOf()));

    SE_LOG_INFO("GTAO initialised — %ux%u", width, height);
    return true;
}

bool GTAO::CreateTargets(Rhi::Device& device, uint32_t width, uint32_t height)
{
    m_width  = width;
    m_height = height;
    m_historyValid = false;

    uint32_t mips = 1;
    for (uint32_t m = (std::min)(width, height); m > 1 && mips < k_depthMips; m >>= 1)
        ++mips;
    m_mipCount = mips;

    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = width;
    td.Height           = height;
    td.MipLevels        = mips;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = D3D11(device)->CreateTexture2D(&td, nullptr, m_viewZ.GetAddressOf());
    if (FAILED(hr)) { SE_LOG_ERROR("GTAO: view-Z texture failed (0x%08X)", hr); return false; }

    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format                    = td.Format;
    sv.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MostDetailedMip = 0;
    sv.Texture2D.MipLevels       = mips;
    SE_HR(D3D11(device)->CreateShaderResourceView(m_viewZ.Get(), &sv, m_viewZAll.GetAddressOf()));

    for (uint32_t i = 0; i < mips; ++i)
    {
        sv.Texture2D.MostDetailedMip = i;
        sv.Texture2D.MipLevels       = 1;
        SE_HR(D3D11(device)->CreateShaderResourceView(m_viewZ.Get(), &sv, m_viewZMipSRV[i].GetAddressOf()));

        D3D11_RENDER_TARGET_VIEW_DESC rv = {};
        rv.Format             = td.Format;
        rv.ViewDimension      = D3D11_RTV_DIMENSION_TEXTURE2D;
        rv.Texture2D.MipSlice = i;
        SE_HR(D3D11(device)->CreateRenderTargetView(m_viewZ.Get(), &rv, m_viewZMipRTV[i].GetAddressOf()));
    }

    // Float: the raw estimate is linear and may exceed 1 until it has been accumulated.
    return m_aoA.Init(device, width, height, DXGI_FORMAT_R16_FLOAT) &&
           m_aoB.Init(device, width, height, DXGI_FORMAT_R16_FLOAT) &&
           m_history[0].Init(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT) &&
           m_history[1].Init(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);
}

void GTAO::ReleaseTargets()
{
    for (uint32_t i = 0; i < k_depthMips; ++i)
    {
        m_viewZMipSRV[i].Reset();
        m_viewZMipRTV[i].Reset();
    }
    m_viewZAll.Reset();
    m_viewZ.Reset();
    m_aoA.Shutdown();
    m_aoB.Shutdown();
    m_history[0].Shutdown();
    m_history[1].Shutdown();
}

void GTAO::Resize(Rhi::Device& device, uint32_t width, uint32_t height)
{
    ReleaseTargets();
    CreateTargets(device, width, height);
}

void GTAO::Shutdown()
{
    ReleaseTargets();
    m_pointSampler.Reset();
    m_multiplyBlend.Reset();
}

void GTAO::DrawPass(ID3D11DeviceContext* ctx, const ShaderPermutation* perm,
                    uint32_t width, uint32_t height)
{
    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(width);
    vp.Height   = static_cast<float>(height);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ctx->VSSetShader(perm->vs.Get(), nullptr, 0);
    ctx->PSSetShader(perm->ps.Get(), nullptr, 0);
    m_quad.DrawGeometryOnly(ctx);

    ID3D11ShaderResourceView* nullSRVs[4] = {};
    ctx->PSSetShaderResources(0, 4, nullSRVs);
}

void GTAO::Apply(ID3D11DeviceContext* ctx,
                 RenderTarget& hdrRT,
                 ID3D11ShaderResourceView* depthSRV,
                 ID3D11ShaderResourceView* normalSRV,
                 ID3D11ShaderResourceView* velocitySRV,
                 XMMATRIX view,
                 XMMATRIX proj,
                 uint32_t frameIndex)
{
    const bool accumulate = temporalFrames > 1;
    // History is only meaningful when this is the frame right after the last one drawn.
    const bool historyUsable = accumulate && m_historyValid && frameIndex == m_lastFrame + 1;
    XMFLOAT4X4 p;
    XMStoreFloat4x4(&p, proj);

    // Row-vector convention: ndc.xy = view.xy * P00/P11 / z + (P20, P21) (the jitter).
    GTAOCBData cb = {};
    cb.ndcToView = { 2.0f / p._11, -2.0f / p._22,
                     -(1.0f + p._31) / p._11, (1.0f - p._32) / p._22 };
    cb.viewportW = static_cast<float>(m_width);
    cb.viewportH = static_cast<float>(m_height);
    cb.pixelW    = 1.0f / cb.viewportW;
    cb.pixelH    = 1.0f / cb.viewportH;
    cb.projC     = p._33;
    cb.projD     = p._43;
    cb.skyZ      = p._43 / (1.0f - p._33);
    cb.effectRadius    = radius;
    cb.falloffRange    = falloff;
    cb.finalPower      = power;
    cb.thinOccluder    = thinOccluder;
    cb.sampleDistPower = 2.0f;
    cb.mipOffset       = 3.3f;
    cb.maxScreenRadius = 0.25f * cb.viewportH;
    cb.bounceAlbedo    = bounceAlbedo;
    cb.directLightAO   = directLightAO;
    cb.sliceCount      = slices;
    cb.stepCount       = steps;
    cb.noiseIndex      = frameIndex;
    cb.applyFilter     = denoisePasses > 0 ? 1 : 0;
    cb.temporalFrames  = static_cast<float>(temporalFrames);
    cb.historyValid    = historyUsable ? 1 : 0;

    // The jitter is the projection's (P20, P21). The history sits on last frame's jittered
    // pixel grid: shift by the difference (uv: x right, y down).
    const XMFLOAT2 jitter = { p._31, p._32 };
    cb.jitterDeltaU = 0.5f * (m_prevJitter.x - jitter.x);
    cb.jitterDeltaV = -0.5f * (m_prevJitter.y - jitter.y);
    // This frame's view space -> last frame's.
    XMStoreFloat4x4(&cb.currToPrevView,
                    XMMatrixInverse(nullptr, view) * XMLoadFloat4x4(&m_prevView));
    XMStoreFloat4x4(&m_prevView, view);
    m_prevJitter = jitter;
    m_cb.Update(ctx, cb);
    m_cb.BindPS(ctx, 0);
    ctx->PSSetSamplers(0, 1, m_pointSampler.GetAddressOf());

    // Prefilter: linear view Z, then the mip chain.
    ID3D11RenderTargetView* rtv = m_viewZMipRTV[0].Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->PSSetShaderResources(0, 1, &depthSRV);
    DrawPass(ctx, m_linearizePerm, m_width, m_height);

    for (uint32_t i = 1; i < m_mipCount; ++i)
    {
        rtv = m_viewZMipRTV[i].Get();
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->PSSetShaderResources(0, 1, m_viewZMipSRV[i - 1].GetAddressOf());
        DrawPass(ctx, m_downsamplePerm, (std::max)(1u, m_width >> i), (std::max)(1u, m_height >> i));
    }

    // Horizon search -> raw visibility.
    RenderTarget* src = &m_aoA;
    RenderTarget* dst = &m_aoB;
    rtv = src->GetRTV();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    {
        ID3D11ShaderResourceView* srvs[2] = { m_viewZAll.Get(), normalSRV };
        ctx->PSSetShaderResources(0, 2, srvs);
    }
    DrawPass(ctx, m_mainPerm, m_width, m_height);

    // Temporal accumulation: the filters below read the accumulated visibility, but the
    // history itself stays unfiltered so blur does not compound across frames.
    ID3D11ShaderResourceView* aoSRV = src->GetSRV();
    if (accumulate)
    {
        RenderTarget& prev = m_history[m_historyIdx];
        RenderTarget& curr = m_history[m_historyIdx ^ 1u];
        rtv = curr.GetRTV();
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ID3D11ShaderResourceView* srvs[4] = { src->GetSRV(), prev.GetSRV(),
                                              m_viewZMipSRV[0].Get(), velocitySRV };
        ctx->PSSetShaderResources(0, 4, srvs);
        DrawPass(ctx, m_temporalPerm, m_width, m_height);
        m_historyIdx ^= 1u;
        m_historyValid = true;
        m_lastFrame    = frameIndex;
        aoSRV = curr.GetSRV();
    }

    // Standalone denoise passes; the composite pass below is the last filter pass. The
    // ping-pong targets are never the accumulated history.
    RenderTarget* readRT = accumulate ? nullptr : src;
    for (int i = 1; i < denoisePasses; ++i)
    {
        dst = readRT == &m_aoA ? &m_aoB : &m_aoA;
        rtv = dst->GetRTV();
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ID3D11ShaderResourceView* srvs[3] = { aoSRV, m_viewZAll.Get(), normalSRV };
        ctx->PSSetShaderResources(0, 3, srvs);
        DrawPass(ctx, m_denoisePerm, m_width, m_height);
        readRT = dst;
        aoSRV  = dst->GetSRV();
    }

    // Composite into the HDR scene.
    rtv = hdrRT.GetRTV();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    const float blendFactor[4] = {};
    ctx->OMSetBlendState(m_multiplyBlend.Get(), blendFactor, 0xFFFFFFFF);
    {
        ID3D11ShaderResourceView* srvs[3] = { aoSRV, m_viewZAll.Get(), normalSRV };
        ctx->PSSetShaderResources(0, 3, srvs);
    }
    DrawPass(ctx, m_applyPerm, hdrRT.GetWidth(), hdrRT.GetHeight());
    ctx->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFF);
}

} // namespace SE
