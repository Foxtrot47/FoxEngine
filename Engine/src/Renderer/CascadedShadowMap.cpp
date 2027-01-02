#include "Engine/Renderer/CascadedShadowMap.h"
#include "Engine/Core/Logger.h"
#include <cfloat>
#include <cmath>
#include <algorithm>

namespace SE {

using namespace DirectX;

namespace {

constexpr float k_lightStep = 0.05f * XM_PI / 180.0f; // sun movement that dates a cached cascade
constexpr float k_lightJump = 0.25f * XM_PI / 180.0f; // redraws it without waiting for its turn
constexpr float k_levelDepthPad = 2.0f;
constexpr int   k_refitFrames = 30; // steady zoom before a cascade gives up its slack

int32_t PositiveMod(int32_t value, int32_t size)
{
    const int32_t rest = value % size;
    return rest < 0 ? rest + size : rest;
}

} // namespace

bool CascadedShadowMap::CreateDepth(Rhi::Device& device, DepthArray& depth, Rhi::Format format, uint32_t size,
                                    uint32_t layers, const char* name)
{
    Rhi::TextureDesc desc;
    desc.width  = desc.height = size;
    desc.layers = layers;
    desc.format = format;
    desc.usage  = Rhi::Usage::DepthStencil | Rhi::Usage::ShaderRead;
    desc.name   = name;
    depth = { device.CreateTexture(desc) };
    return depth.texture != nullptr;
}

Rhi::TextureView CascadedShadowMap::DepthArray::View() const
{
    Rhi::TextureView view(texture);
    view.type       = Rhi::ViewType::Texture2DArray;
    view.layerCount = Rhi::k_all;
    return view;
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
        !m_cachePipelines.Create(device, Rhi::Format::D32_Float, raster, Rhi::Compare::Less) ||
        !CreateDepth(device, m_cascades, Rhi::Format::D16_UNorm, resolution, CSM_NUM_CASCADES, "shadow cascades") ||
        !CreateDepth(device, m_cacheDepth, Rhi::Format::D32_Float, resolution, CSM_NUM_CASCADES, "shadow cache") ||
        !CreateDepth(device, m_probe, Rhi::Format::D16_UNorm, k_probeResolution, 1, "probe shadow"))
        return false;

    Rhi::GraphicsPipelineDesc fullscreen;
    fullscreen.vertex      = { "Engine/Shaders/ShadowCacheResolve.hlsl", "VS_Main", {} };
    fullscreen.raster.cull = Rhi::Cull::None;
    fullscreen.depth       = { true, true, Rhi::Compare::Always };
    fullscreen.depthFormat = Rhi::Format::D32_Float;
    fullscreen.name        = "shadow cache clear";
    m_clearPipeline = device.CreatePipeline(fullscreen);
    fullscreen.pixel       = { "Engine/Shaders/ShadowCacheResolve.hlsl", "PS_Main", {} };
    fullscreen.depthFormat = Rhi::Format::D16_UNorm;
    fullscreen.name        = "shadow cache resolve";
    m_resolvePipeline = device.CreatePipeline(fullscreen);
    if (!m_clearPipeline || !m_resolvePipeline)
        return false;
    SE_LOG_INFO("CSM: initialised %d cascades @ %ux%u (D16_UNORM)", CSM_NUM_CASCADES, resolution, resolution);
    return true;
}

// A cascade keeps its light direction until the sun has moved a step; the most outdated one
// follows per frame.
void CascadedShadowMap::FollowLight(FXMVECTOR toLight)
{
    float lag[CSM_NUM_CASCADES];
    int   next = 0;
    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
    {
        lag[c] = XMVectorGetX(XMVector3Length(XMVectorSubtract(toLight, XMLoadFloat3(&m_cache[c].toLight))));
        if (lag[c] > lag[next])
            next = c;
    }
    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
    {
        StaticCache& cache = m_cache[c];
        const float  allowed = c == next ? k_lightStep : k_lightJump;
        if (cache.valid && lag[c] <= allowed)
            continue;
        cache.valid = false;
        XMStoreFloat3(&cache.toLight, toLight);
        XMStoreFloat4x4(&cache.basis, ShadowLightBasis(toLight));
    }
}

// A zooming camera keeps the radius while the slice still fits without wasting much of the map,
// and growing takes some headroom, so the cache is not redrawn every frame. Once the zoom rests,
// the cascades return to the exact size, one per frame.
void CascadedShadowMap::FitRadius(int cascade, float sphereRadius)
{
    StaticCache& cache = m_cache[cascade];
    // Quantize to 1/16 m so floating-point noise during rotation cannot alter texel size.
    const float fit = (std::max)(ceilf(sphereRadius * 16.0f) / 16.0f, 1e-3f);
    const int   refitFrames = k_refitFrames + cascade;
    cache.steadyFrames = fit == cache.fit ? (std::min)(cache.steadyFrames + 1, refitFrames) : 0;
    cache.fit = fit;

    const bool grows = fit > cache.radius;
    const bool rests = cache.steadyFrames == refitFrames;
    if (fit == cache.radius || (!rests && !grows && fit >= 0.85f * cache.radius))
        return;
    const bool zoomingOut = !rests && grows && cache.valid && fit < 1.1f * cache.radius;
    cache.radius = zoomingOut ? 1.1f * fit : fit;
    cache.valid  = false;
}

void CascadedShadowMap::Transition(Rhi::CommandList& commands, DepthArray& depth, Rhi::State state)
{
    if (depth.state == state)
        return;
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
    if (orthographic)
    {
        const float depthScale = XMVectorGetZ(cameraProj.r[2]);
        const float depthOffset = XMVectorGetZ(cameraProj.r[3]);
        cameraNear = (1.0f - depthOffset) / depthScale; // at depth 1
        cameraFar = -depthOffset / depthScale;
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

    FollowLight(XMVector3Normalize(XMLoadFloat3(&lightDir)));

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

        FitRadius(c, sphereRadius);
        StaticCache& cache = m_cache[c];
        const float r     = cache.radius;
        const float texel = (2.0f * r) / static_cast<float>(m_resolution);
        const XMMATRIX lightBasis = XMLoadFloat4x4(&cache.basis);

        // Snap the sphere centre in light space to integer texel multiples, then build
        // symmetric [cx - r, cx + r] x [cy - r, cy + r] ortho bounds. Every world point
        // now projects to the exact same sub-texel coordinate under camera translation and rotation.
        const XMVECTOR lightCenter = XMVector3TransformCoord(center, lightBasis);
        const int32_t half = static_cast<int32_t>(m_resolution / 2);
        const int32_t tx = static_cast<int32_t>(floorf(XMVectorGetX(lightCenter) / texel));
        const int32_t ty = static_cast<int32_t>(floorf(XMVectorGetY(lightCenter) / texel));
        cache.wanted = { tx - half, -(ty + half) };
        const float cx = static_cast<float>(tx) * texel;
        const float cy = static_cast<float>(ty) * texel;
        const float cz = XMVectorGetZ(lightCenter);

        // Keep Z range tight around the cascade sphere (+2 m margin) for maximum D16_UNORM
        // precision; DepthClipEnable=FALSE pancakes sunward occluders to z=0.
        const float zPad = 2.0f;
        const float minZ = cz - r - zPad;
        const float maxZ = cz + r + zPad;

        const XMMATRIX lightProj = XMMatrixOrthographicOffCenterLH(
            cx - r, cx + r, cy - r, cy + r, minZ, maxZ);

        cache.mapMinZ   = minZ;
        cache.mapMaxZ   = maxZ;
        m_cascadeVP[c]  = XMMatrixMultiply(lightBasis, lightProj);
        m_texelWorld[c] = texel;
        m_depthScale[c] = 1.0f / (std::max)(maxZ - minZ, 1e-3f);
    }
}

void CascadedShadowMap::BeginLayer(Rhi::CommandList& commands, const DepthArray& depth, uint32_t layer, Rhi::LoadOp load)
{
    Rhi::RenderPassDesc pass;
    pass.depth.view            = depth.texture;
    pass.depth.view.firstLayer = layer;
    pass.depth.load            = load;
    commands.BeginRenderPass(pass);
}

uint32_t CascadedShadowMap::DrawCasters(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters,
                                        const ShadowPipelines& pipelines, FXMMATRIX viewProj, const XMFLOAT3& toLight,
                                        float minCasterSize, ShadowCasterSet set)
{
    ShadowCBData cb;
    XMStoreFloat4x4(&cb.viewProj, viewProj);
    Frustum frustum;
    frustum.ExtractFromVP(viewProj);
    ShadowPassConfig cfg;
    cfg.pipelines     = &pipelines;
    cfg.viewProj      = device.Constants(cb);
    cfg.facing        = { toLight.x, toLight.y, toLight.z, 0.0f };
    cfg.skipNearPlane = true; // pancaking clamps sunward casters to z=0 instead of clipping
    cfg.minCasterSize = minCasterSize;
    cfg.casterSet     = set;
    return batcher.DrawPass(device, casters, frustum, cfg);
}

uint32_t CascadedShadowMap::Render(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters)
{
    Rhi::CommandList& commands = device.Commands();
    uint32_t draws = 0;
    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
        draws += UpdateStaticCache(device, batcher, casters, c);
    Transition(commands, m_cacheDepth, Rhi::State::ShaderRead);

    Transition(commands, m_cascades, Rhi::State::DepthWrite);
    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
    {
        StaticCache& cache = m_cache[c];
        const bool current = cache.IsMapCurrent();
        BeginLayer(commands, m_cascades, c, current ? Rhi::LoadOp::Load : Rhi::LoadOp::Discard);
        if (!current)
            ResolveCache(device, c);
        const uint32_t moving = DrawCasters(device, batcher, casters, m_pipelines, m_cascadeVP[c], cache.toLight,
                                            c >= 1 ? 1.5f * m_texelWorld[c] : 0.0f, ShadowCasterSet::Moving);
        commands.EndRenderPass();
        cache.resolved = moving == 0;
        draws += moving;
    }
    Transition(commands, m_cascades, Rhi::State::ShaderRead);
    return draws;
}

uint32_t CascadedShadowMap::UpdateStaticCache(Rhi::Device& device, ShadowBatcher& batcher,
                                              const ShadowCasterList& casters, int cascade)
{
    StaticCache&  cache = m_cache[cascade];
    const int32_t size  = static_cast<int32_t>(m_resolution);
    const int32_t moved = (std::max)(std::abs(cache.wanted.u - cache.drawn.u),
                                     std::abs(cache.wanted.v - cache.drawn.v));
    const bool redraw = !cache.valid || cache.casterHash != casters.LevelHash() || moved >= size;
    if (!redraw && moved == 0)
        return 0;
    Rhi::CommandList& commands = device.Commands();
    Transition(commands, m_cacheDepth, Rhi::State::DepthWrite);
    BeginLayer(commands, m_cacheDepth, cascade, redraw ? Rhi::LoadOp::Discard : Rhi::LoadOp::Load);
    const uint32_t draws = redraw ? RedrawCache(device, batcher, casters, cascade)
                                  : ScrollCache(device, batcher, casters, cascade);
    commands.EndRenderPass();
    return draws;
}

uint32_t CascadedShadowMap::RedrawCache(Rhi::Device& device, ShadowBatcher& batcher,
                                        const ShadowCasterList& casters, int cascade)
{
    StaticCache&  cache = m_cache[cascade];
    const int32_t size  = static_cast<int32_t>(m_resolution);
    const Window  to    = cache.wanted;
    cache.valid      = true;
    cache.resolved   = false;
    cache.casterHash = casters.LevelHash();
    cache.drawn      = to;
    cache.minZ = 0.0f;
    cache.maxZ = 1.0f;
    if (casters.LevelBounds().IsValid())
    {
        const AABB inLight = Frustum::TransformAABB(casters.LevelBounds(), XMLoadFloat4x4(&cache.basis));
        cache.minZ = inLight.min.z - k_levelDepthPad;
        cache.maxZ = inLight.max.z + k_levelDepthPad;
    }
    return DrawCacheRect(device, batcher, casters, cascade, to.u, to.v, to.u + size, to.v + size);
}

// Draws the columns exposed over the full height, then the exposed rows of the columns that stayed.
uint32_t CascadedShadowMap::ScrollCache(Rhi::Device& device, ShadowBatcher& batcher,
                                        const ShadowCasterList& casters, int cascade)
{
    StaticCache&  cache = m_cache[cascade];
    const int32_t size  = static_cast<int32_t>(m_resolution);
    const Window  to    = cache.wanted;
    const int32_t du    = to.u - cache.drawn.u, dv = to.v - cache.drawn.v;
    uint32_t draws = 0;
    if (du != 0)
        draws += DrawCacheRect(device, batcher, casters, cascade,
                               du > 0 ? cache.drawn.u + size : to.u, to.v,
                               du > 0 ? to.u + size : cache.drawn.u, to.v + size);
    if (dv != 0)
        draws += DrawCacheRect(device, batcher, casters, cascade,
                               (std::max)(to.u, cache.drawn.u), dv > 0 ? cache.drawn.v + size : to.v,
                               (std::min)(to.u, cache.drawn.u) + size, dv > 0 ? to.v + size : cache.drawn.v);
    cache.drawn    = to;
    cache.resolved = false;
    return draws;
}

uint32_t CascadedShadowMap::DrawCacheRect(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters,
                                          int cascade, int32_t u0, int32_t v0, int32_t u1, int32_t v1)
{
    const StaticCache& cache = m_cache[cascade];
    const int32_t  size  = static_cast<int32_t>(m_resolution);
    const float    texel = m_texelWorld[cascade];
    const XMMATRIX basis = XMLoadFloat4x4(&cache.basis);
    Rhi::CommandList& commands = device.Commands();

    // One piece per side of the texture's wrap-around, each its own box and viewport.
    uint32_t draws = 0;
    for (int32_t v = v0; v < v1;)
    {
        const int32_t y      = PositiveMod(v, size);
        const int32_t height = (std::min)(v1 - v, size - y);
        for (int32_t u = u0; u < u1;)
        {
            const int32_t x     = PositiveMod(u, size);
            const int32_t width = (std::min)(u1 - u, size - x);
            commands.SetViewport({ static_cast<float>(x), static_cast<float>(y),
                                   static_cast<float>(width), static_cast<float>(height) });
            commands.SetScissor({ x, y, static_cast<uint32_t>(width), static_cast<uint32_t>(height) });
            commands.SetPipeline(m_clearPipeline);
            commands.SetPassBindings({});
            commands.Draw(3);
            const XMMATRIX proj = XMMatrixOrthographicOffCenterLH(
                static_cast<float>(u) * texel, static_cast<float>(u + width) * texel,
                static_cast<float>(-(v + height)) * texel, static_cast<float>(-v) * texel,
                cache.minZ, cache.maxZ);
            draws += DrawCasters(device, batcher, casters, m_cachePipelines, XMMatrixMultiply(basis, proj),
                                 cache.toLight, cascade >= 1 ? 1.5f * texel : 0.0f, ShadowCasterSet::Level);
            u += width;
        }
        v += height;
    }
    return draws;
}

void CascadedShadowMap::ResolveCache(Rhi::Device& device, int cascade)
{
    StaticCache&  cache = m_cache[cascade];
    const int32_t size  = static_cast<int32_t>(m_resolution);
    const float   range = 1.0f / (cache.mapMaxZ - cache.mapMinZ);
    ResolveCBData data = {};
    data.origin[0]   = static_cast<uint32_t>(PositiveMod(cache.wanted.u, size));
    data.origin[1]   = static_cast<uint32_t>(PositiveMod(cache.wanted.v, size));
    data.resolution  = m_resolution;
    data.slice       = static_cast<uint32_t>(cascade);
    data.depthScale  = (cache.maxZ - cache.minZ) * range;
    data.depthOffset = (cache.minZ - cache.mapMinZ) * range;
    Rhi::CommandList& commands = device.Commands();
    commands.SetPipeline(m_resolvePipeline);
    commands.SetPassBindings(Rhi::Bindings().Constants(0, device.Constants(data)).Texture(0, m_cacheDepth.View()));
    commands.Draw(3);
    cache.resolvedWindow = cache.wanted;
    cache.resolvedMinZ   = cache.mapMinZ;
}

Rhi::TextureView CascadedShadowMap::ReadCascades(Rhi::CommandList& commands)
{
    if (m_cascades.state == Rhi::State::Undefined)
    {
        Transition(commands, m_cascades, Rhi::State::DepthWrite);
        for (uint32_t c = 0; c < CSM_NUM_CASCADES; ++c)
        {
            BeginLayer(commands, m_cascades, c, Rhi::LoadOp::Clear);
            commands.EndRenderPass();
        }
        Transition(commands, m_cascades, Rhi::State::ShaderRead);
    }
    return m_cascades.View();
}

uint32_t CascadedShadowMap::RenderProbeShadow(Rhi::Device& device, ShadowBatcher& batcher,
                                              const ShadowCasterList& casters,
                                              XMFLOAT3 lightDir,
                                              XMMATRIX probeView, XMMATRIX probeProj,
                                              float nearZ, float maxRange)
{
    m_probeMode = true;
    m_probeFar  = (std::max)(maxRange, nearZ + 1.0f);

    const XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&lightDir));
    XMFLOAT3 toLight;
    XMStoreFloat3(&toLight, dir);
    const XMMATRIX lightBasis = ShadowLightBasis(dir);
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

    Rhi::CommandList& commands = device.Commands();
    Transition(commands, m_probe, Rhi::State::DepthWrite);
    BeginLayer(commands, m_probe, 0, Rhi::LoadOp::Clear);
    const uint32_t draws = DrawCasters(device, batcher, casters, m_pipelines, m_probeVP, toLight,
                                       1.5f * m_probeTexelWorld, ShadowCasterSet::All);
    commands.EndRenderPass();
    Transition(commands, m_probe, Rhi::State::ShaderRead);
    return draws;
}

void CascadedShadowMap::Bind(Rhi::Device& device, Rhi::Bindings& bindings, bool temporalActive)
{
    CSMCBData data = {};
    bindings.Sampler(1, m_shadowSampler);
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

        bindings.Constants(6, device.Constants(data)).Texture(3, m_probe.View());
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

    bindings.Constants(6, device.Constants(data)).Texture(3, ReadCascades(device.Commands()));
}

} // namespace SE
