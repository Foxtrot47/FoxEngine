#include "Engine/Renderer/EnvironmentLighting.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Fullscreen.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>

namespace SE {

bool EnvironmentLighting::Init(Rhi::Device& device)
{
    const char* shader = "Engine/Shaders/EnvironmentFilter.hlsl";
    m_filter     = CreateFullscreenPipeline(device, shader, {}, Rhi::Format::RGBA16_Float);
    m_brdfFilter = CreateFullscreenPipeline(device, shader, {}, Rhi::Format::RG16_Float);
    Rhi::SamplerDesc sampler;
    sampler.filter    = sampler.mipFilter = Rhi::Filter::Point;
    sampler.addressU  = sampler.addressV = Rhi::AddressMode::Clamp;
    sampler.maxLod    = 0.0f;
    m_sampler    = device.CreateSampler(sampler);
    return m_filter && m_brdfFilter && m_sampler;
}

EnvironmentLighting::FilterCB EnvironmentLighting::MakeCB(const Params& params, float sourceMips)
{
    FilterCB cb = {};
    const float rad = DirectX::XMConvertToRadians(params.rotationDegrees);
    cb.sourceMipCount = sourceMips;
    cb.rotationCos = std::cos(rad);
    cb.rotationSin = std::sin(rad);
    cb.intensity = (std::max)(0.0f, params.intensity);
    return cb;
}

void EnvironmentLighting::DrawFilter(Rhi::Device& device, const Rhi::PipelinePtr& pipeline,
                                     const Rhi::TextureView& source, const Rhi::TextureView& target, const FilterCB& data)
{
    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    Rhi::Barrier barrier = { target.texture, nullptr, State::Undefined, State::RenderTarget,
                             target.firstMip, 1, target.firstLayer, 1 };
    commands.Barriers(&barrier, 1);
    Rhi::Bindings bindings;
    bindings.Constants(0, device.Constants(data)).Sampler(0, m_sampler);
    if (source.texture)
        bindings.Texture(0, source);
    DrawFullscreen(commands, pipeline, target, bindings);
    barrier.before = State::RenderTarget;
    barrier.after  = State::ShaderRead;
    commands.Barriers(&barrier, 1);
}

void EnvironmentLighting::QueueAverageReadback(Rhi::Device& device)
{
    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const Rhi::Barrier toCopy   = { m_irradiance.get(), nullptr, State::ShaderRead, State::CopySource };
    const Rhi::Barrier fromCopy = { m_irradiance.get(), nullptr, State::CopySource, State::ShaderRead };
    if (m_readbacks.back().data)
        std::rotate(m_readbacks.begin(), m_readbacks.begin() + 1, m_readbacks.end());
    size_t slot = 0;
    while (slot + 1 < m_readbacks.size() && m_readbacks[slot].data)
        ++slot;
    commands.Barriers(&toCopy, 1);
    m_readbacks[slot] = { commands.ReadTexture(*m_irradiance), m_storageScale };
    commands.Barriers(&fromCopy, 1);
}

void EnvironmentLighting::PollAverageIrradiance(Rhi::Device& device, bool wait)
{
    // Newest first. When the newest copy is not finished yet an older finished one is
    // used, so a sky that changes every frame still updates.
    bool newest = true;
    for (size_t i = m_readbacks.size(); i-- > 0;)
    {
        if (!m_readbacks[i].data)
            continue;
        if (wait && newest)
            device.Submit(); // the copy may have been recorded this frame
        const void* pixels = m_readbacks[i].data->Data(wait && newest);
        newest = false;
        if (!pixels)
            continue;

        const Rhi::TextureDesc& desc = m_irradiance->Desc();
        double sumR = 0.0, sumG = 0.0, sumB = 0.0, sumW = 0.0;
        const uint8_t* rows = static_cast<const uint8_t*>(pixels);
        for (uint32_t y = 0; y < desc.height; ++y)
        {
            const float lat = (0.5f - (static_cast<float>(y) + 0.5f) / static_cast<float>(desc.height)) * DirectX::XM_PI;
            const double w = static_cast<double>(std::cos(lat));
            const auto* px = reinterpret_cast<const DirectX::PackedVector::HALF*>(rows + y * m_readbacks[i].data->RowPitch());
            for (uint32_t x = 0; x < desc.width; ++x)
            {
                const float r = DirectX::PackedVector::XMConvertHalfToFloat(px[x * 4 + 0]);
                const float g = DirectX::PackedVector::XMConvertHalfToFloat(px[x * 4 + 1]);
                const float b = DirectX::PackedVector::XMConvertHalfToFloat(px[x * 4 + 2]);
                if (std::isfinite(r) && std::isfinite(g) && std::isfinite(b))
                {
                    sumR += static_cast<double>((std::max)(0.0f, r)) * w;
                    sumG += static_cast<double>((std::max)(0.0f, g)) * w;
                    sumB += static_cast<double>((std::max)(0.0f, b)) * w;
                    sumW += w;
                }
            }
        }

        const double inv = 1.0 / static_cast<double>(m_readbacks[i].storageScale);
        if (sumW > 0.0)
            m_averageIrradiance = { static_cast<float>(sumR / sumW * inv),
                                    static_cast<float>(sumG / sumW * inv),
                                    static_cast<float>(sumB / sumW * inv) };
        // Older copies are stale now too.
        std::fill(m_readbacks.begin(), m_readbacks.begin() + i + 1, AverageReadback{});
        std::rotate(m_readbacks.begin(), m_readbacks.begin() + i + 1, m_readbacks.end());
        return;
    }
}

bool EnvironmentLighting::Build(Rhi::Device& device, const Rhi::TextureView& panorama, const Params& params)
{
    if (!panorama.texture)
    {
        Clear();
        return false;
    }

    using Rhi::Usage;
    Rhi::TextureDesc desc;
    desc.usage = Usage::RenderTarget | Usage::ShaderRead | Usage::CopySource;
    const auto create = [&](Rhi::TexturePtr& texture, uint32_t width, uint32_t height, uint32_t mips,
                            Rhi::Format format, const char* name) {
        if (texture)
            return true;
        desc.width     = width;
        desc.height    = height;
        desc.mipLevels = mips;
        desc.format    = format;
        desc.name      = name;
        texture = device.CreateTexture(desc);
        return texture != nullptr;
    };
    const bool haveLut = m_brdfLut != nullptr;
    if (!create(m_irradiance, 64, 32, 1, Rhi::Format::RGBA16_Float, "irradiance") ||
        !create(m_specular, 512, 256, 9, Rhi::Format::RGBA16_Float, "prefiltered specular") ||
        !create(m_brdfLut, 128, 128, 1, Rhi::Format::RG16_Float, "BRDF LUT"))
    {
        Clear();
        return false;
    }

    FilterIrradiance(device, panorama, *m_irradiance, 0, params);
    FilterSpecular(device, panorama, *m_specular, 0, params);
    if (!haveLut)
    {
        FilterCB brdf = {};
        brdf.mode = 2;
        brdf.sampleCount = 128;
        DrawFilter(device, m_brdfFilter, {}, m_brdfLut, brdf);
    }
    m_storageScale = (std::max)(params.storageScale, 1e-12f);
    QueueAverageReadback(device);
    SE_LOG_INFO("EnvironmentLighting: generated irradiance, GGX specular, and BRDF LUT");
    return true;
}

void EnvironmentLighting::FilterIrradiance(Rhi::Device& device, const Rhi::TextureView& source, Rhi::Texture& target,
                                           uint32_t layer, const Params& params)
{
    FilterCB cb = MakeCB(params, 1.0f);
    cb.mode = 1;
    Rhi::TextureView view(&target);
    view.mipCount   = 1;
    view.firstLayer = layer;
    DrawFilter(device, m_filter, source, view, cb);
}

void EnvironmentLighting::FilterSpecular(Rhi::Device& device, const Rhi::TextureView& source, Rhi::Texture& target,
                                         uint32_t layer, const Params& params)
{
    const uint32_t mipCount = target.Desc().mipLevels;
    FilterCB cb = MakeCB(params, static_cast<float>(source.texture->Desc().mipLevels));
    Rhi::TextureView view(&target);
    view.mipCount   = 1;
    view.firstLayer = layer;
    for (uint32_t mip = 0; mip < mipCount; ++mip)
    {
        cb.roughness = mipCount > 1
            ? static_cast<float>(mip) / static_cast<float>(mipCount - 1) : 0.0f;
        cb.sampleCount = mip == 0 ? 1 : 128;
        cb.outputWidth = static_cast<float>((std::max)(1u, target.Desc().width >> mip));
        view.firstMip = mip;
        DrawFilter(device, m_filter, source, view, cb);
    }
}

void EnvironmentLighting::Clear()
{
    m_irradiance.reset();
    m_specular.reset();
    m_brdfLut.reset();
    m_readbacks = {};
    m_averageIrradiance = { 0.0f, 0.0f, 0.0f };
}

} // namespace SE
