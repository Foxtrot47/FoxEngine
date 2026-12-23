#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/FullscreenQuad.h"
#include "Engine/Renderer/RenderTarget.h"
#include "Engine/Renderer/ShaderLibrary.h"

namespace SE {

// Near-field screen-space contact shadows: 6-8 step ray march along the sun direction
// against the forward depth buffer for sub-centimetre contact grounding.
class ContactShadows
{
public:
    bool Init(Rhi::Device& device, ShaderLibrary& shaders);
    void Shutdown();

    // Multiplies contact shadow attenuation directly into hdrRT (using DestColor * SrcColor blend).
    void Apply(ID3D11DeviceContext* ctx,
               RenderTarget& hdrRT,
               ID3D11ShaderResourceView* depthSRV,
               ID3D11ShaderResourceView* normalSRV,
               DirectX::XMMATRIX view,
               DirectX::XMMATRIX proj,
               DirectX::XMFLOAT3 lightDirWorld,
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

    const ShaderPermutation*                  m_perm = nullptr;
    ConstantBuffer<ContactShadowCBData>       m_cb;
    FullscreenQuad                            m_quad;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_pointSampler;
    Microsoft::WRL::ComPtr<ID3D11BlendState>   m_multiplyBlend;
};

} // namespace SE
