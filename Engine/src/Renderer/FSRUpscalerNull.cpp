#include "Engine/Renderer/FSRUpscaler.h"
#include "Engine/Core/Logger.h"

// Platforms without FSR yet: Init fails, so the scene renders at full resolution.
namespace SE {

struct FSRUpscaler::Impl {};

FSRUpscaler::FSRUpscaler() = default;
FSRUpscaler::~FSRUpscaler() = default;
bool FSRUpscaler::Init(Rhi::Device&, uint32_t renderWidth, uint32_t renderHeight, uint32_t displayWidth, uint32_t displayHeight)
{
    m_renderWidth   = renderWidth;
    m_renderHeight  = renderHeight;
    m_displayWidth  = displayWidth;
    m_displayHeight = displayHeight;
    SE_LOG_WARN("FSR is not available on this platform; rendering at full resolution");
    return false;
}
void FSRUpscaler::Shutdown() {}
DirectX::XMFLOAT2 FSRUpscaler::NextJitter() { return {}; }
void FSRUpscaler::Dispatch(Rhi::CommandList&, const DispatchParams&) {}
void FSRUpscaler::SetVelocityFactor(float) {}

} // namespace SE
