#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

struct MotionBlurParams
{
    bool  enabled       = false;
    float shutterAngle  = 180.0f;
    float maxBlurPixels = 32.0f;
    int   samples       = 12;
};

// Tile-based velocity motion blur (McGuire 2012 reconstruction filter):
//   Pass 0: tile max velocity (16x16 tiles, R16G16_FLOAT)
//   Pass 1: 3x3 neighbour max velocity
//   Pass 2: depth-aware gather along neighbour-max velocity, copied back into sceneHDR.
class MotionBlur
{
public:
    static constexpr uint32_t k_tileSize = 16;

    bool Init(Rhi::Device& device, uint32_t width, uint32_t height);
    void Resize(Rhi::Device& device, uint32_t width, uint32_t height);

    // Reads from sceneHDR, velocity (render-res UV delta), and the depth of `depth` (render-res),
    // writes the motion-blurred HDR image back into sceneHDR.
    void Apply(Rhi::Device& device, RenderTarget& sceneHDR, RenderTarget& velocity, RenderTarget& depth,
               const MotionBlurParams& params,
               DirectX::XMMATRIX invViewProj,
               DirectX::XMMATRIX prevViewProj,
               float nearZ, float farZ);

private:
    struct MotionBlurCB
    {
        DirectX::XMFLOAT4X4 invViewProj;
        DirectX::XMFLOAT4X4 prevViewProj;
        float targetSizeX;
        float targetSizeY;
        float rcpTargetSizeX;
        float rcpTargetSizeY;
        float tileSizeX;
        float tileSizeY;
        float shutterScale;
        float maxBlurPixels;
        float nearZ;
        float farZ;
        int   sampleCount;
        float _pad;
    };
    static_assert(sizeof(MotionBlurCB) == 176, "MotionBlurCB must match HLSL layout");

    RenderTarget m_tileMaxRT;
    RenderTarget m_neighborMaxRT;
    RenderTarget m_blurRT;

    Rhi::PipelinePtr m_tileMax;
    Rhi::PipelinePtr m_neighborMax;
    Rhi::PipelinePtr m_gather;
    Rhi::SamplerPtr  m_pointSampler;
    Rhi::SamplerPtr  m_linearSampler;
};

} // namespace SE
