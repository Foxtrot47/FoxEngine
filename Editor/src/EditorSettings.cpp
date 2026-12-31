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
    scene.floorBody = scene.physicsWorld.AddStaticBox(scene.obbFloor, floor.friction, floor.restitution,
                                                      SE::InternSurface(floor.surface));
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

void DrawFarSunShadowCategory(SE::SceneRuntime& scene)
{
    const auto& d = LevelDefaults().farSunShadow;
    auto& settings = scene.currentDesc.farSunShadow;
    if (PG::BeginCategory("Far Sun Shadow", { ICON_MD_WB_SUNNY, "Cascades Distance Cached" }))
    {
        PG::Bool("Enabled", settings.enabled, d.enabled,
                 "Cached sun shadows of the level's meshes past the cascades (settings.farSunShadow). "
                 "With an automatic shadow distance the cascades then stop at 150 m.");
        ImGui::BeginDisabled(!settings.enabled);
        PG::Float("Texel Size", settings.texelSize, d.texelSize, 0.01f, 0.1f, 16.0f, "%.2f m",
                  ImGuiSliderFlags_AlwaysClamp, "Around the camera; the map there covers 2048 texels.");
        int resolution = static_cast<int>(settings.maxResolution);
        if (PG::SliderInt("Max Resolution", resolution, static_cast<int>(d.maxResolution), 256, 8192,
                          "Of the map over the whole level."))
            settings.maxResolution = static_cast<uint32_t>(std::clamp(resolution, 256, 8192));
        ImGui::EndDisabled();
        if (!scene.farSunShadow.IsActive())
            PG::Text("Status", settings.enabled ? "No level shadow casters" : "Off");
        else
            PG::TextF("Status", "%u px, %.2f m/texel", scene.farSunShadow.GetWideResolution(),
                      scene.farSunShadow.GetWideTexel());
    }
    PG::EndCategory();
}

} // namespace

void DrawWorldProps(SE::SceneRuntime& scene)
{
    DrawPhysicsCategory(scene);
    DrawLightingCategory(scene);
    DrawMaterialsCategory(scene);
    DrawColorGradingCategory(scene);
    DrawFogCategory(scene);
    DrawFarSunShadowCategory(scene);
}

} // namespace Editor
