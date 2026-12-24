#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Near-field screen-space contact shadows: 6-8 step ray march along the sun direction
// against the prepass depth for sub-centimetre contact grounding.
class ContactShadows
{
public:
    bool Init(Rhi::Device& device);

    // How much of the sun each pixel sees (1 = all), from the depth of `scene` and its normals.
    // Null when it cannot be made.
    Rhi::TexturePtr Compute(Rhi::Device& device, RenderTarget& scene, RenderTarget& normal,
                            DirectX::XMMATRIX view, DirectX::XMMATRIX proj, DirectX::XMFLOAT3 lightDirWorld,
                            uint32_t frameIndex);

    bool  enabled   = true;
    float rayLength = 0.25f;  // base world-space march distance (metres)
    float thickness = 0.06f;  // depth-band thickness to prevent false hits behind thin geometry
    float strength  = 0.55f;  // maximum darkening of the sunlight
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

    RenderTarget     m_visibility;
    Rhi::PipelinePtr m_pipeline;
    Rhi::SamplerPtr  m_pointSampler;
};

} // namespace SE
