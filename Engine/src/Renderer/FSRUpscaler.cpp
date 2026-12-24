#include "Renderer/FSRBackend.h"
#include <cmath>

namespace SE {

namespace {

float Halton(int32_t index, int32_t base)
{
    float fraction = 1.0f, result = 0.0f;
    for (; index > 0; index /= base)
    {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
    }
    return result;
}

} // namespace

FSRUpscaler::FSRUpscaler() = default;
FSRUpscaler::~FSRUpscaler() = default;

bool FSRUpscaler::Init(Rhi::Device& device, uint32_t renderWidth, uint32_t renderHeight,
                       uint32_t displayWidth, uint32_t displayHeight, bool machineLearning)
{
    Shutdown();
    m_renderWidth   = renderWidth;
    m_renderHeight  = renderHeight;
    m_displayWidth  = displayWidth;
    m_displayHeight = displayHeight;
    m_machineLearning = machineLearning;
    m_jitterIndex   = 0;
    m_reset         = true;
#ifdef FOX_FSR_D3D11
    if (device.GetApi() == Rhi::Api::D3D11)
        m_impl = Impl::CreateD3D11(device, renderWidth, renderHeight, displayWidth, displayHeight);
#endif
    if (device.GetApi() == Rhi::Api::Vulkan)
        m_impl = Impl::CreateVulkan(device, renderWidth, renderHeight, displayWidth, displayHeight, machineLearning);
    return m_impl != nullptr;
}

void FSRUpscaler::Shutdown() { m_impl.reset(); }

void FSRUpscaler::SetVelocityFactor(float factor)
{
    if (m_impl)
        m_impl->SetVelocityFactor(factor);
}

// The sequence FSR recommends: Halton (2, 3), eight samples per output pixel.
DirectX::XMFLOAT2 FSRUpscaler::NextJitter()
{
    const float ratio = static_cast<float>(m_displayWidth) / static_cast<float>(m_renderWidth);
    const int32_t phaseCount = static_cast<int32_t>(8.0f * std::pow(ratio, 2.0f));
    m_jitterPixels = { Halton(m_jitterIndex + 1, 2) - 0.5f, Halton(m_jitterIndex + 1, 3) - 0.5f };
    m_jitterIndex = (m_jitterIndex + 1) % phaseCount;

    // Pixel-space jitter -> NDC translation for the projection matrix.
    return { 2.0f * m_jitterPixels.x / static_cast<float>(m_renderWidth),
             -2.0f * m_jitterPixels.y / static_cast<float>(m_renderHeight) };
}

void FSRUpscaler::Dispatch(Rhi::CommandList& commands, const DispatchParams& params)
{
    if (!m_impl)
        return;
    m_impl->Dispatch(commands, params, m_jitterPixels, m_reset);
    commands.InvalidateState();
    m_reset = false;
}

} // namespace SE
