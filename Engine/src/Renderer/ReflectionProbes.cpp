#include "Engine/Renderer/ReflectionProbes.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/EnvironmentLighting.h"
#include "Engine/Renderer/Fullscreen.h"

namespace SE {

bool ReflectionProbes::Init(Rhi::Device& device)
{
    using Rhi::Format;
    m_toEquirect  = CreateFullscreenPipeline(device, "Engine/Shaders/CubeToEquirect.hlsl", {}, Format::RGBA16_Float);
    m_linearClamp = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    if (!m_toEquirect || !m_linearClamp)
        return false;

    Rhi::TextureDesc desc;
    desc.format = k_captureFormat;
    desc.usage  = Rhi::Usage::RenderTarget | Rhi::Usage::ShaderRead;
    desc.width  = desc.height = k_faceSize;
    desc.layers = 6;
    desc.cube   = true;
    desc.name   = "probe cube";
    m_cube = device.CreateTexture(desc);

    desc.cube      = false;
    desc.width     = k_width;
    desc.height    = k_height;
    desc.mipLevels = k_mipCount;
    desc.layers    = k_maxReflectionProbes;
    desc.name      = "probe specular";
    m_specular = device.CreateTexture(desc);
    desc.width     = k_irradWidth;
    desc.height    = k_irradHeight;
    desc.mipLevels = 1;
    desc.name      = "probe irradiance";
    m_irradiance = device.CreateTexture(desc);
    m_arraysReadable = false;

    Rhi::TextureDesc depth;
    depth.width  = depth.height = k_faceSize;
    depth.format = Format::D32_Float;
    depth.usage  = Rhi::Usage::DepthStencil;
    depth.name   = "probe depth";
    m_depth = device.CreateTexture(depth);
    return m_cube && m_specular && m_irradiance && m_depth &&
           m_equirectRT.Init(device, k_width, k_height, Format::RGBA16_Float, /*withDepth=*/false, /*generateMips=*/true);
}

void ReflectionProbes::SetProbes(const std::vector<Probe>& probes)
{
    m_probes = probes;
    if (m_probes.size() > k_maxReflectionProbes)
    {
        SE_LOG_WARN("only the first 8 reflection probes are used");
        m_probes.resize(k_maxReflectionProbes);
    }
}

Rhi::RenderPassDesc ReflectionProbes::FacePass(Rhi::CommandList& commands, uint32_t face)
{
    using Rhi::State;
    const Rhi::Barrier barriers[] = {
        { m_cube.get(), nullptr, State::Undefined, State::RenderTarget, 0, 1, face, 1 },
        { m_depth.get(), nullptr, State::Undefined, State::DepthWrite },
    };
    commands.Barriers(barriers, 2);
    Rhi::RenderPassDesc pass;
    Rhi::TextureView view(m_cube);
    view.firstLayer = face;
    pass.colors.Add({ view, Rhi::LoadOp::Clear, { 0.0f, 0.0f, 0.0f, 1.0f } });
    pass.depth.view  = m_depth;
    pass.depth.load  = Rhi::LoadOp::Clear;
    pass.depth.clear = 0.0f; // the far plane
    pass.depth.store = Rhi::StoreOp::Discard;
    return pass;
}

void ReflectionProbes::ResolveProbe(Rhi::Device& device, uint32_t probe, EnvironmentLighting& environment)
{
    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    if (!m_arraysReadable) // the lit pass binds every layer, captured or not
    {
        const Rhi::Barrier barriers[] = { { m_specular.get(), nullptr, State::Undefined, State::ShaderRead },
                                          { m_irradiance.get(), nullptr, State::Undefined, State::ShaderRead } };
        commands.Barriers(barriers, 2);
        m_arraysReadable = true;
    }
    const Rhi::Barrier captured = { m_cube.get(), nullptr, State::RenderTarget, State::ShaderRead };
    commands.Barriers(&captured, 1);

    Rhi::TextureView cube(m_cube);
    cube.type       = Rhi::ViewType::Cube;
    cube.layerCount = Rhi::k_all;
    DrawFullscreen(commands, m_toEquirect, m_equirectRT, Rhi::Bindings().Texture(0, cube).Sampler(0, m_linearClamp));
    m_equirectRT.GenerateMips(commands);
    environment.FilterIrradiance(device, m_equirectRT.GetTexture(), *m_irradiance, probe);
    environment.FilterSpecular(device, m_equirectRT.GetTexture(), *m_specular, probe);
}

void ReflectionProbes::Bind(Rhi::Device& device, Rhi::Bindings& bindings, bool withProbes, float radianceScale) const
{
    ProbeCBData data = {};
    const uint32_t count = withProbes ? GetCount() : 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        const Probe& p = m_probes[i];
        data.center[i]  = { p.position.x, p.position.y, p.position.z, 0.0f };
        data.extents[i] = { p.extents.x, p.extents.y, p.extents.z, p.blendDistance };
    }
    data.info = { static_cast<float>(count), static_cast<float>(k_mipCount), radianceScale, 0.0f };
    bindings.Constants(9, device.Constants(data));
    if (count == 0)
        return;
    const auto array = [](const Rhi::TexturePtr& texture) {
        Rhi::TextureView view(texture);
        view.type       = Rhi::ViewType::Texture2DArray;
        view.layerCount = Rhi::k_all;
        return view;
    };
    bindings.Texture(8, array(m_irradiance)).Texture(28, array(m_specular));
}

} // namespace SE
