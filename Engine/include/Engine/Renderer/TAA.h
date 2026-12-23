#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Temporal Anti-Aliasing. Consumes the HDR scene, depth, and the velocity
// buffer written by the forward pass; accumulates a history target and writes
// the resolved image back into the scene RT.
class TAA
{
public:
    bool Init(Rhi::Device& device, uint32_t width, uint32_t height);
    void Resize(Rhi::Device& device, uint32_t width, uint32_t height);

    // Halton (2,3) sub-pixel jitter offset in NDC units for the current frame.
    // Call once per frame before building the projection matrix.
    DirectX::XMFLOAT2 NextJitter(uint32_t width, uint32_t height);

    // historyScale rescales last frame's history to this frame's pre-exposure
    // (pre-exposure now / then).
    void Apply(Rhi::Device& device, RenderTarget& sceneRT, RenderTarget& velocity,
               DirectX::XMMATRIX invViewProj, DirectX::XMMATRIX prevViewProj, float historyScale = 1.0f);

    // Discard accumulated history (scene load, teleport, toggle).
    void ResetHistory() { m_historyValid = false; }
    // Restart the jitter sequence (frame captures).
    void ResetJitter() { m_jitterIndex = 0; }

    bool  enabled     = true;
    float blendFactor = 0.93f; // history weight
    float clampGamma  = 1.25f; // variance clip width (stddevs)

private:
    struct CBData
    {
        DirectX::XMFLOAT4X4 invViewProj;
        DirectX::XMFLOAT4X4 prevViewProj;
        float rcpFrameX;
        float rcpFrameY;
        float blendFactor;
        float reset;
        float clampGamma;
        float historyScale;
        float _pad[2];
    };

    Rhi::PipelinePtr m_pipeline;
    Rhi::SamplerPtr  m_pointSampler;
    Rhi::SamplerPtr  m_linearSampler;
    RenderTarget     m_resolveRT;
    RenderTarget     m_historyRT;
    uint32_t         m_jitterIndex = 0;
    bool             m_historyValid = false;
};

} // namespace SE
