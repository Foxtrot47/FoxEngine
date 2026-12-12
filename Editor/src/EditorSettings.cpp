#include "EditorSettings.h"
#include "EditorIcons.h"
#include "EditorPropertyGrid.h"

#include "Engine/Scene/SceneRuntime.h"
#include <imgui.h>
#include <algorithm>

namespace Editor {

namespace PG = PropertyGrid;

namespace {

// Level defaults (what a level without the setting loads with).
const SE::SceneDescriptor& LevelDefaults()
{
    static const SE::SceneDescriptor desc;
    return desc;
}

void DrawMaterialsCategory(SE::SceneRuntime& scene)
{
    if (PG::BeginCategory("Materials", { ICON_MD_TEXTURE, "Global Overrides" }))
    {
        const float white[3] = { 1.0f, 1.0f, 1.0f };
        PG::Color("Albedo Tint", scene.matTint, 3, white, false);
        PG::Slider("Roughness Scale", scene.roughnessScale, 1.0f, 0.0f, 2.0f);
        PG::Slider("Metallic Scale", scene.metallic, 1.0f, 0.0f, 1.0f);
    }
    PG::EndCategory();
}

void DrawLightingCategory(SE::SceneRuntime& scene)
{
    if (PG::BeginCategory("Lighting", { ICON_MD_LIGHTBULB_OUTLINE, "Debug View Reflection Probes" }))
    {
        int mode = static_cast<int>(scene.lights.debugLightMode);
        const char* modes[] = { "Normal", "Force Lit", "NdotL", "Roughness" };
        if (PG::Combo("Debug View", mode, 0, modes, IM_ARRAYSIZE(modes)))
            scene.lights.debugLightMode = static_cast<float>(mode);
        PG::Bool("Show Shadow Factor", scene.debugShadow, false);
        if (PG::Button("Reflection Probes", ICON_MD_REFRESH "  Recapture All",
                       "Re-render every level reflection probe."))
            scene.RecaptureReflectionProbes();
    }
    PG::EndCategory();
}

void DrawShadowsCategory(SE::SceneRuntime& scene)
{
    const auto& d = LevelDefaults().shadows;
    if (PG::BeginCategory("Shadows", { ICON_MD_TONALITY, "Cascaded Contact Shadow" }))
    {
        PG::Float("Shadow Distance", scene.ShadowDistance(), d.distance, 1.0f, 0.0f, 20000.0f,
                  "%.0f m", 0, "Range of the sun's cascaded shadows; 0 = camera far plane.");
        PG::Bool("Contact Shadows", scene.contactShadows.enabled, d.contactShadows);
    }
    PG::EndCategory();
}

// The physics floor slab: x/z extents from the level, top at floorY,
// thickness kept.
void RebuildFloor(SE::SceneRuntime& scene)
{
    auto& floor = scene.currentDesc.physics.floor;
    float thickness = floor.max[1] - floor.min[1];
    if (thickness <= 0.0f)
        thickness = 0.5f;
    floor.max[1] = scene.floorY;
    floor.min[1] = scene.floorY - thickness;
    scene.obbFloor = SE::OBB::FromAABB({ floor.min[0], floor.min[1], floor.min[2] },
                                       { floor.max[0], floor.max[1], floor.max[2] });
    scene.physicsWorld.RemoveBody(scene.floorBody);
    scene.floorBody = scene.physicsWorld.AddStaticBox(scene.obbFloor, floor.friction, floor.restitution);
}

void DrawRaycastReadout(SE::SceneRuntime& scene)
{
    if (!scene.rayHitValid)
    {
        PG::Text("Hit", "None");
        return;
    }
    const auto& hit = scene.rayHit;
    using Kind = SE::PhysicsWorld::RaycastHit::Kind;
    const char* what = hit.kind == Kind::Sphere ? "Sphere"
                     : hit.kind == Kind::Box    ? "Box"
                     : hit.kind == Kind::Convex ? "Convex" : "Mesh";
    PG::TextF("Hit", "%s  t = %.2f", what, hit.t);
    PG::TextF("Hit Position", "%.2f, %.2f, %.2f", hit.point.x, hit.point.y, hit.point.z);
    PG::TextF("Hit Normal", "%.2f, %.2f, %.2f", hit.normal.x, hit.normal.y, hit.normal.z);
}

void DrawPhysicsCategory(SE::SceneRuntime& scene)
{
    const auto& d = LevelDefaults().physics;
    if (PG::BeginCategory("Physics", { ICON_MD_DIRECTIONS_RUN, "Gravity Character Spawn" }))
    {
        if (PG::Bool("Gravity", scene.gravityEnabled, d.gravity))
        {
            scene.cc.gravityEnabled = scene.gravityEnabled;
            for (auto& ball : scene.balls)
                ball.body->useGravity = scene.gravityEnabled;
        }
        // Saved from currentDesc as is (SyncDescriptorFromRuntime leaves it);
        // the character controller follows so the spawn is visible right away.
        auto& spawn = scene.currentDesc.physics.characterSpawn;
        if (PG::Vector("Character Spawn", spawn.data(), 3, d.characterSpawn.data(), 0.05f, 0.0f, 0.0f,
                       "%.2f", "Where fox.character starts (feet position)."))
            scene.cc.position = { spawn[0], spawn[1], spawn[2] };
        PG::Bool("Raycast", scene.castRay, false, "Cast a debug ray from the camera each frame.");
        if (scene.castRay)
            DrawRaycastReadout(scene);
    }
    PG::EndCategory();

    if (PG::BeginCategory("Floor", { ICON_MD_CROP_LANDSCAPE, "Physics Ground Collider" }))
    {
        auto& floor = scene.currentDesc.physics.floor;
        const auto& df = d.floor;
        bool changed = PG::Float("Height", scene.floorY, df.max[1], 0.05f, -1000.0f, 1000.0f, "%.2f m",
                                 0, "Top of the floor collider.");
        float minXZ[2] = { floor.min[0], floor.min[2] };
        float maxXZ[2] = { floor.max[0], floor.max[2] };
        const float defMin[2] = { df.min[0], df.min[2] };
        const float defMax[2] = { df.max[0], df.max[2] };
        if (PG::Vector("Min (X, Z)", minXZ, 2, defMin, 0.1f, 0.0f, 0.0f, "%.1f"))
        {
            floor.min[0] = (std::min)(minXZ[0], floor.max[0] - 0.1f);
            floor.min[2] = (std::min)(minXZ[1], floor.max[2] - 0.1f);
            changed = true;
        }
        if (PG::Vector("Max (X, Z)", maxXZ, 2, defMax, 0.1f, 0.0f, 0.0f, "%.1f"))
        {
            floor.max[0] = (std::max)(maxXZ[0], floor.min[0] + 0.1f);
            floor.max[2] = (std::max)(maxXZ[1], floor.min[2] + 0.1f);
            changed = true;
        }
        float thickness = floor.max[1] - floor.min[1];
        if (PG::Float("Thickness", thickness, df.max[1] - df.min[1], 0.01f, 0.01f, 100.0f, "%.2f m"))
        {
            floor.min[1] = floor.max[1] - thickness;
            changed = true;
        }
        changed |= PG::Slider("Friction", floor.friction, df.friction, 0.0f, 2.0f);
        changed |= PG::Slider("Restitution", floor.restitution, df.restitution, 0.0f, 1.0f);
        if (changed)
            RebuildFloor(scene);
    }
    PG::EndCategory();
}

void DrawToneMapCategory(SE::SceneRuntime& scene)
{
    const auto& d = LevelDefaults().toneMapping;
    auto& tm = scene.toneMap;
    if (PG::BeginCategory("Tone Mapping", { ICON_MD_HDR_STRONG, "Exposure Auto Eye Adaptation" }))
    {
        int op = static_cast<int>(tm.op);
        const char* ops[] = { "Reinhard", "ACES" };
        if (PG::Combo("Operator", op, d.op, ops, IM_ARRAYSIZE(ops)))
            tm.op = static_cast<SE::ToneMap::Operator>(op);
        if (PG::Bool("Auto Exposure", tm.autoExposure, d.autoExposure) && tm.autoExposure)
            tm.ResetAutoExposure();
        PG::Slider(tm.autoExposure ? "Exposure Bias" : "Exposure", tm.exposure, d.exposure,
                   0.01f, 10.0f, "%.2f");
        ImGui::BeginDisabled(!tm.autoExposure);
        PG::Slider("Min EV100", tm.minEV100, d.minEV100, -10.0f, 10.0f, "%.1f");
        if (PG::Slider("Max EV100", tm.maxEV100, d.maxEV100, 5.0f, 24.0f, "%.1f") &&
            tm.maxEV100 < tm.minEV100)
            tm.maxEV100 = tm.minEV100;
        PG::Slider("Adapt Bright", tm.adaptSpeedUp, d.adaptSpeedUp, 0.1f, 10.0f, "%.1f");
        PG::Slider("Adapt Dark", tm.adaptSpeedDown, d.adaptSpeedDown, 0.1f, 10.0f, "%.1f");
        if (tm.autoExposure)
        {
            const SE::ToneMap::ExposureStats& stats = tm.GetExposureStats();
            if (stats.valid)
                PG::TextF("Metered", "EV100 %.1f, adapted %.1f, %+.1f EV",
                          stats.meteredEV100, stats.adaptedEV100, stats.compensationEV);
            PG::Text("Compensation Curve", tm.exposureCurve.empty() ? "Engine default"
                                                                    : "Level exposureCurve");
        }
        ImGui::EndDisabled();
        PG::Slider("Purkinje (Low Light)", tm.purkinje, d.purkinje, 0.0f, 1.0f, "%.2f");
    }
    PG::EndCategory();
}

void DrawColorGradingCategory(SE::SceneRuntime& scene)
{
    const auto& d = LevelDefaults().colorGrading;
    auto& tm = scene.toneMap;
    if (PG::BeginCategory("Color Grading", { ICON_MD_GRADIENT, "White Balance Vignette" }))
    {
        PG::Slider("Temperature", tm.temperature, d.temperature, -1.0f, 1.0f, "%.2f");
        PG::Slider("Tint", tm.tint, d.tint, -1.0f, 1.0f, "%.2f");
        PG::Slider("Saturation", tm.saturation, d.saturation, 0.0f, 2.0f, "%.2f");
        PG::Slider("Contrast", tm.contrast, d.contrast, 0.5f, 1.5f, "%.2f");
        PG::Slider("Vignette", tm.vignette, d.vignette, 0.0f, 1.0f, "%.2f");
        PG::Slider("Vignette Feather", tm.vignetteFeather, d.vignetteFeather, 0.05f, 1.0f, "%.2f");
    }
    PG::EndCategory();
}

void DrawBloomCategory(SE::SceneRuntime& scene)
{
    const auto& d = LevelDefaults().bloom;
    auto& bloom = scene.bloom;
    if (PG::BeginCategory("Bloom", { ICON_MD_FLARE, "Glow" }))
    {
        PG::Bool("Enabled", bloom.enabled, d.enabled);
        ImGui::BeginDisabled(!bloom.enabled);
        PG::Slider("Threshold", bloom.threshold, d.threshold, 0.0f, 4.0f, "%.2f");
        PG::Slider("Intensity", bloom.intensity, d.intensity, 0.0f, 0.5f, "%.3f");
        PG::Slider("Scatter", bloom.scatter, d.scatter, 0.0f, 1.0f, "%.2f");
        ImGui::EndDisabled();
    }
    PG::EndCategory();
}

void DrawMotionBlurCategory(SE::SceneRuntime& scene)
{
    const auto& d = LevelDefaults().motionBlur;
    auto& mb = scene.motionBlur;
    if (PG::BeginCategory("Motion Blur", { ICON_MD_SPEED }))
    {
        PG::Bool("Enabled", mb.enabled, d.enabled);
        ImGui::BeginDisabled(!mb.enabled);
        PG::Slider("Shutter Angle", mb.shutterAngle, d.shutterAngle, 1.0f, 360.0f, "%.0f deg");
        PG::Slider("Max Blur", mb.maxBlurPixels, d.maxBlurPixels, 1.0f, 128.0f, "%.0f px");
        PG::SliderInt("Samples", mb.samples, d.samples, 4, 32);
        ImGui::EndDisabled();
    }
    PG::EndCategory();
}

void DrawAoCategory(SE::SceneRuntime& scene)
{
    // Not saved with the level: the class defaults apply.
    static const SE::GTAO d{};
    static const SE::SSAO ds{};
    auto& gtao = scene.gtao;
    auto& ssao = scene.ssao;
    using Technique = SE::SceneRuntime::AOTechnique;
    if (PG::BeginCategory("Ambient Occlusion", { ICON_MD_BLUR_ON, "GTAO / SSAO" }))
    {
        PG::Bool("Enabled", scene.aoEnabled, true);
        ImGui::BeginDisabled(!scene.aoEnabled);
        int technique = static_cast<int>(scene.aoTechnique);
        const char* techniques[] = { "SSAO", "GTAO" };
        if (PG::Combo("Technique", technique, static_cast<int>(Technique::GTAO), techniques,
                      IM_ARRAYSIZE(techniques)))
            scene.aoTechnique = static_cast<Technique>(technique);
        if (scene.aoTechnique == Technique::SSAO)
        {
            PG::Slider("Radius", ssao.radius, ds.radius, 0.01f, 5.0f, "%.2f");
            PG::Slider("Bias", ssao.bias, ds.bias, 0.001f, 0.1f, "%.3f");
            PG::Slider("Power", ssao.power, ds.power, 0.5f, 8.0f, "%.1f");
        }
        else
        {
            PG::Slider("Radius", gtao.radius, d.radius, 0.05f, 5.0f, "%.2f m");
            PG::Slider("Falloff", gtao.falloff, d.falloff, 0.05f, 1.0f, "%.2f");
            PG::Slider("Power", gtao.power, d.power, 0.5f, 4.0f, "%.2f");
            PG::SliderInt("Slices", gtao.slices, d.slices, 1, 4);
            PG::SliderInt("Steps", gtao.steps, d.steps, 2, 8);
            PG::Slider("Thin Occluders", gtao.thinOccluder, d.thinOccluder, 0.0f, 0.7f, "%.2f");
            PG::SliderInt("Temporal Frames", gtao.temporalFrames, d.temporalFrames, 1, 32,
                          "History length of the temporal accumulation (1 = off).");
            PG::SliderInt("Denoise Passes", gtao.denoisePasses, d.denoisePasses, 0, 3);
            PG::Slider("Direct Light AO", gtao.directLightAO, d.directLightAO, 0.0f, 1.0f, "%.2f");
            PG::Slider("Bounce Albedo", gtao.bounceAlbedo, d.bounceAlbedo, 0.0f, 0.95f, "%.2f");
        }
        ImGui::EndDisabled();
    }
    PG::EndCategory();
}

void DrawFogCategory(SE::SceneRuntime& scene)
{
    const auto& d = LevelDefaults().fog;
    auto& fog = scene.volFog;
    if (PG::BeginCategory("Volumetric Fog", { ICON_MD_CLOUD, "Height Noise Scattering" }))
    {
        PG::Bool("Enabled", fog.enabled, d.enabled);
        ImGui::BeginDisabled(!fog.enabled);
        PG::Slider("Density", fog.density, d.density, 0.0f, 0.5f, "%.3f");
        PG::Slider("Anisotropy", fog.anisotropy, d.anisotropy, -0.9f, 0.95f, "%.2f");
        PG::Slider("Sun Scatter", fog.scatterIntensity, d.scatterIntensity, 0.0f, 5.0f, "%.2f");
        PG::SliderInt("Steps", fog.steps, d.steps, 8, 128);
        PG::Slider("Max Distance", fog.maxDistance, d.maxDistance, 5.0f, 300.0f, "%.0f m");
        PG::Color("Fog Tint", fog.ambientColor, 3, d.ambientColor, false);
        PG::Slider("Ambient Fog", fog.ambientIntensity, d.ambientIntensity, 0.0f, 2.0f, "%.3f");
        PG::Slider("Height Falloff", fog.heightFalloff, d.heightFalloff, 0.0f, 1.0f, "%.3f");
        PG::Slider("Height Base", fog.heightBase, d.heightBase, -10.0f, 20.0f, "%.1f m");
        PG::Slider("Noise", fog.noiseStrength, d.noiseStrength, 0.0f, 1.0f, "%.2f");
        PG::Slider("Noise Scale", fog.noiseScale, d.noiseScale, 0.001f, 1.0f, "%.3f");
        PG::Slider("Noise Drift", fog.noiseSpeed, d.noiseSpeed, 0.0f, 2.0f, "%.2f");
        PG::Slider("Near Clear Radius", fog.nearClearDistance, d.nearClearDistance, 0.0f, 1000.0f,
                   "%.1f m");
        PG::Slider("Distance Density", fog.distanceDensity, d.distanceDensity, 0.0f, 8.0f, "%.2f");
        ImGui::EndDisabled();
    }
    PG::EndCategory();
}

// FSR 3.1 and the engine TAA are mutually exclusive temporal AA paths.
void DrawTemporalAACategory(SE::SceneRuntime& scene, uint32_t outWidth, uint32_t outHeight)
{
    if (PG::BeginCategory("Temporal AA / Upscaling", { ICON_MD_ASPECT_RATIO, "FSR TAA Anti Aliasing Sharpening" }))
    {
        int method = scene.fsrEnabled ? 1 : (scene.taa.enabled ? 2 : 0);
        const char* methods[] = { "Off", "FSR 3.1", "Engine TAA" };
        if (PG::Combo("Method", method, 1, methods, IM_ARRAYSIZE(methods)))
        {
            scene.fsrEnabled  = method == 1;
            scene.taa.enabled = method == 2;
            scene.taa.ResetHistory();
        }
        if (scene.fsrEnabled)
        {
            const char* modes[] = { "Quality (1.5x)", "Balanced (1.7x)",
                                    "Performance (2.0x)", "Native AA (1.0x)" };
            PG::Combo("Mode", scene.fsrQuality, 3, modes, IM_ARRAYSIZE(modes));
            PG::Bool("Sharpen", scene.fsrSharpen, true);
            ImGui::BeginDisabled(!scene.fsrSharpen);
            PG::Slider("Sharpness", scene.fsrSharpness, 0.4f, 0.0f, 1.0f, "%.2f");
            ImGui::EndDisabled();
            if (PG::Slider("Velocity Factor", scene.fsrVelocityFactor, 0.0f, 0.0f, 1.0f, "%.2f", 0,
                           "0 keeps thin features stable."))
                scene.fsr.SetVelocityFactor(scene.fsrVelocityFactor);
            PG::TextF("Resolution", "%ux%u -> %ux%u", scene.fsr.RenderWidth(),
                      scene.fsr.RenderHeight(), outWidth, outHeight);
        }
        else if (scene.taa.enabled)
        {
            static const SE::TAA d;
            PG::Slider("History Blend", scene.taa.blendFactor, d.blendFactor, 0.5f, 0.98f, "%.2f");
            PG::Slider("Clamp Width", scene.taa.clampGamma, d.clampGamma, 0.5f, 2.5f, "%.2f");
            if (PG::Button("History", ICON_MD_REPLAY "  Reset History"))
                scene.taa.ResetHistory();
        }
    }
    PG::EndCategory();
}

void DrawFxaaCategory(SE::SceneRuntime& scene)
{
    static const SE::FXAA d;
    auto& fxaa = scene.fxaa;
    if (PG::BeginCategory("FXAA", { ICON_MD_BLUR_ON, "Anti Aliasing" }))
    {
        // The runtime starts with FXAA off (temporal AA is the default path).
        PG::Bool("Enabled", fxaa.enabled, false);
        ImGui::BeginDisabled(!fxaa.enabled);
        PG::Slider("Subpixel Quality", fxaa.subpixQuality, d.subpixQuality, 0.0f, 1.0f, "%.2f");
        PG::Slider("Edge Threshold", fxaa.edgeThreshold, d.edgeThreshold, 0.063f, 0.333f, "%.3f");
        PG::Slider("Edge Threshold Min", fxaa.edgeThresholdMin, d.edgeThresholdMin, 0.0f, 0.1f, "%.4f");
        ImGui::EndDisabled();
    }
    PG::EndCategory();
}

} // namespace

void DrawWorldProps(SE::SceneRuntime& scene, uint32_t outWidth, uint32_t outHeight)
{
    DrawPhysicsCategory(scene);
    DrawLightingCategory(scene);
    DrawShadowsCategory(scene);
    DrawMaterialsCategory(scene);
    DrawToneMapCategory(scene);
    DrawColorGradingCategory(scene);
    DrawBloomCategory(scene);
    DrawMotionBlurCategory(scene);
    DrawAoCategory(scene);
    DrawFogCategory(scene);
    DrawTemporalAACategory(scene, outWidth, outHeight);
    DrawFxaaCategory(scene);
}

} // namespace Editor
