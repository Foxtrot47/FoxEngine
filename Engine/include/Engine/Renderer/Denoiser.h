#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include <memory>
#include "Engine/RHI/Rhi.h"

namespace SE {

// Turns a ray-traced signal of about one ray per pixel into a clean one over a few frames,
// with NVIDIA's NRD (CMake FOX_NRD). A build without it has no denoiser: Init returns false.
class Denoiser
{
public:
    enum class Signal { Occlusion, Reflections };

    // At or beyond this view depth (metres) a pixel is sky, and its output is undefined.
    static constexpr float k_range = 100000.0f;

    struct Inputs // full resolution, all in State::ShaderRead
    {
        Rhi::TexturePtr velocity;        // RG16F: uv-space, current - previous, without jitter; Usage::CopySource
        // RGB10A2. With n = world normal / (|x| + |y| + |z|): r = (n.x + n.y + 1) / 2, g = (n.y - n.x + 1) / 2 and
        // b = (roughness + 1) / 2, or (1 - roughness) / 2 when n.z < 0. The roughness is linear and at least 0.003.
        Rhi::TexturePtr normalRoughness;
        Rhi::TexturePtr viewZ;           // view depth in metres; k_range or more for sky
        // Occlusion: visibility, 0 at a touching surface to 1 at `radius` or beyond.
        // Reflections: YCoCg radiance and squeezed hit distance (RayReflections.hlsl PackRadiance).
        Rhi::TexturePtr signal;
    };

    Denoiser();
    ~Denoiser();
    Denoiser(const Denoiser&) = delete;
    Denoiser& operator=(const Denoiser&) = delete;

    static bool IsAvailable(); // whether this build has one
    bool Init(Rhi::Device& device, Signal signal, uint32_t width, uint32_t height);
    void Release(); // back to before Init
    // Camera cut or scene change: the next frame starts without history.
    void ResetHistory();

    // The denoised signal, packed as it came, in State::ShaderRead; null when it failed (logged).
    // `proj` is without jitter; `jitter` is what was added to its _31 and _32. `frameIndex` advances by
    // one per call, a gap drops the history. `radius` of the occlusion in metres, `deltaTime` in seconds and above 0.
    // `halfRate`: the signal only has the pixels with (x ^ y ^ frameIndex) even, at (x / 2, y).
    Rhi::TexturePtr Denoise(Rhi::Device& device, const Inputs& inputs, DirectX::FXMMATRIX view, DirectX::CXMMATRIX proj,
                            DirectX::XMFLOAT2 jitter, uint32_t frameIndex, float radius, float deltaTime, bool halfRate);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace SE
