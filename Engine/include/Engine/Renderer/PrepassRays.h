#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include <string>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/Denoiser.h"
#include "Engine/Renderer/RayScene.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Rays from every surface the prepass left visible, and the denoiser behind them. The shader includes
// DenoiserInput.hlsli and writes u0 view z, u1 packed normal and roughness, u2 the signal.
class PrepassRays
{
public:
    struct Frame
    {
        RenderTarget& scene;    // its depth
        RenderTarget& normal;
        RenderTarget& velocity; // uv-space, current - previous, without jitter
        const RayScene& rays;   // built this frame
        DirectX::XMMATRIX view, proj, projNoJitter;
        uint32_t frameIndex;    // advances by one per rendered frame, a gap drops the history
        float    deltaTime;     // seconds, above 0
    };
    struct Settings
    {
        uint32_t samples = 1;
        DirectX::XMFLOAT4 params = {}; // for the shader
        float    radius = 1.0f;        // Denoiser::Denoise
        bool     denoise = true;
        bool     halfRate = false;     // every other pixel per frame; the denoiser fills the rest
    };

    // False without ray tracing or a denoiser, or when something fails (logged).
    bool Init(Rhi::Device& device, const Rhi::ShaderDesc& shader, Denoiser::Signal signal, const std::string& name);
    void Resize(uint32_t width, uint32_t height);
    // The textures take about 30 (occlusion) or 70 (reflections) bytes per pixel, so they are made by the first
    // Trace and should go when the effect is off.
    void Release();
    void ResetHistory() { m_denoiser.ResetHistory(); }

    // The signal in State::ShaderRead; null when something failed (logged). `bindings`: what the shader reads besides
    // t0, t1, b0 and the ray scene.
    Rhi::TexturePtr Trace(Rhi::Device& device, const Frame& frame, const Settings& settings, Rhi::Bindings bindings = {});

    const Rhi::TexturePtr& ViewZ() const { return m_viewZ; } // of the last Trace, in State::ShaderRead
    const Rhi::BufferSlice& Constants() const { return m_constants; }
    void Dispatch(Rhi::CommandList& commands) const; // a group for every 8x8 pixels

private:
    bool CreateTextures(Rhi::Device& device);

    struct alignas(16) ConstantData
    {
        DirectX::XMFLOAT4X4 invView;
        DirectX::XMFLOAT4   ndcToView;
        float    width, height, projC, projD;
        float    skyZ, pixelSpread;
        uint32_t samples, noiseIndex;
        DirectX::XMFLOAT4   params;
        uint32_t halfRate, pad[3];
    };

    std::string      m_name, m_traceScope, m_denoiseScope;
    Denoiser::Signal m_signal = Denoiser::Signal::Occlusion;
    uint32_t         m_width = 0, m_height = 0;
    Rhi::PipelinePtr m_trace;
    Rhi::TexturePtr  m_viewZ, m_normal, m_raw;
    Rhi::BufferSlice m_constants; // this frame's
    Denoiser         m_denoiser;
};

} // namespace SE
