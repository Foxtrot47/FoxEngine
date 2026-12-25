#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include <memory>
#include "Engine/RHI/Rhi.h"

namespace SE {

// Turns a ray-traced occlusion signal of about one ray per pixel into a clean one over a few frames,
// with NVIDIA's NRD (CMake FOX_NRD). A build without it has no denoiser: Init returns false.
class Denoiser
{
public:
    // Distances map to occlusion as 2 h / (h + k_occlusionDistance + k_occlusionDistancePerMetre * viewZ).
    static constexpr float k_occlusionDistance = 3.0f;
    static constexpr float k_occlusionDistancePerMetre = 0.1f;
    // At or beyond this view depth (metres) a pixel is sky, and its output is undefined.
    static constexpr float k_range = 100000.0f;

    struct Inputs // full resolution, all in State::ShaderRead
    {
        Rhi::TexturePtr velocity;        // uv-space, current - previous, without jitter
        // RGB10A2. With n = world normal / (|x| + |y| + |z|): r = (n.x + n.y + 1) / 2, g = (n.y - n.x + 1) / 2 and
        // b = (roughness + 1) / 2, or (1 - roughness) / 2 when n.z < 0. The roughness is linear and at least 0.003.
        Rhi::TexturePtr normalRoughness;
        Rhi::TexturePtr viewZ;           // view depth in metres; k_range or more for sky
        Rhi::TexturePtr occlusion;       // the mapped hit distance, 0..2
    };

    Denoiser();
    ~Denoiser();
    Denoiser(const Denoiser&) = delete;
    Denoiser& operator=(const Denoiser&) = delete;

    bool Init(Rhi::Device& device, uint32_t width, uint32_t height);
    // Camera cut or scene change: the next frame starts without history.
    void ResetHistory();

    // Visibility (1 = open, may exceed it: clamp) in State::ShaderRead; null when it failed (logged).
    // `proj` is without jitter; `jitter` is what was added to its _31 and _32. `frameIndex` advances by
    // one per call, a gap drops the history. `deltaTime` in seconds.
    Rhi::TexturePtr Denoise(Rhi::Device& device, const Inputs& inputs, DirectX::FXMMATRIX view, DirectX::CXMMATRIX proj,
                            DirectX::XMFLOAT2 jitter, uint32_t frameIndex, float deltaTime);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace SE
