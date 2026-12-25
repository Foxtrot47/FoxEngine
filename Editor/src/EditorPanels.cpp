#include "EditorPanels.h"
#include "EditorIcons.h"
#include "EditorPropertyGrid.h"

#include "Engine/Scene/MeshMaterialUtil.h"
#include "Engine/Scene/SceneRuntime.h"
#include "Engine/Scene/SceneLoader.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Renderer/ReflectionProbes.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>

using namespace DirectX;

namespace Editor {

namespace PG = PropertyGrid;

namespace {

std::string GetFilename(const std::string& path)
{
    auto pos = path.find_last_of("\\/");
    return (pos != std::string::npos) ? path.substr(pos + 1) : path;
}

// Spot light rotation as (pitch, yaw) of its direction, the convention of
// XMMatrixRotationRollPitchYaw applied to +Z (the gizmo uses the same).
void DirectionToPitchYaw(const XMFLOAT3& d, float& pitch, float& yaw)
{
    const float horizontal = std::sqrt(d.x * d.x + d.z * d.z);
    yaw   = XMConvertToDegrees(std::atan2(d.x, d.z));
    pitch = XMConvertToDegrees(std::atan2(-d.y, horizontal));
}

XMFLOAT3 PitchYawToDirection(float pitchDeg, float yawDeg)
{
    const float p = XMConvertToRadians(pitchDeg);
    const float y = XMConvertToRadians(yawDeg);
    return { std::cos(p) * std::sin(y), -std::sin(p), std::cos(p) * std::cos(y) };
}

// The displayed rotation of the edited spot light. Keeps the typed values
// while the direction still matches them, so yaw survives a straight-down
// beam (where the direction alone loses it) and drags do not drift.
struct SpotRotationCache
{
    int      index = -1;
    XMFLOAT3 direction = {};
    float    pitchYaw[2] = {};
};
SpotRotationCache s_spotRotation;

bool SameDirection(const XMFLOAT3& a, const XMFLOAT3& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

void SpotPitchYaw(int index, const XMFLOAT3& direction, float out[2])
{
    if (s_spotRotation.index != index || !SameDirection(s_spotRotation.direction, direction))
    {
        s_spotRotation.index = index;
        s_spotRotation.direction = direction;
        DirectionToPitchYaw(direction, s_spotRotation.pitchYaw[0], s_spotRotation.pitchYaw[1]);
    }
    out[0] = s_spotRotation.pitchYaw[0];
    out[1] = s_spotRotation.pitchYaw[1];
}

bool NearlyEqual(const XMFLOAT3& a, const XMFLOAT3& b)
{
    constexpr float k_eps = 1e-5f;
    return std::fabs(a.x - b.x) < k_eps && std::fabs(a.y - b.y) < k_eps && std::fabs(a.z - b.z) < k_eps;
}

} // namespace

bool BeginScenePanel(const char* name, SE::SceneRuntime& scene)
{
    ImGui::Begin(name);
    if (scene.HasScene())
        return true;
    ImGui::TextDisabled("No scene loaded");
    ImGui::End();
    return false;
}

void DrawSunProps(SE::SceneRuntime& scene)
{
    static const SE::SceneDescriptor desc; // level defaults
    auto& lights = scene.lights;

    if (PG::BeginCategory("Light", { ICON_MD_WB_SUNNY, "Sun Directional" }))
    {
        PG::Slider("Elevation", lights.elevDeg, desc.sun.elevation, -90.0f, 90.0f, "%.1f deg");
        PG::Slider("Azimuth", lights.azimDeg, desc.sun.azimuth, -180.0f, 180.0f, "%.1f deg");
        PG::Slider("Intensity", lights.lightIntensity, desc.sun.intensity, 0.0f, 10.0f, "%.2f");
        PG::Color("Light Color", lights.lightColor, 3, desc.sun.color.data(), false);
    }
    PG::EndCategory();

    if (PG::BeginCategory("Sky", { ICON_MD_CLOUD, "Skybox Atmosphere" }))
    {
        int skyModeIdx = static_cast<int>(scene.skyMode);
        const char* skyModes[] = { "Panorama", "Procedural" };
        if (PG::Combo("Sky Mode", skyModeIdx, static_cast<int>(desc.skyMode), skyModes,
                      IM_ARRAYSIZE(skyModes)))
            scene.skyMode = static_cast<SE::SceneDescriptor::SkyMode>(skyModeIdx);
        if (scene.skyMode == SE::SceneDescriptor::SkyMode::Procedural)
            PG::Slider("Turbidity", scene.skyTurbidity, desc.skyTurbidity, 0.2f, 5.0f, "%.2f",
                       0, "Aerosol amount of the procedural sky.");
        PG::Slider("Sky Intensity", scene.skybox.intensity, desc.skyIntensity, 0.0f, 5.0f, "%.3f",
                   ImGuiSliderFlags_Logarithmic);
        if (scene.skyMode == SE::SceneDescriptor::SkyMode::Panorama)
            PG::Slider("Sky Rotation", scene.skybox.rotationDegrees, desc.skyRotation,
                       -180.0f, 180.0f, "%.1f deg");
    }
    PG::EndCategory();

    if (PG::BeginCategory("Environment", { ICON_MD_PUBLIC, "IBL Ambient Image Based Lighting" }))
    {
        PG::Slider("IBL Intensity", lights.iblIntensity, desc.iblIntensity, 0.0f, 5.0f, "%.2f");
        PG::Slider("Diffuse IBL Saturation", lights.diffuseIBLSaturation,
                   desc.diffuseIBLSaturation, 0.0f, 1.0f, "%.2f", 0,
                   "Colour transfer from the panorama into the diffuse ambient.");
        int preset = scene.levelRayTracing ? static_cast<int>(*scene.levelRayTracing) + 1 : 0;
        const char* presets[] = { "Project's", "Custom", "Off", "Low", "Medium", "High" };
        if (PG::Combo("Ray Tracing", preset, 0, presets, IM_ARRAYSIZE(presets), "This level's preset, in place of the project's."))
        {
            scene.levelRayTracing.reset();
            if (preset > 0)
                scene.levelRayTracing = static_cast<SE::GraphicsSettings::RayTracing>(preset - 1);
            scene.SetRayTracing(scene.levelRayTracing.value_or(scene.graphics.rayTracing));
        }
    }
    PG::EndCategory();

    if (PG::BeginCategory("Shadows", { ICON_MD_TONALITY }))
        PG::Slider("Point Shadow Bias", scene.pointShadowBias, 0.015f, 0.001f, 0.1f, "%.4f", 0,
                   "Depth bias of every point light shadow.");
    PG::EndCategory();
}

void DrawSpotLightProps(SE::SceneRuntime& scene, int index)
{
    if (index < 0 || index >= static_cast<int>(scene.spotLights.size()))
        return;
    auto& spot = scene.spotLights[index];
    static const SE::SceneDescriptor::SpotLightDesc def;

    if (PG::BeginCategory("Transform", { ICON_MD_OPEN_WITH }))
    {
        PG::Vector("Position", &spot.position.x, 3, def.position.data(), 0.05f);
        if (PG::BeginRow("Rotation", "Pitch (X) and yaw (Y) of the beam direction, degrees."))
        {
            float pitchYaw[2];
            SpotPitchYaw(index, spot.direction, pitchYaw);
            bool changed = PG::VectorInput("##rot", pitchYaw, 2, 0.5f, 0.0f, 0.0f, "%.1f");
            const XMFLOAT3 defaultDir = { def.direction[0], def.direction[1], def.direction[2] };
            if (PG::ResetButton(!NearlyEqual(spot.direction, defaultDir)))
            {
                DirectionToPitchYaw(defaultDir, pitchYaw[0], pitchYaw[1]);
                changed = true;
            }
            if (changed)
            {
                spot.direction = PitchYawToDirection(pitchYaw[0], pitchYaw[1]);
                s_spotRotation = { index, spot.direction, { pitchYaw[0], pitchYaw[1] } };
            }
            PG::EndRow();
        }
        if (PG::EditButton("Aim", ICON_MD_VIDEOCAM "  Aim From Camera",
                           "Move the light to the camera and point it along the view."))
        {
            const XMVECTOR eye = XMLoadFloat3(&scene.camera->eye);
            const XMVECTOR target = XMLoadFloat3(&scene.camera->target);
            spot.position = scene.camera->eye;
            XMStoreFloat3(&spot.direction, XMVector3Normalize(XMVectorSubtract(target, eye)));
        }
    }
    PG::EndCategory();

    if (PG::BeginCategory("Light", { ICON_MD_HIGHLIGHT, "Spot Cone" }))
    {
        PG::Bool("Enabled", spot.enabled, def.enabled);
        PG::Color("Light Color", &spot.color.x, 3, def.color.data(), true);
        PG::Slider("Intensity", spot.intensity, def.intensity, 0.01f, 1000.0f, "%.2f",
                   ImGuiSliderFlags_Logarithmic, "Irradiance at 1 m on the axis (inverse-square falloff).");
        PG::Slider("Attenuation Radius", spot.range, def.range, 1.0f, 200.0f, "%.1f m");
        PG::Slider("Inner Cone Angle", spot.innerAngle, def.innerAngle, 1.0f,
                   (std::max)(1.5f, spot.outerAngle - 0.5f), "%.1f deg");
        PG::Slider("Outer Cone Angle", spot.outerAngle, def.outerAngle,
                   (std::min)(88.5f, spot.innerAngle + 0.5f), 89.0f, "%.1f deg");
        PG::Slider("Volumetric Intensity", spot.volumetricIntensity, def.volumetricIntensity,
                   0.0f, 10.0f, "%.2f", 0, "Strength of the light's shafts in volumetric fog.");
    }
    PG::EndCategory();

    if (PG::BeginCategory("Shadows", { ICON_MD_TONALITY }))
        PG::Slider("Shadow Bias", spot.shadowBias, def.shadowBias, 0.0001f, 0.01f, "%.4f");
    PG::EndCategory();
}

void DrawPointLightProps(SE::SceneRuntime& scene, int index)
{
    if (index < 0 || index >= scene.lights.numLights)
        return;
    auto& light = scene.lights.lights[index];
    static const SE::SceneDescriptor::PointLightDesc def;

    if (PG::BeginCategory("Transform", { ICON_MD_OPEN_WITH }))
        PG::Vector("Position", &light.position.x, 3, def.position.data(), 0.05f);
    PG::EndCategory();

    SE::SceneDescriptor::PointLightDesc* source =
        index < static_cast<int>(scene.pointLightDescs.size()) ? &scene.pointLightDescs[index] : nullptr;
    if (PG::BeginCategory("Light", { ICON_MD_LIGHTBULB_OUTLINE, "Point" }))
    {
        // Scene-driven lights edit the base colour; the per-frame flicker
        // factor is applied on top of it.
        float* color = source ? source->color.data() : &light.color.x;
        PG::Color("Light Color", color, 3, def.color.data(), true);
        PG::Slider("Attenuation Radius", light.radius, def.radius, 0.5f, 500.0f, "%.1f m");
        if (source)
        {
            PG::Bool("Flicker", source->flicker, def.flicker);
            ImGui::BeginDisabled(!source->flicker);
            PG::Slider("Flicker Amplitude", source->flickerAmplitude, def.flickerAmplitude, 0.0f, 1.0f);
            PG::Slider("Flicker Frequency", source->flickerFrequency, def.flickerFrequency, 0.5f, 20.0f,
                       "%.1f Hz");
            ImGui::EndDisabled();
        }
    }
    PG::EndCategory();

    if (PG::BeginCategory("Shadows", { ICON_MD_TONALITY }))
        PG::Bool("Cast Shadows", scene.lightCastsShadow[index], def.castShadow,
                 "Six shadow tiles in the local shadow atlas.");
    PG::EndCategory();
}

namespace {

void LoadPresetIntoEmitter(SE::SceneRuntime& scene, int i, SE::ParticleSystem& ps,
                           const std::string& presetPath, SE::AssetManager& assets,
                           SE::Rhi::Device& device)
{
    SE::SceneDescriptor::ParticleEmitterDesc preset;
    if (!SE::SceneLoader::LoadParticlePreset(presetPath, preset))
        return;
    int oldMax = ps.config.maxParticles;
    SE::SceneRuntime::ApplyParticleDescToSystem(preset, ps);
    scene.particleEmitterDescs[i] = preset;
    if (!preset.texture.empty())
    {
        ps.SetTexture(SE::LoadTextureNow(assets, device, preset.texture));
    }
    if (oldMax != ps.config.maxParticles)
        ps.Init(device);
}

void DrawEmitterPreset(SE::SceneRuntime& scene, int i, SE::ParticleSystem& ps,
                       SE::AssetManager& assets, SE::Rhi::Device& device)
{
    if (!PG::BeginCategory("Preset", { ICON_MD_DESCRIPTION, "Assets/Particles/Presets" }))
    {
        PG::EndCategory();
        return;
    }
    const bool hasSlot = i < static_cast<int>(scene.selectedParticlePreset.size());
    if (scene.particlePresetFiles.empty())
    {
        PG::Text("Preset File", "No presets in Assets/Particles/Presets");
    }
    else if (hasSlot && PG::BeginRow("Preset File"))
    {
        int& selected = scene.selectedParticlePreset[i];
        const bool valid = selected >= 0 && selected < static_cast<int>(scene.particlePresetFiles.size());
        const std::string preview = valid ? GetFilename(scene.particlePresetFiles[selected])
                                          : std::string("Select preset...");
        ImGui::SetNextItemWidth(PG::ValueWidth());
        if (ImGui::BeginCombo("##preset", preview.c_str()))
        {
            for (int p = 0; p < static_cast<int>(scene.particlePresetFiles.size()); ++p)
            {
                const bool isSelected = p == selected;
                if (ImGui::Selectable(GetFilename(scene.particlePresetFiles[p]).c_str(), isSelected))
                    selected = p;
                if (isSelected)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        PG::EndRow();
    }
    const int selected = hasSlot ? scene.selectedParticlePreset[i] : -1;
    if (selected >= 0 && selected < static_cast<int>(scene.particlePresetFiles.size()))
    {
        if (PG::EditButton("Load", ICON_MD_FOLDER_OPEN "  Load Preset", "Replace every emitter setting with the preset."))
            LoadPresetIntoEmitter(scene, i, ps, scene.particlePresetFiles[selected], assets, device);
    }
    if (PG::Button("Rescan", ICON_MD_REFRESH "  Rescan Presets"))
        scene.RefreshParticlePresets();
    PG::EndCategory();
}

void DrawEmitterConfig(SE::SceneRuntime& scene, int index, SE::ParticleSystem& ps)
{
    auto& c = ps.config;
    static const SE::ParticleEmitterConfig d;

    if (PG::BeginCategory("Transform", { ICON_MD_OPEN_WITH }))
        PG::Vector("Position", &c.position.x, 3, &d.position.x, 0.05f);
    PG::EndCategory();

    if (PG::BeginCategory("Emission", { ICON_MD_GRAIN, "Emitter Particles" }))
    {
        PG::Bool("Enabled", ps.enabled, true);
        const char* modes[] = { "Continuous", "Single" };
        PG::Combo("Emit Mode", c.emitMode, d.emitMode, modes, IM_ARRAYSIZE(modes),
                  "Single emits only on demand (bursts).");
        if (c.emitMode == 0)
            PG::Slider("Emit Rate", c.emitRate, d.emitRate, 1.0f, 500.0f, "%.1f /s");
        else if (PG::Button("Burst", ICON_MD_FLARE "  Press to Fire", "Emit a burst of 8 particles."))
            ps.Burst(8);
        PG::TextF("Max Particles", "%d", c.maxParticles);
    }
    PG::EndCategory();

    if (PG::BeginCategory("Spawn", { ICON_MD_ALL_OUT, "Shape" }))
    {
        const char* shapes[] = { "Sphere", "Box" };
        PG::Combo("Spawn Shape", c.spawnShape, d.spawnShape, shapes, IM_ARRAYSIZE(shapes));
        if (c.spawnShape == 1)
            PG::Vector("Box Extents", &c.spawnBoxExtents.x, 3, &d.spawnBoxExtents.x, 0.05f, 0.0f, 50.0f);
        else
            PG::Slider("Spawn Radius", c.spawnRadius, d.spawnRadius, 0.0f, 5.0f);
    }
    PG::EndCategory();

    if (PG::BeginCategory("Lifetime & Size", { ICON_MD_TIMELINE }))
    {
        PG::Slider("Lifetime Min", c.lifetimeMin, d.lifetimeMin, 0.1f, 10.0f, "%.2f s");
        PG::Slider("Lifetime Max", c.lifetimeMax, d.lifetimeMax, 0.1f, 10.0f, "%.2f s");
        PG::Slider("Size Start", c.sizeStart, d.sizeStart, 0.01f, 2.0f);
        PG::Slider("Size End", c.sizeEnd, d.sizeEnd, 0.0f, 2.0f);
        PG::Slider("Aspect Ratio", c.aspectRatio, d.aspectRatio, 0.5f, 4.0f, "%.2f", 0,
                   "Billboard width / height.");
    }
    PG::EndCategory();

    if (PG::BeginCategory("Motion", { ICON_MD_SPEED, "Velocity Physics" }))
    {
        PG::Vector("Velocity Min", &c.velocityMin.x, 3, &d.velocityMin.x, 0.05f, -20.0f, 20.0f);
        PG::Vector("Velocity Max", &c.velocityMax.x, 3, &d.velocityMax.x, 0.05f, -20.0f, 20.0f);
        PG::Vector("Gravity", &c.gravity.x, 3, &d.gravity.x, 0.05f, -20.0f, 20.0f);
        PG::Slider("Drag", c.drag, d.drag, 0.0f, 5.0f);
    }
    PG::EndCategory();

    if (PG::BeginCategory("Color", { ICON_MD_GRADIENT }))
    {
        PG::Color("Color Start", &c.colorStart.x, 4, &d.colorStart.x, true,
                  "Linear HDR; above 1 blooms.");
        PG::Color("Color End", &c.colorEnd.x, 4, &d.colorEnd.x, true);
    }
    PG::EndCategory();

    if (PG::BeginCategory("Flipbook", { ICON_MD_VIEW_MODULE, "Atlas Texture" }))
    {
        if (index < static_cast<int>(scene.particleEmitterDescs.size()))
            PG::Path("Texture", scene.particleEmitterDescs[index].texture);
        PG::Int("Columns", c.atlasColumns, d.atlasColumns, 0.1f, 1, 64);
        PG::Int("Rows", c.atlasRows, d.atlasRows, 0.1f, 1, 64);
        PG::Int("Frames", c.atlasFrameCount, d.atlasFrameCount, 0.1f, 0, 4096,
                "0 = columns x rows.");
        PG::Slider("Speed", c.atlasSpeed, d.atlasSpeed, 0.1f, 5.0f);
        PG::Slider("Texture Rotation", c.textureRotationDegrees, d.textureRotationDegrees,
                   -180.0f, 180.0f, "%.1f deg");
    }
    PG::EndCategory();

    if (PG::BeginCategory("Render", { ICON_MD_BRIGHTNESS_7, "Rendering Blend Shader" }))
    {
        const char* blendModes[] = { "Additive", "Alpha Blend" };
        PG::Combo("Blend Mode", c.blendMode, d.blendMode, blendModes, IM_ARRAYSIZE(blendModes));
        const char* shaderModes[] = { "Textured", "Ember" };
        PG::Combo("Shader Mode", c.shaderMode, d.shaderMode, shaderModes, IM_ARRAYSIZE(shaderModes));
        PG::Slider("Rotation", c.rotationDegrees, d.rotationDegrees, -180.0f, 180.0f, "%.1f deg");
        PG::Bool("Random Rotation", c.randomRotation, d.randomRotation);
        PG::Slider("Soft Distance", c.softDistance, d.softDistance, 0.0f, 3.0f, "%.2f", 0,
                   "Depth fade near geometry.");
        PG::Slider("Tracer Stretch", c.tracerStretch, d.tracerStretch, 0.0f, 0.25f, "%.3f", 0,
                   "Velocity-aligned stretch (0 = off).");
        PG::Slider("Lighting Influence", c.lightingInfluence, d.lightingInfluence, 0.0f, 1.0f);
    }
    PG::EndCategory();
}

} // namespace

void DrawEmitterProps(SE::SceneRuntime& scene, int index, SE::AssetManager& assets,
                      SE::Rhi::Device& device)
{
    if (index < 0 || index >= static_cast<int>(scene.particleSystems.size()))
        return;
    auto& ps = *scene.particleSystems[index];
    DrawEmitterConfig(scene, index, ps);
    DrawEmitterPreset(scene, index, ps, assets, device);
}

void DrawReflectionProbeProps(SE::SceneRuntime& scene, int index)
{
    auto& probes = scene.ReflectionProbeDescs();
    if (index < 0 || index >= static_cast<int>(probes.size()))
        return;
    auto& probe = probes[index];
    static const SE::SceneDescriptor::ReflectionProbeDesc def;

    if (PG::BeginCategory("Transform", { ICON_MD_OPEN_WITH }))
    {
        PG::Vector("Position", probe.position.data(), 3, def.position.data(), 0.05f);
        PG::Scale("Extents", probe.extents.data(), def.extents.data(), 0.05f, 0.01f,
                  "Half extents of the box the reflection is projected onto.");
    }
    PG::EndCategory();

    if (PG::BeginCategory("Reflection Probe", { ICON_MD_CAMERA, "Capture Box Projection" }))
    {
        PG::Float("Blend Distance", probe.blendDistance, def.blendDistance, 0.05f, 0.0f, FLT_MAX,
                  "%.2f m", 0, "Distance inside the box over which the probe fades in.");
        PG::Text("Status", index < static_cast<int>(SE::k_maxReflectionProbes)
                     ? "Captured" : "Not captured (only the first 8 probes are used)");
        if (PG::Button("Capture", ICON_MD_REFRESH "  Recapture", "Re-render every reflection probe."))
            scene.RecaptureReflectionProbes();
    }
    PG::EndCategory();
}

} // namespace Editor
