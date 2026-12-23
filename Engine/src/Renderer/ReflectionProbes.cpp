#include "Engine/Renderer/ReflectionProbes.h"
#include "Engine/RHI/D3D11Interop.h"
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
    if (!m_toEquirect || !m_linearClamp || !m_cb.Create(device))
        return false;

    Rhi::TextureDesc desc;
    desc.format = Format::RGBA16_Float;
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
    if (!m_cube || !m_specular || !m_irradiance ||
        !m_depth.Init(device, k_faceSize, k_faceSize, Format::R8_UNorm, /*withDepth=*/true) ||
        !m_equirectRT.Init(device, k_width, k_height, Format::RGBA16_Float, /*withDepth=*/false, /*generateMips=*/true))
        return false;

    const auto array = [&device](const Rhi::TexturePtr& texture) {
        Rhi::TextureView view(texture);
        view.type       = Rhi::ViewType::Texture2DArray;
        view.layerCount = Rhi::k_all;
        return D3D11(device, view);
    };
    m_specularSRV   = array(m_specular);
    m_irradianceSRV = array(m_irradiance);
    for (UINT f = 0; f < 6; ++f)
    {
        D3D11_RENDER_TARGET_VIEW_DESC rd = {};
        rd.Format                         = DXGI_FORMAT_R16G16B16A16_FLOAT;
        rd.ViewDimension                  = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rd.Texture2DArray.FirstArraySlice = f;
        rd.Texture2DArray.ArraySize       = 1;
        if (FAILED(D3D11(device)->CreateRenderTargetView(D3D11(m_cube), &rd, &m_cubeRTV[f])))
            return false;
    }
    return m_specularSRV && m_irradianceSRV;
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

void ReflectionProbes::BeginFace(ID3D11DeviceContext* ctx, int face)
{
    // The probe arrays may still be bound as t8/t28 from the previous frame.
    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(8, 1, &nullSRV);
    ctx->PSSetShaderResources(28, 1, &nullSRV);

    ID3D11RenderTargetView* rtv = m_cubeRTV[face].Get();
    ctx->OMSetRenderTargets(1, &rtv, m_depth.GetDSV());
    const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    ctx->ClearRenderTargetView(rtv, black);
    ctx->ClearDepthStencilView(m_depth.GetDSV(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(k_faceSize);
    vp.Height   = static_cast<float>(k_faceSize);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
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
    const Rhi::Barrier captured = { m_cube.get(), nullptr, State::Undefined, State::ShaderRead }; // drawn natively
    commands.Barriers(&captured, 1);

    Rhi::TextureView cube(m_cube);
    cube.type       = Rhi::ViewType::Cube;
    cube.layerCount = Rhi::k_all;
    DrawFullscreen(commands, m_toEquirect, m_equirectRT, Rhi::Bindings().Texture(0, cube).Sampler(1, m_linearClamp));
    m_equirectRT.GenerateMips(commands);
    environment.FilterIrradiance(device, m_equirectRT.GetTexture(), *m_irradiance, probe);
    environment.FilterSpecular(device, m_equirectRT.GetTexture(), *m_specular, probe);
}

void ReflectionProbes::Bind(ID3D11DeviceContext* ctx, bool withProbes, float radianceScale)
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
    m_cb.Update(ctx, data);
    m_cb.BindPS(ctx, 9);
    ID3D11ShaderResourceView* specSRV = count > 0 ? m_specularSRV : nullptr;
    ID3D11ShaderResourceView* irrSRV  = count > 0 ? m_irradianceSRV : nullptr;
    ctx->PSSetShaderResources(8, 1, &irrSRV);
    ctx->PSSetShaderResources(28, 1, &specSRV);
}

} // namespace SE
