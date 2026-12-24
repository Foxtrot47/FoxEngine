#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Screen-Space Ambient Occlusion post-process.
// Call Apply() after the forward pass but before bloom/tone mapping.
// Reads depth + normal MRT buffers; outputs AO-darkened HDR scene.
class SSAO
{
public:
    bool Init(Rhi::Device& device, uint32_t width, uint32_t height);
    bool Resize(Rhi::Device& device, uint32_t width, uint32_t height);

    // Computes AO from the depth of hdrRT and the normal target, and multiplies it into hdrRT.
    void Apply(Rhi::Device& device, RenderTarget& hdrRT, RenderTarget& normal, DirectX::XMMATRIX proj);

    float radius  = 0.5f;   // sampling radius in view-space units
    float bias    = 0.025f; // depth bias to prevent self-occlusion
    float power   = 2.0f;   // AO contrast power

private:
    static constexpr int KERNEL_SIZE = 64;

    struct alignas(16) SSAOCBData
    {
        DirectX::XMFLOAT4X4 invProj;           // 64 bytes
        DirectX::XMFLOAT4X4 proj;              // 64 bytes
        DirectX::XMFLOAT4   samples[KERNEL_SIZE]; // 1024 bytes
        float screenWidth, screenHeight;        // 8 bytes
        float noiseScaleX, noiseScaleY;         // 8 bytes
        float radius;                           // 4 bytes
        float bias;                             // 4 bytes
        float power;                            // 4 bytes
        float _pad;                             // 4 bytes
    };  // Total: 1184 bytes

    struct alignas(16) BlurCBData
    {
        float texelSizeX, texelSizeY;
        float dirX, dirY;
    };

    void GenerateKernel();
    bool CreateNoiseTexture(Rhi::Device& device);

    RenderTarget      m_aoRT;   // AO result
    RenderTarget      m_blurRT; // blur intermediate
    Rhi::PipelinePtr  m_occlusion;
    Rhi::PipelinePtr  m_blur;
    Rhi::PipelinePtr  m_apply;
    Rhi::TexturePtr   m_noise;
    Rhi::SamplerPtr   m_clampSampler;
    Rhi::SamplerPtr   m_wrapSampler;
    DirectX::XMFLOAT4 m_kernel[KERNEL_SIZE];
};

} // namespace SE
