#pragma once
#include <array>
#include <functional>
#include <string>
#include <vector>
#include <nlohmann/json_fwd.hpp>

namespace SE {

// Project-wide rendering settings: the `graphics` object of project.json,
// edited in the editor's Project Settings. Every scene loads with them
// (SceneRuntime::ApplyGraphicsSettings); scripts may still change the live
// renderer through fox.graphics until the next scene load. Defaults are what
// the engine renders with when project.json has no `graphics` object.
struct GraphicsSettings
{
    // What is ray-traced, where the GPU can. Custom leaves it to ambientOcclusion.technique, reflections.rayTraced
    // and globalIllumination.enabled; the others set those (ApplyRayTracing). A level may name another one.
    enum class RayTracing { Custom, Off, Low, Medium, High };
    RayTracing rayTracing = RayTracing::Custom;

    struct Shadows
    {
        float distance       = 0.0f; // sun cascade range in metres; 0 = automatic (camera far plane, at most 400 m)
        bool  contactShadows = true;
    };
    Shadows shadows;

    struct ToneMapping
    {
        enum class Operator { Reinhard = 0, ACES = 1 };
        Operator op           = Operator::ACES;
        float    exposure     = 1.0f; // multiplier, or a bias when autoExposure is on
        bool     autoExposure = true;
        float    minEV100     = -5.0f; // auto-exposure adaptation limits
        float    maxEV100     = 20.0f;
        // Compensation curve (EV100, EV) points, ascending, at most 8; empty = engine default.
        std::vector<std::array<float, 2>> exposureCurve;
        float    adaptSpeedUp   = 3.0f;
        float    adaptSpeedDown = 1.5f;
        float    purkinje       = 0.6f;
    };
    ToneMapping toneMapping;

    struct Bloom
    {
        bool  enabled   = true;
        float threshold = 1.0f;
        float intensity = 0.1f;
        float scatter   = 0.7f;
    };
    Bloom bloom;

    struct MotionBlur
    {
        bool  enabled       = false;
        float shutterAngle  = 180.0f;
        float maxBlurPixels = 32.0f;
        int   samples       = 12;
    };
    MotionBlur motionBlur;

    struct AmbientOcclusion
    {
        enum class Technique { SSAO = 0, GTAO = 1, RTAO = 2 }; // RTAO: GTAO where the GPU cannot trace rays
        bool      enabled   = true;
        Technique technique = Technique::GTAO;

        struct SSAO
        {
            float radius = 0.5f;
            float bias   = 0.025f;
            float power  = 2.0f;
        };
        SSAO ssao;

        struct GTAO
        {
            float radius          = 0.75f;
            float falloff         = 0.6f;
            float power           = 1.5f;
            int   slices          = 2;
            int   steps           = 4;
            float thinOccluder    = 0.0f;
            int   temporalFrames  = 24;
            int   denoisePasses   = 1;
            float bounceAlbedo    = 0.4f;
        };
        GTAO gtao;

        struct RTAO
        {
            float radius       = 2.0f;
            float power        = 1.0f;
            int   samples      = 1;
            float bounceAlbedo = 0.4f;
            bool  halfRate     = true; // half the pixels per frame
        };
        RTAO rtao;
    };
    AmbientOcclusion ambientOcclusion;

    // Ray-traced reflections on smooth surfaces, in place of probes and the planar reflector; ignored where
    // the GPU cannot trace rays.
    struct Reflections
    {
        bool  rayTraced    = false;
        float maxRoughness = 0.5f;
        bool  halfRate     = true; // half the pixels per frame
    };
    Reflections reflections;

    // Ray-traced light probes for indirect light; the irradiance maps where the GPU cannot trace rays.
    struct GlobalIllumination
    {
        bool  enabled      = false;
        float probeSpacing = 1.0f; // metres, of the finest grid
    };
    GlobalIllumination globalIllumination;

    struct AntiAliasing
    {
        // The temporal methods are mutually exclusive; FXAA is independent of them.
        enum class Method { Off = 0, FSR = 1, TAA = 2 };
        Method method = Method::FSR;

        struct FSR
        {
            enum class Quality { Quality = 0, Balanced = 1, Performance = 2, Native = 3 };
            Quality quality        = Quality::Native;
            // FSR 4 where the GPU runs it (Vulkan, Radeon RX 7000 and later): steadier and sharper
            // than FSR 3.1, for about four times the GPU time.
            bool    machineLearning = true;
            bool    sharpen        = true;
            float   sharpness      = 0.4f;
            float   velocityFactor = 0.0f;
        };
        FSR fsr;

        struct TAA
        {
            float blendFactor = 0.93f;
            float clampGamma  = 1.25f;
        };
        TAA taa;

        struct FXAA
        {
            bool  enabled          = false;
            float subpixQuality    = 0.75f;
            float edgeThreshold    = 0.166f;
            float edgeThresholdMin = 0.0833f;
        };
        FXAA fxaa;
    };
    AntiAliasing antiAliasing;

    // FidelityFX frame generation (Windows): shows a generated frame between every two rendered ones. Smoother,
    // but input takes longer to show; wants at least 60 rendered frames per second.
    bool frameGeneration = false;
};

// Reads a project.json `graphics` object into `out` (keys left out keep their
// current value). Unknown keys and out-of-range values call `error` with a
// location such as "graphics.bloom.intensity" and a message.
using GraphicsErrorFn = std::function<void(const std::string& where, const std::string& message)>;
void ParseGraphicsSettings(const nlohmann::json& value, const std::string& where,
                           GraphicsSettings& out, const GraphicsErrorFn& error);

// "custom", "off", "low", "medium", "high".
const char* RayTracingName(GraphicsSettings::RayTracing value);
bool ParseRayTracing(const std::string& name, GraphicsSettings::RayTracing& out);
// Low: ambient occlusion. Medium: also reflections, of smooth surfaces only. High: also global illumination.
void ApplyRayTracing(GraphicsSettings& settings, GraphicsSettings::RayTracing value);

// Every setting, in the order the Project Settings window lists them.
nlohmann::ordered_json GraphicsSettingsToJson(const GraphicsSettings& settings);

} // namespace SE
