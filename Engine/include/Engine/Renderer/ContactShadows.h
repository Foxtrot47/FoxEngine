#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Near-field screen-space contact shadows: 6-8 step ray march along the sun direction
// against the forward depth buffer for sub-centimetre contact grounding.
class ContactShadows
{
public:
    bool Init(Rhi::Device& device);

    // Multiplies the shadow into the colour of hdrRT, reading its depth and the normal target.
    void Apply(Rhi::Device& device, RenderTarget& hdrRT, RenderTarget& normal,
               DirectX::XMMATRIX view, DirectX::XMMATRIX proj, DirectX::XMFLOAT3 lightDirWorld,
               uint32_t frameIndex);

    bool  enabled   = true;
    float rayLength = 0.25f;  // base world-space march distance (metres)
    float thickness = 0.06f;  // depth-band thickness to prevent false hits behind thin geometry
    float strength  = 0.55f;  // maximum darkening (keeps IBL ambient intact)
    float fadeStart = 25.0f;  // view-space distance where contact shadows begin fading
    float fadeEnd   = 45.0f;  // view-space distance where contact shadows reach zero
    int   steps     = 8;

private:
    struct alignas(16) ContactShadowCBData
    {
        DirectX::XMFLOAT4X4 proj;
        DirectX::XMFLOAT4X4 invProj;
        DirectX::XMFLOAT3   lightDirView; float rayLength;
        DirectX::XMFLOAT2   screenSize;   float thickness; float strength;
        float fadeStart; float fadeEnd; float stepCount; float frameIndex;
    };
    static_assert(sizeof(ContactShadowCBData) == 176, "ContactShadowCBData must match ContactShadows.hlsl");

    Rhi::PipelinePtr m_pipeline;
    Rhi::SamplerPtr  m_pointSampler;
};

} // namespace SE
