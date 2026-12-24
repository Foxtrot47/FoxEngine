#pragma once
#include "Engine/Renderer/FSRUpscaler.h"

namespace SE {

// One graphics API's FSR context, for fixed sizes.
struct FSRUpscaler::Impl
{
    virtual ~Impl() = default;
    // `jitter` in render pixels.
    virtual void Dispatch(Rhi::CommandList& commands, const DispatchParams& params, DirectX::XMFLOAT2 jitter, bool reset) = 0;
    virtual void SetVelocityFactor(float factor) = 0;

    uint32_t renderWidth = 0, renderHeight = 0, displayWidth = 0, displayHeight = 0;

    // Null (and a log entry) when FSR cannot run.
    static std::unique_ptr<Impl> CreateD3D11(Rhi::Device& device, uint32_t renderWidth, uint32_t renderHeight,
                                             uint32_t displayWidth, uint32_t displayHeight);
    static std::unique_ptr<Impl> CreateVulkan(Rhi::Device& device, uint32_t renderWidth, uint32_t renderHeight,
                                              uint32_t displayWidth, uint32_t displayHeight, bool machineLearning);
};

} // namespace SE
