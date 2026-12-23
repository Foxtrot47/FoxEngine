#include "Engine/Renderer/CascadedShadowMap.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/Logger.h"
#include <cfloat>
#include <cmath>
#include <algorithm>

namespace SE {

using namespace DirectX;

bool CascadedShadowMap::CreateDepth(Rhi::Device& device, DepthArray& depth, uint32_t size, uint32_t layers,
                                    const char* name)
{
    Rhi::TextureDesc desc;
    desc.width  = desc.height = size;
    desc.layers = layers;
    desc.format = Rhi::Format::D16_UNorm;
    desc.usage  = Rhi::Usage::DepthStencil | Rhi::Usage::ShaderRead;
    desc.name   = name;
    depth = { device.CreateTexture(desc) };
    if (!depth.texture)
        return false;
    Rhi::TextureView view(depth.texture);
    view.type       = Rhi::ViewType::Texture2DArray;
    view.layerCount = Rhi::k_all;
    depth.srv = D3D11(device, view);
    return depth.srv != nullptr;
}

bool CascadedShadowMap::Init(Rhi::Device& device, uint32_t resolution)
{
    m_resolution = resolution;

    // Without depth clipping, casters toward the sun ahead of minZ are pancaked onto z=0
    // instead of clipped, which keeps the ortho Z range tight. Moderate slope bias +
    // receiver normal-offset replaces the old 4000 DepthBias.
    Rhi::RasterState raster;
    raster.slopeScaledDepthBias = 1.25f;
    raster.depthClip            = false;
    // PCF comparison sampler, lit outside the map.
    Rhi::SamplerDesc sampler;
    sampler.addressU = sampler.addressV = Rhi::AddressMode::Border;
    sampler.comparison  = true;
    sampler.compare     = Rhi::Compare::LessEqual;
    sampler.borderWhite = true;
    m_shadowSampler = device.CreateSampler(sampler);
    if (!m_shadowSampler || !m_pipelines.Create(device, Rhi::Format::D16_UNorm, raster, Rhi::Compare::Less) ||
        !CreateDepth(device, m_cascades, resolution, CSM_NUM_CASCADES, "shadow cascades") ||
        !CreateDepth(device, m_probe, k_probeResolution, 1, "probe shadow") || !m_csmCB.Create(device))
        return false;
    SE_LOG_INFO("CSM: initialised %d cascades @ %ux%u (D16_UNORM)", CSM_NUM_CASCADES, resolution, resolution);
    return true;
}

void CascadedShadowMap::Transition(Rhi::CommandList& commands, DepthArray& depth, Rhi::State state)
{
    const Rhi::Barrier barrier = { depth.texture.get(), nullptr, depth.state, state };
    commands.Barriers(&barrier, 1);
    depth.state = state;
}

void CascadedShadowMap::Update(XMFLOAT3 lightDir,
                                XMMATRIX cameraView,
                                XMMATRIX cameraProj,
                                float cameraNear, float cameraFar)
{
    const bool orthographic = XMVectorGetW(cameraProj.r[3]) != 0.0f;
    m_orthographic = orthographic;
    m_probeMode    = false;
    if (orthographic)
    {
        const float depthScale = XMVectorGetZ(cameraProj.r[2]);
        const float depthOffset = XMVectorGetZ(cameraProj.r[3]);
        cameraNear = -depthOffset / depthScale;
        cameraFar = (1.0f - depthOffset) / depthScale;
    }
    else
    {
        // Decouple near cascade split from ultra-small cameraNear (e.g. 0.03-0.05 m)
        // so logarithmic splits don't collapse Cascade 0 onto the bumper.
        if (cameraFar > 0.25f)
            cameraNear = (std::max)(cameraNear, 0.25f);
        cameraFar = (std::max)(cameraFar, cameraNear + 0.1f);
    }
    // PSSM for perspective; linear slices for the parallel ortho volume,
    // including its negative near plane. Log splits cannot represent that.
    for (int i = 0; i <= CSM_NUM_CASCADES; ++i)
    {
        float p = (float)i / (float)CSM_NUM_CASCADES;
        float linSplit = cameraNear + (cameraFar - cameraNear) * p;
        float logSplit = orthographic ? linSplit : cameraNear * powf(cameraFar / cameraNear, p);
        m_splits[i] = splitLambda * logSplit + (1.0f - splitLambda) * linSplit;
    }

    XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&lightDir));
    XMStoreFloat3(&m_toLight, dir);
    XMVECTOR up  = XMVectorSet(0, 1, 0, 0);
    if (fabsf(XMVectorGetY(dir)) > 0.99f)
        up = XMVectorSet(0, 0, 1, 0);

    // Rotation-only light basis (world -> light space looking away from the sun).
    // Independent of camera position/orientation so texel grid stays locked in world space.
    const XMMATRIX lightBasis = XMMatrixLookToLH(XMVectorZero(), XMVectorNegate(dir), up);

    // Inverse camera view to unproject frustum corners
    XMMATRIX invView = XMMatrixInverse(nullptr, cameraView);

    // Get camera aspect and fov from projection matrix
    // proj[0][0] = 1/(aspect*tan(fov/2)), proj[1][1] = 1/tan(fov/2)
    float tanHalfFovY = 1.0f / XMVectorGetY(cameraProj.r[1]);
    float tanHalfFovX = 1.0f / XMVectorGetX(cameraProj.r[0]);

    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
    {
        float nearZ = m_splits[c];
        float farZ  = m_splits[c + 1];

        // 8 frustum corners in view space
        XMFLOAT3 corners[8];
        float xn = tanHalfFovX, yn = tanHalfFovY;
        float xf = tanHalfFovX, yf = tanHalfFovY;
        if (!orthographic)
        {
            xn *= nearZ; yn *= nearZ;
            xf *= farZ;  yf *= farZ;
        }
        corners[0] = { -xn, -yn, nearZ };
        corners[1] = {  xn, -yn, nearZ };
        corners[2] = {  xn,  yn, nearZ };
        corners[3] = { -xn,  yn, nearZ };
        corners[4] = { -xf, -yf, farZ  };
        corners[5] = {  xf, -yf, farZ  };
        corners[6] = {  xf,  yf, farZ  };
        corners[7] = { -xf,  yf, farZ  };

        // Transform to world space and compute the rotation-invariant bounding sphere.
        XMFLOAT3 worldCorners[8];
        XMVECTOR center = XMVectorZero();
        for (int i = 0; i < 8; ++i)
        {
            XMVECTOR v = XMVector3TransformCoord(XMLoadFloat3(&corners[i]), invView);
            XMStoreFloat3(&worldCorners[i], v);
            center = XMVectorAdd(center, v);
        }
        center = XMVectorScale(center, 1.0f / 8.0f);

        float sphereRadius = 0.0f;
        for (int i = 0; i < 8; ++i)
        {
            XMVECTOR delta = XMVectorSubtract(XMLoadFloat3(&worldCorners[i]), center);
            sphereRadius = (std::max)(sphereRadius, XMVectorGetX(XMVector3Length(delta)));
        }

        // Quantize radius to 1/16 m so floating-point noise during rotation cannot alter texel size.
        const float r     = (std::max)(ceilf(sphereRadius * 16.0f) / 16.0f, 1e-3f);
        const float texel = (2.0f * r) / static_cast<float>(m_resolution);

        // Snap the sphere centre in light space to integer texel multiples, then build
        // symmetric [cx - r, cx + r] x [cy - r, cy + r] ortho bounds. Every world point
        // now projects to the exact same sub-texel coordinate under camera translation and rotation.
        const XMVECTOR lightCenter = XMVector3TransformCoord(center, lightBasis);
        const float cx = floorf(XMVectorGetX(lightCenter) / texel) * texel;
        const float cy = floorf(XMVectorGetY(lightCenter) / texel) * texel;
        const float cz = XMVectorGetZ(lightCenter);

        // Keep Z range tight around the cascade sphere (+2 m margin) for maximum D16_UNORM
        // precision; DepthClipEnable=FALSE pancakes sunward occluders to z=0.
        const float zPad = 2.0f;
        const float minZ = cz - r - zPad;
        const float maxZ = cz + r + zPad;

        const XMMATRIX lightProj = XMMatrixOrthographicOffCenterLH(
            cx - r, cx + r, cy - r, cy + r, minZ, maxZ);

        m_cascadeVP[c]  = XMMatrixMultiply(lightBasis, lightProj);
        m_texelWorld[c] = texel;
        m_depthScale[c] = 1.0f / (std::max)(maxZ - minZ, 1e-3f);
    }
}

uint32_t CascadedShadowMap::RenderLayer(Rhi::Device& device, const DepthArray& depth, uint32_t layer,
                                        ShadowBatcher& batcher, const ShadowCasterList& casters,
                                        FXMMATRIX viewProj, float minCasterSize)
{
    Rhi::RenderPassDesc pass;
    pass.depth.view            = depth.texture;
    pass.depth.view.firstLayer = layer;
    pass.depth.load            = Rhi::LoadOp::Clear;

    ShadowCBData cb;
    XMStoreFloat4x4(&cb.viewProj, viewProj);
    Frustum frustum;
    frustum.ExtractFromVP(viewProj);
    ShadowPassConfig cfg;
    cfg.pipelines     = &m_pipelines;
    cfg.viewProj      = device.Constants(cb);
    cfg.facing        = { m_toLight.x, m_toLight.y, m_toLight.z, 0.0f };
    cfg.skipNearPlane = true; // pancaking clamps sunward casters to z=0 instead of clipping
    cfg.minCasterSize = minCasterSize;

    Rhi::CommandList& commands = device.Commands();
    commands.BeginRenderPass(pass);
    const uint32_t draws = batcher.DrawPass(device, casters, frustum, cfg);
    commands.EndRenderPass();
    return draws;
}

uint32_t CascadedShadowMap::Render(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters)
{
    Rhi::CommandList& commands = device.Commands();
    Transition(commands, m_cascades, Rhi::State::DepthWrite);
    uint32_t draws = 0;
    for (uint32_t c = 0; c < CSM_NUM_CASCADES; ++c)
        draws += RenderLayer(device, m_cascades, c, batcher, casters, m_cascadeVP[c],
                             c >= 1 ? 1.5f * m_texelWorld[c] : 0.0f);
    Transition(commands, m_cascades, Rhi::State::ShaderRead);
    return draws;
}

Rhi::TextureView CascadedShadowMap::ReadCascades(Rhi::CommandList& commands)
{
    if (m_cascades.state == Rhi::State::Undefined)
    {
        Transition(commands, m_cascades, Rhi::State::DepthWrite);
        for (uint32_t c = 0; c < CSM_NUM_CASCADES; ++c)
        {
            Rhi::RenderPassDesc clear;
            clear.depth.view            = m_cascades.texture;
            clear.depth.view.firstLayer = c;
            clear.depth.load            = Rhi::LoadOp::Clear;
            commands.BeginRenderPass(clear);
            commands.EndRenderPass();
        }
        Transition(commands, m_cascades, Rhi::State::ShaderRead);
    }
    Rhi::TextureView view(m_cascades.texture);
    view.type       = Rhi::ViewType::Texture2DArray;
    view.layerCount = Rhi::k_all;
    return view;
}

uint32_t CascadedShadowMap::RenderProbeShadow(Rhi::Device& device, ShadowBatcher& batcher,
                                              const ShadowCasterList& casters,
                                              XMFLOAT3 lightDir,
                                              XMMATRIX probeView, XMMATRIX probeProj,
                                              float nearZ, float maxRange)
{
    m_probeMode = true;
    m_probeFar  = (std::max)(maxRange, nearZ + 1.0f);

    XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&lightDir));
    XMStoreFloat3(&m_toLight, dir);
    XMVECTOR up = XMVectorSet(0, 1, 0, 0);
    if (fabsf(XMVectorGetY(dir)) > 0.99f)
        up = XMVectorSet(0, 0, 1, 0);
    const XMMATRIX lightBasis = XMMatrixLookToLH(XMVectorZero(), XMVectorNegate(dir), up);
    const XMMATRIX invView    = XMMatrixInverse(nullptr, probeView);

    const float tanHalfFovY = 1.0f / XMVectorGetY(probeProj.r[1]);
    const float tanHalfFovX = 1.0f / XMVectorGetX(probeProj.r[0]);
    const float xn = tanHalfFovX * nearZ, yn = tanHalfFovY * nearZ;
    const float xf = tanHalfFovX * m_probeFar, yf = tanHalfFovY * m_probeFar;
    const XMFLOAT3 corners[8] = {
        { -xn, -yn, nearZ }, { xn, -yn, nearZ }, { xn, yn, nearZ }, { -xn, yn, nearZ },
        { -xf, -yf, m_probeFar }, { xf, -yf, m_probeFar }, { xf, yf, m_probeFar }, { -xf, yf, m_probeFar }
    };
    XMFLOAT3 worldCorners[8];
    XMVECTOR center = XMVectorZero();
    for (int i = 0; i < 8; ++i)
    {
        XMVECTOR v = XMVector3TransformCoord(XMLoadFloat3(&corners[i]), invView);
        XMStoreFloat3(&worldCorners[i], v);
        center = XMVectorAdd(center, v);
    }
    center = XMVectorScale(center, 1.0f / 8.0f);
    float r = 1.0f;
    for (int i = 0; i < 8; ++i)
        r = (std::max)(r, XMVectorGetX(XMVector3Length(XMVectorSubtract(XMLoadFloat3(&worldCorners[i]), center))));

    const XMVECTOR lc = XMVector3TransformCoord(center, lightBasis);
    const float cx = XMVectorGetX(lc), cy = XMVectorGetY(lc), cz = XMVectorGetZ(lc);
    const float minZ = cz - r - 2.0f, maxZ = cz + r + 2.0f;
    m_probeVP         = XMMatrixMultiply(lightBasis, XMMatrixOrthographicOffCenterLH(cx - r, cx + r, cy - r, cy + r, minZ, maxZ));
    m_probeTexelWorld = (2.0f * r) / static_cast<float>(k_probeResolution);
    m_probeDepthScale = 1.0f / (std::max)(maxZ - minZ, 1e-3f);

    Transition(device.Commands(), m_probe, Rhi::State::DepthWrite);
    const uint32_t draws = RenderLayer(device, m_probe, 0, batcher, casters, m_probeVP, 1.5f * m_probeTexelWorld);
    Transition(device.Commands(), m_probe, Rhi::State::ShaderRead);
    return draws;
}

void CascadedShadowMap::BindForLitPass(ID3D11DeviceContext* ctx, bool temporalActive)
{
    CSMCBData data = {};
    auto* sampler = static_cast<ID3D11SamplerState*>(m_shadowSampler->Native());
    if (m_probeMode)
    {
        for (int i = 0; i < CSM_NUM_CASCADES; ++i)
        {
            XMStoreFloat4x4(&data.cascadeVP[i], m_probeVP);
            data.splitDistances[i] = m_probeFar;
            data.texelSizes[i]     = m_probeTexelWorld;
            data.depthScales[i]    = m_probeDepthScale;
        }
        data.csmInfo[0] = 1.0f / static_cast<float>(k_probeResolution);
        data.csmInfo[1] = m_probeFar * 0.88f;
        data.csmInfo[2] = m_probeFar;
        data.csmInfo[3] = 0.0f;

        m_csmCB.Update(ctx, data);
        m_csmCB.BindPS(ctx, 6);
        ID3D11ShaderResourceView* srv = m_probe.srv;
        ctx->PSSetShaderResources(3, 1, &srv);
        ctx->PSSetSamplers(1, 1, &sampler);
        return;
    }

    // Update CSM cbuffer
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
    {
        XMStoreFloat4x4(&data.cascadeVP[i], m_cascadeVP[i]);
        data.splitDistances[i] = m_splits[i + 1];
        data.texelSizes[i]     = m_texelWorld[i];
        data.depthScales[i]    = m_depthScale[i];
    }
    const float shadowFar = m_splits[CSM_NUM_CASCADES];
    const float fadeStart = m_orthographic ? 1e9f : shadowFar * 0.88f;
    const float fadeEnd   = m_orthographic ? 1e9f : shadowFar;
    data.csmInfo[0] = 1.0f / static_cast<float>(m_resolution);
    data.csmInfo[1] = fadeStart;
    data.csmInfo[2] = fadeEnd;
    data.csmInfo[3] = temporalActive ? 1.0f : 0.0f;

    m_csmCB.Update(ctx, data);
    m_csmCB.BindPS(ctx, 6);

    // Bind shadow array and sampler
    ID3D11ShaderResourceView* srv = m_cascades.srv;
    ctx->PSSetShaderResources(3, 1, &srv);
    ctx->PSSetSamplers(1, 1, &sampler);
}

void CascadedShadowMap::Unbind(ID3D11DeviceContext* ctx)
{
    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(3, 1, &nullSrv);
}

} // namespace SE
