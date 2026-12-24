#include "Engine/Renderer/SSAO.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Fullscreen.h"
#include <random>
#include <algorithm>
#include <cstring>

using namespace DirectX;

namespace SE {

void SSAO::GenerateKernel()
{
    std::default_random_engine rng(42);
    std::uniform_real_distribution<float> dist(0.0f, 1.0f);

    for (int i = 0; i < KERNEL_SIZE; ++i)
    {
        // Random point in hemisphere (tangent space: z is up)
        float x = dist(rng) * 2.0f - 1.0f;
        float y = dist(rng) * 2.0f - 1.0f;
        float z = dist(rng); // hemisphere: z in [0,1]

        XMVECTOR v = XMVector3Normalize(XMVectorSet(x, y, z, 0.0f));

        // Scale so more samples cluster near the origin
        float scale = (float)i / (float)KERNEL_SIZE;
        scale = 0.1f + scale * scale * 0.9f; // lerp(0.1, 1.0, scale^2)
        v = XMVectorScale(v, scale);

        XMStoreFloat4(&m_kernel[i], v);
        m_kernel[i].w = 0.0f;
    }
}

bool SSAO::CreateNoiseTexture(Rhi::Device& device)
{
    // 4x4 texture of random rotation vectors (in tangent-space XY plane)
    std::default_random_engine rng(7);
    std::uniform_real_distribution<float> dist(0.0f, 1.0f);

    struct PixelRGBA8 { uint8_t r, g, b, a; };
    PixelRGBA8 pixels[16];

    for (int i = 0; i < 16; ++i)
    {
        // Random vector in XY plane, encoded as [0,1] for unorm texture
        float x = dist(rng) * 2.0f - 1.0f;
        float y = dist(rng) * 2.0f - 1.0f;
        float len = sqrtf(x * x + y * y);
        if (len > 0.001f) { x /= len; y /= len; }
        pixels[i].r = (uint8_t)((x * 0.5f + 0.5f) * 255.0f);
        pixels[i].g = (uint8_t)((y * 0.5f + 0.5f) * 255.0f);
        pixels[i].b = 128; // z = 0 encoded
        pixels[i].a = 255;
    }

    Rhi::TextureDesc desc;
    desc.width  = 4;
    desc.height = 4;
    desc.format = Rhi::Format::RGBA8_UNorm;
    desc.name   = "SSAO noise";
    m_noise = device.CreateTexture(desc, { { pixels, sizeof(PixelRGBA8) * 4, sizeof(pixels) } });
    return m_noise != nullptr;
}

bool SSAO::Init(Rhi::Device& device, uint32_t width, uint32_t height)
{
    Rhi::BlendState multiply;
    multiply.enable   = true;
    multiply.srcColor = Rhi::BlendFactor::Zero;
    multiply.dstColor = Rhi::BlendFactor::SrcColor;
    m_occlusion = CreateFullscreenPipeline(device, "Engine/Shaders/SSAO.hlsl", {}, Rhi::Format::R8_UNorm);
    m_blur      = CreateFullscreenPipeline(device, "Engine/Shaders/SSAOBlur.hlsl", {}, Rhi::Format::R8_UNorm);
    m_apply     = CreateFullscreenPipeline(device, "Engine/Shaders/SSAOApply.hlsl", {}, Rhi::Format::RGBA16_Float, multiply);
    m_clampSampler = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    m_wrapSampler  = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point });
    GenerateKernel();
    if (!m_occlusion || !m_blur || !m_apply || !m_clampSampler || !m_wrapSampler || !CreateNoiseTexture(device) ||
        !Resize(device, width, height))
        return false;
    SE_LOG_INFO("SSAO initialised — %ux%u, %d samples", width, height, KERNEL_SIZE);
    return true;
}

bool SSAO::Resize(Rhi::Device& device, uint32_t width, uint32_t height)
{
    return m_aoRT.Init(device, width, height, Rhi::Format::R8_UNorm) &&
           m_blurRT.Init(device, width, height, Rhi::Format::R8_UNorm);
}

void SSAO::Apply(Rhi::Device& device, RenderTarget& hdrRT, RenderTarget& normal, XMMATRIX proj)
{
    const float width = static_cast<float>(m_aoRT.GetWidth()), height = static_cast<float>(m_aoRT.GetHeight());
    XMMATRIX invProj = XMMatrixInverse(nullptr, proj);

    SSAOCBData cbData = {};
    XMStoreFloat4x4(&cbData.invProj, invProj);
    XMStoreFloat4x4(&cbData.proj, proj);
    memcpy(cbData.samples, m_kernel, sizeof(m_kernel));
    cbData.screenWidth  = width;
    cbData.screenHeight = height;
    cbData.noiseScaleX  = width / 4.0f;
    cbData.noiseScaleY  = height / 4.0f;
    cbData.radius       = radius;
    cbData.bias         = bias;
    cbData.power        = power;
    cbData._pad         = 0.0f;

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    hdrRT.DepthTo(commands, State::ShaderRead);
    normal.To(commands, State::ShaderRead);
    DrawFullscreen(commands, m_occlusion, m_aoRT,
                   Rhi::Bindings()
                       .Constants(0, device.Constants(cbData))
                       .Texture(0, hdrRT.GetDepthTexture())
                       .Texture(1, normal.GetTexture())
                       .Texture(2, m_noise)
                       .Sampler(0, m_clampSampler)
                       .Sampler(1, m_wrapSampler));

    const auto blur = [&](RenderTarget& source, RenderTarget& target, float x, float y) {
        source.To(commands, State::ShaderRead);
        DrawFullscreen(commands, m_blur, target,
                       Rhi::Bindings()
                           .Constants(0, device.Constants(BlurCBData{ 1.0f / width, 1.0f / height, x, y }))
                           .Texture(0, source.GetTexture())
                           .Texture(1, hdrRT.GetDepthTexture())
                           .Sampler(0, m_clampSampler));
    };
    blur(m_aoRT, m_blurRT, 1.0f, 0.0f);
    blur(m_blurRT, m_aoRT, 0.0f, 1.0f);

    // Multiplied into the scene by the blender.
    m_aoRT.To(commands, State::ShaderRead);
    DrawFullscreen(commands, m_apply, hdrRT,
                   Rhi::Bindings().Texture(0, m_aoRT.GetTexture()).Sampler(0, m_clampSampler), Rhi::LoadOp::Load);
}

} // namespace SE
