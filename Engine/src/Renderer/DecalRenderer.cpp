#include "Engine/Renderer/DecalRenderer.h"
#include "Engine/Core/CacheFile.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/Fullscreen.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace SE {

bool DecalRenderer::Init(Rhi::Device& device)
{
    // Albedo keeps sRGB storage (blending and mips in linear light); normals keep RG.
    const char* shader = "Engine/Shaders/DecalBlit.hlsl";
    m_blitAlbedo  = CreateFullscreenPipeline(device, shader, {}, Rhi::Format::RGBA8_UNorm_sRGB);
    m_blitNormal  = CreateFullscreenPipeline(device, shader, {}, Rhi::Format::RG8_UNorm);
    m_linearClamp = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    return m_blitAlbedo && m_blitNormal && m_linearClamp;
}

void DecalRenderer::Prepare(Rhi::Device& device, const std::vector<DecalInstance>& decals,
                            DirectX::XMFLOAT3 eye)
{
    using namespace DirectX;
    m_count = 0;
    m_data = {};
    if (decals.empty())
    {
        // Let go of the source textures (a scene without decals).
        m_albedo = {};
        m_normal = {};
        return;
    }

    // The nearest k_maxVisible box centres, then shading order: sortOrder, ties by
    // list order so overlapping decals do not swap as the camera moves.
    m_order.resize(decals.size());
    std::iota(m_order.begin(), m_order.end(), 0u);
    const auto distanceSq = [&](uint32_t i) {
        const XMFLOAT4X4& w = decals[i].world;
        const float dx = w._41 - eye.x, dy = w._42 - eye.y, dz = w._43 - eye.z;
        return dx * dx + dy * dy + dz * dz;
    };
    if (m_order.size() > k_maxVisible)
    {
        std::nth_element(m_order.begin(), m_order.begin() + k_maxVisible, m_order.end(),
                         [&](uint32_t a, uint32_t b) { return distanceSq(a) < distanceSq(b); });
        m_order.resize(k_maxVisible);
    }
    std::sort(m_order.begin(), m_order.end(), [&](uint32_t a, uint32_t b) {
        return decals[a].sortOrder != decals[b].sortOrder ? decals[a].sortOrder < decals[b].sortOrder : a < b;
    });

    // Texture arrays: rebuilt only when a decal needs a texture they lack.
    std::vector<Rhi::TexturePtr> neededAlbedo, neededNormal;
    const auto need = [](std::vector<Rhi::TexturePtr>& set, const Texture2D* texture) {
        if (texture && texture->IsValid() && std::find(set.begin(), set.end(), texture->GetTexture()) == set.end())
            set.push_back(texture->GetTexture());
    };
    for (uint32_t index : m_order)
    {
        need(neededAlbedo, decals[index].albedo);
        need(neededNormal, decals[index].normal);
    }
    const auto refresh = [&](TextureArray& current, std::vector<Rhi::TexturePtr>& needed, bool srgb, const char* label) {
        if (needed.size() > k_maxTextures)
        {
            static bool warned = false;
            if (!warned)
                SE_LOG_WARN("DecalRenderer: %zu %s textures in view; decals past the first %u show white",
                            needed.size(), label, k_maxTextures);
            warned = true;
            needed.resize(k_maxTextures);
        }
        const bool covered = std::all_of(needed.begin(), needed.end(), [&](const Rhi::TexturePtr& source) {
            return std::find(current.sources.begin(), current.sources.end(), source) != current.sources.end();
        });
        if (covered && (current.array || needed.empty()))
            return;
        current = {};
        if (needed.empty())
            return;
        current.array = BuildArray(device, needed, srgb);
        if (current.array)
            current.sources = std::move(needed);
    };
    refresh(m_albedo, neededAlbedo, true, "albedo");
    refresh(m_normal, neededNormal, false, "normal");

    const auto sliceOf = [](const TextureArray& set, const Texture2D* texture) {
        if (!texture || !texture->IsValid())
            return -1;
        const auto it = std::find(set.sources.begin(), set.sources.end(), texture->GetTexture());
        return it == set.sources.end() ? -1 : static_cast<int>(it - set.sources.begin());
    };

    static const AABB k_unitBox = { { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } };
    m_upload.clear();
    for (uint32_t index : m_order)
    {
        const DecalInstance& decal = decals[index];
        const XMMATRIX world = XMLoadFloat4x4(&decal.world);
        XMVECTOR determinant;
        const XMMATRIX inverse = XMMatrixInverse(&determinant, world);
        if (std::fabs(XMVectorGetX(determinant)) < 1e-12f)
            continue; // a zero-size box projects nothing

        DecalGPU gpu = {};
        XMStoreFloat4x4(&gpu.worldToDecal, inverse);
        XMStoreFloat3(&gpu.axisX, XMVector3Normalize(world.r[0]));
        XMStoreFloat3(&gpu.axisY, XMVector3Normalize(world.r[1]));
        XMStoreFloat3(&gpu.axisZ, XMVector3Normalize(world.r[2]));
        const float startDeg = std::clamp(decal.angleFadeStart, 0.0f, 90.0f);
        const float endDeg = std::clamp(decal.angleFadeEnd, startDeg, 90.0f);
        const float cosStart = std::cos(XMConvertToRadians(startDeg));
        const float cosEnd = std::cos(XMConvertToRadians(endDeg));
        gpu.angleFadeScale = 1.0f / (std::max)(cosStart - cosEnd, 1e-3f);
        gpu.angleFadeBias = -cosEnd * gpu.angleFadeScale;
        gpu.opacity = std::clamp(decal.opacity, 0.0f, 1.0f);
        gpu.color = decal.color;
        gpu.roughness = std::clamp(decal.roughness, 0.04f, 1.0f);
        gpu.metallic = std::clamp(decal.metallic, 0.0f, 1.0f);
        gpu.normalStrength = std::clamp(decal.normalStrength, 0.0f, 1.0f);
        gpu.albedoSlice = sliceOf(m_albedo, decal.albedo);
        gpu.normalSlice = sliceOf(m_normal, decal.normal);
        gpu.flags = (decal.affectAlbedo ? 1u : 0u) | (decal.affectMaterial ? 2u : 0u);
        m_bounds[m_upload.size()] = Frustum::TransformAABB(k_unitBox, world);
        m_upload.push_back(gpu);
    }
    if (m_upload.empty())
        return;

    m_data  = device.Upload(m_upload.data(), m_upload.size() * sizeof(DecalGPU), Rhi::Usage::ShaderRead);
    m_count = static_cast<uint32_t>(m_upload.size());
}

uint64_t DecalRenderer::Hash() const
{
    return HashBytes(m_upload.data(), m_count * sizeof(DecalGPU));
}

void DecalRenderer::Bind(Rhi::Bindings& bindings) const
{
    if (m_count == 0)
        return;
    bindings.Buffer(30, m_data);
    const auto add = [&bindings](uint32_t slot, const Rhi::TexturePtr& array) {
        if (!array)
            return;
        Rhi::TextureView view(array);
        view.type       = Rhi::ViewType::Texture2DArray;
        view.layerCount = Rhi::k_all;
        bindings.Texture(slot, view);
    };
    add(31, m_albedo.array);
    add(32, m_normal.array);
}

Rhi::TexturePtr DecalRenderer::BuildArray(Rhi::Device& device, const std::vector<Rhi::TexturePtr>& sources, bool srgb)
{
    using Rhi::State;
    Rhi::TextureDesc desc;
    desc.width  = desc.height = k_textureSize;
    desc.layers = static_cast<uint32_t>(sources.size());
    desc.format = srgb ? Rhi::Format::RGBA8_UNorm_sRGB : Rhi::Format::RG8_UNorm;
    desc.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::RenderTarget;
    desc.name   = srgb ? "decal albedo" : "decal normals";
    for (uint32_t size = k_textureSize; size > 1; size /= 2)
        ++desc.mipLevels;
    Rhi::TexturePtr array = device.CreateTexture(desc);
    if (!array)
        return nullptr;

    Rhi::CommandList& commands = device.Commands();
    const Rhi::Barrier toTarget = { array.get(), nullptr, State::Undefined, State::RenderTarget };
    commands.Barriers(&toTarget, 1);
    for (uint32_t slice = 0; slice < desc.layers; ++slice)
    {
        Rhi::TextureView source(sources[slice]);
        source.format = srgb ? Rhi::ToSrgb(source.texture->Desc().format) : Rhi::ToLinear(source.texture->Desc().format);
        const float texels = static_cast<float>((std::max)(source.texture->Desc().width, source.texture->Desc().height));
        BlitCB cb = {};
        cb.sourceLod = (std::max)(0.0f, std::log2(texels / static_cast<float>(k_textureSize)));
        cb.normalMap = srgb ? 0.0f : 1.0f;
        Rhi::TextureView target(array);
        target.firstLayer = slice;
        DrawFullscreen(commands, srgb ? m_blitAlbedo : m_blitNormal, target,
                       Rhi::Bindings().Constants(0, device.Constants(cb)).Texture(0, source).Sampler(0, m_linearClamp));
    }
    commands.GenerateMips(*array, State::RenderTarget);
    return array;
}

} // namespace SE
