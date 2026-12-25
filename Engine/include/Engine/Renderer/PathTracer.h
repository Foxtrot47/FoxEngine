#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// The reference the other ray-traced effects are judged by: a path tracer that adds samples for as
// long as nothing changes (PathTrace.hlsl).
class PathTracer
{
public:
    static constexpr uint32_t k_samplesPerFrame = 4;
    uint32_t bounces = 8; // 0: direct light only

    // When a shader does not compile (logged), Render does nothing.
    void Init(Rhi::Device& device);
    void Restart() { m_samples = 0; }
    uint32_t Samples() const { return m_samples; }

    // Adds samples and replaces `target`, except where only sky is seen. `bindings`: what Basic.hlsl
    // reads per pass and the RayScene. The sum starts over when the view, the size or `sceneHash` changes.
    void Render(Rhi::Device& device, RenderTarget& target, const Rhi::Bindings& bindings, DirectX::FXMMATRIX view,
                DirectX::CXMMATRIX proj, uint64_t sceneHash);

private:
    Rhi::PipelinePtr m_trace, m_resolve;
    RenderTarget     m_sum; // RGBA32F; alpha = samples that hit something
    uint32_t         m_samples = 0;
    uint64_t         m_hash = 0;
};

} // namespace SE
