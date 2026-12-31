#pragma once
#include <array>
#include <cstdint>
#include <vector>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

class ToneMap
{
public:
    enum class Operator { Reinhard = 0, ACES = 1 };

    bool Init(Rhi::Device& device);

    // Scene radiance unit -> luminance (cd/m2): the engine's light convention is sun
    // intensity 2.6 = 100,000 lux (vehicle.json headlights, imported tracks). Auto-exposure
    // and the Purkinje shift work in absolute EV100 through it.
    static constexpr float k_nitsPerUnit = 100000.0f / 2.6f;
    static constexpr uint32_t k_maxCurvePoints = 8;
    using CurvePoint = std::array<float, 2>; // (EV100, compensation EV)
    // Used when exposureCurve is empty: based on 0.75 x Krawczyk et al. 2005's key
    // value over scene luminance, relative to full daylight, darkened below EV100 6:
    // -0.15 under overcast, -0.4 on a night street (EV100 8), -1.9 at EV100 3, -4.0
    // under full moonlight (EV100 -3).
    static const std::vector<CurvePoint>& DefaultExposureCurve();

    // Pre-exposure: the scene renders into its HDR targets already multiplied by
    // this frame's pre-exposure P (the latest read-back exposure, or the manual
    // exposure), so night radiance stays in normal half-float range. Call once per
    // frame before rendering; MeterExposure and Apply divide P back out.
    float BeginFrame();
    static constexpr float k_initialPreExposure = 1.0f; // until the first exposure is read back

    // Self-lit content (emissive materials, sky discs, stars, unlit particles):
    // multiplier from true radiance to the pre-exposed HDR target. weight 1 is
    // physical (P); below 1, where the exposure exceeds k_selfLitRefEV100's, the
    // extra exposure is applied only as (P / ref)^weight, so lamps keep a sane
    // on-screen brightness at night instead of blooming over the frame.
    static constexpr float k_selfLitRefEV100 = 12.0f;
    static constexpr float k_defaultEmissiveExposureWeight = 0.1f;
    static float SelfLitScale(float preExposure, float weight);
    // Exposure that maps EV100 k_selfLitRefEV100 to mid grey.
    static float SelfLitRefExposure();

    // Meters the HDR scene into the auto-exposure state; call once per frame with
    // the image before bloom (so glow does not feed exposure). No-op when
    // autoExposure is off. The depth of `depth` lets it down-weight near-camera geometry
    // (a cockpit's own dashboard); null when no matching depth is available.
    void MeterExposure(Rhi::Device& device, RenderTarget& hdr, float deltaTime,
                       RenderTarget* depth = nullptr, float cameraNear = 0.1f, float cameraFar = 1000.0f);

    // Tone maps the HDR scene into `target` (display format, State::RenderTarget), with the
    // exposure from the latest MeterExposure when autoExposure is on.
    void Apply(Rhi::Device& device, RenderTarget& hdr, const Rhi::TextureView& target);

    // Forgets the exposure so far, as after a scene change: the next frame meters anew.
    void ResetAutoExposure();
    // Restart the output dither sequence (frame captures).
    void ResetFrameIndex() { m_frameIndex = 0; }

    // Wait for each frame's exposure readback, so the pre-exposure trails by exactly
    // one frame instead of by however far the GPU is behind (frame captures).
    bool     waitForReadback = false;

    // Latest finished auto-exposure readback (a few frames old); valid is false
    // while auto-exposure is off or before the first readback.
    struct ExposureStats
    {
        bool  valid = false;
        float meteredEV100 = 0.0f;   // this frame's percentile-band average
        float adaptedEV100 = 0.0f;   // the eye's adapted level (clamped, smoothed)
        float compensationEV = 0.0f; // from the compensation curve
        float exposure = 1.0f;       // multiplier applied to scene radiance
    };
    const ExposureStats& GetExposureStats() const { return m_stats; }

    float    exposure       = 1.0f;  // linear multiplier (or bias when autoExposure is on)
    Operator op             = Operator::ACES;
    bool     autoExposure   = true;  // GPU histogram eye adaptation
    // Adaptation limits on the metered scene luminance: the eye adapts fully down to
    // a moonlit night (EV100 about -4 with the moon low); darker scenes go darker.
    float    minEV100       = -5.0f;
    float    maxEV100       = 20.0f;
    // Compensation curve over the adapted EV100: ascending EV, at most
    // k_maxCurvePoints; empty = DefaultExposureCurve().
    std::vector<CurvePoint> exposureCurve;
    float    adaptSpeedUp   = 3.0f;  // dark -> bright
    float    adaptSpeedDown = 1.5f;  // bright -> dark
    float    purkinje       = 0.6f;  // 0..1 mesopic/scotopic cool shift in dark regions

    // Color grading
    float temperature     = 0.0f; // -1 cool .. +1 warm
    float tint            = 0.0f; // -1 magenta .. +1 green
    float saturation      = 1.0f;
    float contrast        = 1.0f;
    float vignette        = 0.0f;
    float vignetteFeather = 0.5f;

private:
    struct CBData
    {
        float exposure;
        int   op;
        int   autoExposureEnabled;
        float saturation;
        float whiteBalance[3]; // luminance-preserving RGB gains
        float contrast;
        float vignette;
        float vignetteFeather;
        float purkinjeStrength;
        float nitsPerUnit;
        float invPreExposure;
        uint32_t frameIndex;  // animates the output dither
        float ditherLsb;      // one code of the 8-bit output
        float _pad;
    };
    static_assert(sizeof(CBData) == 64, "ToneMap::CBData must match ToneMap.hlsl");

    struct AutoExposureCBData
    {
        uint32_t width;
        uint32_t height;
        float    minHistEV;
        float    invHistRange;

        float    histRange;
        float    minEV100;
        float    maxEV100;
        float    biasEV;

        float    adaptSpeedUp;
        float    adaptSpeedDown;
        float    deltaTime;
        uint32_t resetHistory;

        float    nitsPerUnit;
        float    depthNearZ;
        float    depthFarZ;
        uint32_t curveCount;

        uint32_t depthWidth;  // 0 when no depth buffer is available
        uint32_t depthHeight;
        float    invPreExposure; // the histogram meters HDR / pre-exposure
        float    _pad;

        float    curve[k_maxCurvePoints * 2]; // (EV100, compensation) pairs
    };
    static_assert(sizeof(AutoExposureCBData) == 144, "AutoExposureCBData must match AutoExposure.hlsl");

    // Reads the newest finished exposure readback into m_stats.
    void PollExposureStats();

    Rhi::PipelinePtr m_toneMap;
    Rhi::PipelinePtr m_histogram;
    Rhi::PipelinePtr m_adapt;
    Rhi::SamplerPtr  m_pointSampler;
    Rhi::BufferPtr   m_histogramBuffer; // in State::Storage between frames
    Rhi::BufferPtr   m_exposureBuffer;  // in m_exposureState
    Rhi::State       m_exposureState = Rhi::State::Storage;
    bool             m_exposureHistoryValid = false;
    float            m_preExposure = k_initialPreExposure;
    uint32_t         m_frameIndex = 0;

    // Copies of the exposure on their way back, oldest first. When all are waiting for the
    // GPU, the oldest is given up.
    std::array<Rhi::ReadbackPtr, 4> m_readbacks;
    ExposureStats                   m_stats;
};

} // namespace SE
