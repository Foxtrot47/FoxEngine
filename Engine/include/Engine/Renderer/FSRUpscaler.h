#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include <memory>
#include "Engine/RHI/Rhi.h"

namespace SE {

// FSR upscaler: 3.1 on D3D11 (community backend), AMD's FidelityFX API on Vulkan. Consumes the render-resolution
// HDR scene, depth, and velocity buffers and produces a display-resolution
// HDR image. Owns the FFX backend interface and the shared intermediate
// textures the 3.1 API requires the app to allocate.
class FSRUpscaler
{
public:
    FSRUpscaler();
    ~FSRUpscaler();

    bool Init(Rhi::Device& device, uint32_t renderWidth, uint32_t renderHeight,
              uint32_t displayWidth, uint32_t displayHeight, bool machineLearning);
    void Shutdown();
    bool IsInitialized() const { return m_impl != nullptr; }

    uint32_t RenderWidth() const  { return m_renderWidth; }
    uint32_t RenderHeight() const { return m_renderHeight; }
    bool MachineLearning() const { return m_machineLearning; } // as asked for in Init

    // Sub-pixel jitter for the current frame in NDC units (add to the
    // projection matrix as a translation). Call once per frame.
    DirectX::XMFLOAT2 NextJitter();

    struct DispatchParams
    {
        Rhi::Texture* color         = nullptr; // render res, HDR
        Rhi::Texture* depth         = nullptr; // render res
        Rhi::Texture* motionVectors = nullptr; // render res, R16G16_FLOAT, UV delta (curr - prev)
        Rhi::Texture* output        = nullptr; // display res, HDR, UAV
        float frameTimeSeconds = 0.0f;
        float cameraNear       = 0.1f;
        float cameraFar        = 1000.0f;
        float cameraFovY       = 1.0f;   // radians
        bool  sharpen          = true;
        float sharpness        = 0.4f;
        float preExposure      = 1.0f;   // the color input is pre-exposed by this (ToneMap::BeginFrame)
    };

    // Inputs in State::ShaderRead, the output in State::Storage. Outside render passes; the
    // pipeline and bindings must then be set again.
    void Dispatch(Rhi::CommandList& commands, const DispatchParams& params);

    // Discard accumulated history (scene load, teleport, toggle).
    void ResetHistory() { m_reset = true; }
    // Restart the jitter sequence (frame captures).
    void ResetJitter() { m_jitterIndex = 0; }

    // 0.0 improves temporal stability of thin/bright features at the cost of
    // slightly more ghosting in motion; 1.0 is the FSR default.
    void SetVelocityFactor(float factor);

    struct Impl; // the FidelityFX context (Renderer/FSRBackend.h)

private:
    std::unique_ptr<Impl> m_impl;

    uint32_t m_renderWidth   = 0;
    uint32_t m_renderHeight  = 0;
    uint32_t m_displayWidth  = 0;
    uint32_t m_displayHeight = 0;
    bool     m_machineLearning = true;
    int32_t  m_jitterIndex   = 0;
    DirectX::XMFLOAT2 m_jitterPixels = { 0.0f, 0.0f };
    bool     m_reset = true;
};

} // namespace SE
