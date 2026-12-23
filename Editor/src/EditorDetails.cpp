#include "EditorDetails.h"
#include "Engine/RHI/D3D11Interop.h"
#include "EditorEntityOps.h"
#include "EditorIcons.h"
#include "EditorOutliner.h"
#include "EditorPanels.h"
#include "EditorPropertyGrid.h"
#include "EditorPropertyUndo.h"
#include "EditorScripts.h"
#include "EditorSettings.h"
#include "EditorWidgets.h"

#include "Engine/Renderer/Mesh.h"
#include "Engine/Scene/SceneRuntime.h"

#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>
#include <string>

namespace Editor {

namespace {

namespace PG = PropertyGrid;
using Kind = Selection::Kind;

constexpr float k_zero3[3] = { 0.0f, 0.0f, 0.0f };
constexpr float k_one3[3]  = { 1.0f, 1.0f, 1.0f };
constexpr ImVec4 k_errorColor = { 1.0f, 0.35f, 0.35f, 1.0f };
constexpr ImVec4 k_playColor  = { 0.45f, 0.8f, 1.0f, 1.0f };

ImGuiTextFilter     s_detailsFilter;

// Inline name field: the buffer mirrors the entity's name while the field
// is inactive; the entity edited is the one selected when typing started.
char      s_nameBuffer[256] = {};
Selection s_nameTarget;

// Level entity id (assigned on first save; 0 = not saved yet).
uint64_t LevelId(const SE::SceneRuntime& scene, const Selection& s)
{
    const int i = s.index;
    auto in = [i](const auto& v) { return i >= 0 && i < static_cast<int>(v.size()); };
    switch (s.kind)
    {
    case Kind::Camera:     return scene.currentDesc.camera.sourceEntityID;
    case Kind::Sun:        return scene.currentDesc.sun.sourceEntityID;
    case Kind::PointLight: return in(scene.pointLightDescs) ? scene.pointLightDescs[i].sourceEntityID : 0;
    case Kind::SpotLight:  return in(scene.spotLightDescs) ? scene.spotLightDescs[i].sourceEntityID : 0;
    case Kind::Mesh:       return in(scene.loadedMeshes) ? scene.loadedMeshes[i].def.sourceEntityID : 0;
    case Kind::Object:     return in(scene.sceneObjects) ? scene.sceneObjects[i].def.sourceEntityID : 0;
    case Kind::Emitter:    return in(scene.particleEmitterDescs) ? scene.particleEmitterDescs[i].sourceEntityID : 0;
    case Kind::Empty:      return in(scene.emptyEntities) ? scene.emptyEntities[i].def.sourceEntityID : 0;
    case Kind::Decal:      return in(scene.decals) ? scene.decals[i].def.sourceEntityID : 0;
    case Kind::Actor:      return in(scene.actors) ? scene.actors[i].def.sourceEntityID : 0;
    default:               return 0;
    }
}

// --- Header ----------------------------------------------------------------------

void DrawNameField(SE::SceneRuntime& scene, UndoStack& undo, const Selection& primary,
                   std::string& name)
{
    const ImGuiID id = ImGui::GetID("##name");
    if (ImGui::GetActiveID() != id)
        snprintf(s_nameBuffer, sizeof(s_nameBuffer), "%s", name.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##name", "Name", s_nameBuffer, sizeof(s_nameBuffer),
                             ImGuiInputTextFlags_AutoSelectAll);
    if (ImGui::IsItemActivated())
        s_nameTarget = primary;
    Widgets::Tooltip("Rename (F2 in the outliner)");
    if (ImGui::IsItemDeactivatedAfterEdit())
        RenameEntity(scene, undo, s_nameTarget, s_nameBuffer);
}

void DrawHeader(SE::SceneRuntime& scene, const SelectionSet& sel, UndoStack& undo)
{
    const Selection primary = sel.Primary();
    const ImGuiStyle& style = ImGui::GetStyle();

    // Kind icon tile.
    const float fh = ImGui::GetFrameHeight();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const char* icon = EntityIcon(scene, primary);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, { pos.x + fh, pos.y + fh }, ImGui::GetColorU32(ImGuiCol_FrameBg),
                      style.FrameRounding);
    const ImVec2 glyph = ImGui::CalcTextSize(icon);
    dl->AddText({ pos.x + (fh - glyph.x) * 0.5f, pos.y + (fh - glyph.y) * 0.5f },
                ImGui::GetColorU32(EntityColor(scene, primary)), icon);
    ImGui::Dummy({ fh, fh });
    ImGui::SameLine();

    std::string* name = IsSpawnedActor(scene, primary) ? nullptr
                      : EntityName(scene, primary.kind, primary.index);
    if (name)
        DrawNameField(scene, undo, primary, *name);
    else
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(EntityDisplayName(scene, primary).c_str());
    }

    // Type and level id (or parent actor for component parts), then multi-selection note.
    std::string type = primary.kind == Kind::World ? std::string("World Settings")
                                                   : EntityTypeName(scene, primary);
    if (primary.kind == Kind::ActorPart && primary.index >= 0 &&
        primary.index < static_cast<int>(scene.actors.size()))
    {
        type += "  (" + EntityDisplayName(scene, { Kind::Actor, primary.index }) + ")";
    }
    const uint64_t id = LevelId(scene, primary);
    if (id != 0)
    {
        ImGui::TextDisabled("%s   " ICON_MD_INFO_OUTLINE " %016llx", type.c_str(),
                            static_cast<unsigned long long>(id));
        Widgets::Tooltip("Level entity id");
    }
    else
        ImGui::TextDisabled("%s", type.c_str());
    if (sel.Count() > 1)
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(Widgets::k_selectionColor),
                           "%zu selected \xE2\x80\x94 editing %s", sel.Count(),
                           EntityDisplayName(scene, primary).c_str());
}

void DrawSearchBox()
{
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##search", ICON_MD_SEARCH "  Search Details",
                                 s_detailsFilter.InputBuf, IM_ARRAYSIZE(s_detailsFilter.InputBuf)))
        s_detailsFilter.Build();
}

// --- Per-kind details ------------------------------------------------------------

bool DrawTransformCategory(SE::TransformComponent& t)
{
    bool changed = false;
    if (PG::BeginCategory("Transform", { ICON_MD_OPEN_WITH, "Location Move Rotate" }))
    {
        changed |= PG::Vector("Position", &t.position.x, 3, k_zero3, 0.05f);
        changed |= PG::Vector("Rotation", &t.eulerDeg.x, 3, k_zero3, 0.5f, 0.0f, 0.0f, "%.1f",
                              "Pitch (X), yaw (Y), roll (Z) in degrees.");
        changed |= PG::Scale("Scale", &t.scale.x, k_one3, 0.01f);
    }
    PG::EndCategory();
    return changed;
}

// Keeps the serializable mesh definition in sync with the live transform.
void SyncMeshDef(SE::SceneRuntime::LoadedMesh& loaded)
{
    const auto* t = loaded.transform;
    loaded.def.position = { t->position.x, t->position.y, t->position.z };
    loaded.def.rotation = { t->eulerDeg.x, t->eulerDeg.y, t->eulerDeg.z };
    loaded.def.scale    = { t->scale.x, t->scale.y, t->scale.z };
}

void DrawMeshDetails(SE::SceneRuntime& scene, int index)
{
    if (index < 0 || index >= static_cast<int>(scene.loadedMeshes.size()))
        return;
    auto& loaded = scene.loadedMeshes[index];
    if (!loaded.transform)
        return;
    static const SE::SceneDescriptor::MeshEntry d;

    if (DrawTransformCategory(*loaded.transform))
        SyncMeshDef(loaded);

    if (PG::BeginCategory("Static Mesh", { ICON_MD_CATEGORY, "Asset Bounds Materials" }))
    {
        PG::Path("Mesh", loaded.def.path);
        if (loaded.mesh)
        {
            PG::TextF("Sub Meshes", "%u", loaded.mesh->GetSubMeshCount());
            const SE::AABB& b = loaded.mesh->GetBounds();
            PG::TextF("Bounds Size", "%.2f x %.2f x %.2f m", b.max.x - b.min.x, b.max.y - b.min.y,
                      b.max.z - b.min.z);
        }
        else
            PG::Text("Sub Meshes", "Not loaded");
        PG::TextF("Materials", "%zu", loaded.materials.size());
    }
    PG::EndCategory();

    if (PG::BeginCategory("Rendering", { ICON_MD_BRIGHTNESS_7, "Shadows Emissive Visibility" }))
    {
        PG::Bool("Visible", loaded.def.visible, d.visible, "Off keeps only the collider (invisible walls).");
        PG::Bool("Cast Shadows", loaded.def.castShadows, d.castShadows);
        if (PG::Bool("Receive Shadows", loaded.def.receiveShadows, d.receiveShadows))
            for (auto& material : loaded.materials)
                material.receiveShadows = loaded.def.receiveShadows;
        bool emissiveChanged = PG::Float("Emissive Intensity", loaded.def.emissiveIntensity,
                                         d.emissiveIntensity, 0.01f, 0.0f, 100.0f, "%.2f", 0,
                                         "Multiplies the mesh's emissive materials (0 switches its lamps off).");
        emissiveChanged |= PG::Slider("Emissive Exposure Weight", loaded.def.emissiveExposureWeight,
                                      d.emissiveExposureWeight, 0.0f, 1.0f, "%.2f", 0,
                                      "1 = emission follows exposure physically; lower keeps lamps from "
                                      "blooming over a dark frame.");
        if (emissiveChanged)
            for (auto& material : loaded.materials)
            {
                material.emissiveIntensity      = (std::max)(0.0f, loaded.def.emissiveIntensity);
                material.emissiveExposureWeight = loaded.def.emissiveExposureWeight;
            }
        if (loaded.def.alphaCutoff > 0.0f)
            PG::TextF("Alpha Cutoff", "%.2f", loaded.def.alphaCutoff);
    }
    PG::EndCategory();

    if (PG::BeginCategory("Collision", { ICON_MD_CROP_FREE, "Physics Collider" }))
        PG::Text("Static Collider", loaded.def.collision ? "Yes (built at level load)" : "No",
                 "Mesh colliders keep the pose they were added at until the level reloads.");
    PG::EndCategory();
}

void DrawEmptyDetails(SE::SceneRuntime& scene, int index)
{
    if (index < 0 || index >= static_cast<int>(scene.emptyEntities.size()))
        return;
    auto& empty = scene.emptyEntities[index];
    if (!empty.transform)
        return;
    if (DrawTransformCategory(*empty.transform))
    {
        const auto* t = empty.transform;
        empty.def.position = { t->position.x, t->position.y, t->position.z };
        empty.def.rotation = { t->eulerDeg.x, t->eulerDeg.y, t->eulerDeg.z };
        empty.def.scale    = { t->scale.x, t->scale.y, t->scale.z };
    }
}

// Typing a texture path edits it per keystroke; reload once the field lets go.
int s_decalTextureReload = -1;

bool DecalTextureRow(const char* label, std::string& path, const char* tooltip)
{
    if (!PG::BeginRow(label, tooltip))
        return false;
    static const std::vector<std::string> k_textureExtensions = { ".dds", ".png", ".jpg", ".jpeg", ".tga" };
    bool changed = PG::FileInput("##path", path, k_textureExtensions, tooltip);
    if (PG::ResetButton(!path.empty()))
    {
        path.clear();
        changed = true;
    }
    PG::EndRow();
    return changed;
}

void DrawDecalDetails(SE::SceneRuntime& scene, int index)
{
    if (index < 0 || index >= static_cast<int>(scene.decals.size()))
        return;
    auto& decal = scene.decals[index];
    if (!decal.transform)
        return;
    if (DrawTransformCategory(*decal.transform))
    {
        const auto* t = decal.transform;
        decal.def.position = { t->position.x, t->position.y, t->position.z };
        decal.def.rotation = { t->eulerDeg.x, t->eulerDeg.y, t->eulerDeg.z };
        decal.def.scale    = { t->scale.x, t->scale.y, t->scale.z };
    }

    auto& d = decal.def.decal;
    static const SE::LevelDecalDefinition def;
    if (PG::BeginCategory("Decal", { ICON_MD_IMAGE, "Projection Texture Albedo Normal Material Fade" }))
    {
        bool texturesChanged = DecalTextureRow("Albedo", d.albedo,
                                               "sRGB colour, alpha = coverage. Empty = white.");
        texturesChanged |= DecalTextureRow("Normal", d.normal,
                                           "Tangent-space normal map. Empty keeps the surface normal.");
        if (texturesChanged)
            s_decalTextureReload = index;
        if (s_decalTextureReload >= 0 && !ImGui::IsAnyItemActive())
        {
            if (s_decalTextureReload == index)
                scene.ReloadDecalTextures(index);
            s_decalTextureReload = -1;
        }
        PG::Color("Color", d.color.data(), 3, def.color.data(), false, "Linear tint of the albedo.");
        PG::Slider("Opacity", d.opacity, def.opacity, 0.0f, 1.0f, "%.2f");
        PG::Slider("Roughness", d.roughness, def.roughness, 0.0f, 1.0f, "%.2f");
        PG::Slider("Metallic", d.metallic, def.metallic, 0.0f, 1.0f, "%.2f");
        PG::Slider("Normal Strength", d.normalStrength, def.normalStrength, 0.0f, 1.0f, "%.2f");
        if (PG::Slider("Angle Fade Start", d.angleFadeStart, def.angleFadeStart, 0.0f, 89.0f, "%.0f deg", 0,
                       "Receivers tilted less than this from the decal's up axis get the full decal."))
        {
            d.angleFadeStart = std::clamp(d.angleFadeStart, 0.0f, 89.0f);
            d.angleFadeEnd   = std::clamp(d.angleFadeEnd, d.angleFadeStart + 1.0f, 90.0f);
        }
        if (PG::Slider("Angle Fade End", d.angleFadeEnd, def.angleFadeEnd, 1.0f, 90.0f, "%.0f deg", 0,
                       "The decal is fully faded out at this tilt."))
        {
            d.angleFadeEnd   = std::clamp(d.angleFadeEnd, 1.0f, 90.0f);
            d.angleFadeStart = std::clamp(d.angleFadeStart, 0.0f, d.angleFadeEnd - 1.0f);
        }
        PG::Int("Sort Order", d.sortOrder, def.sortOrder, 0.2f, 0, 0,
                "Higher draws over lower where decals overlap.");
        PG::Bool("Affect Albedo", d.affectAlbedo, def.affectAlbedo);
        PG::Bool("Affect Material", d.affectMaterial, def.affectMaterial, "Roughness and metallic.");
    }
    PG::EndCategory();
}

void DrawCameraDetails(SE::SceneRuntime& scene)
{
    auto& cam = *scene.camera;
    static const SE::LevelCameraDefinition d;
    static const SE::CameraComponent c;
    if (PG::BeginCategory("Camera", { ICON_MD_VIDEOCAM, "Projection Clip Planes" }))
    {
        PG::Slider("Field of View", cam.fovDeg, c.fovDeg, 20.0f, 120.0f, "%.0f deg", 0,
                   "Vertical field of view (not saved with the level).");
        PG::Slider("Near Clip Plane", cam.nearZ, d.nearZ, 0.001f, 10.0f, "%.3f m",
                   ImGuiSliderFlags_Logarithmic);
        PG::Slider("Far Clip Plane", cam.farZ, d.farZ, 100.0f, 20000.0f, "%.0f m",
                   ImGuiSliderFlags_Logarithmic);
        PG::TextF("Eye", "%.2f, %.2f, %.2f", cam.eye.x, cam.eye.y, cam.eye.z);
    }
    PG::EndCategory();
}

void DrawObjectDetails(SE::SceneRuntime& scene, int index)
{
    if (index < 0 || index >= static_cast<int>(scene.sceneObjects.size()))
        return;
    auto& def = scene.sceneObjects[index].def;
    using Type = SE::SceneDescriptor::SceneObject::Type;
    static const SE::SceneDescriptor::SceneObject d;

    if (PG::BeginCategory("Transform", { ICON_MD_OPEN_WITH, "Location Move" }))
        PG::Vector("Position", def.position.data(), 3, d.position.data(), 0.05f);
    PG::EndCategory();

    if (PG::BeginCategory("Shape", { ICON_MD_PANORAMA_FISH_EYE, "Size Geometry" }))
    {
        PG::Text("Type", def.type == Type::Sphere ? "Sphere" : "Plane");
        if (def.type == Type::Sphere)
            PG::Slider("Radius", def.radius, d.radius, 0.1f, 20.0f, "%.2f m");
        else
        {
            PG::Slider("Half Size X", def.halfSizeX, d.halfSizeX, 0.5f, 100.0f, "%.2f m");
            PG::Slider("Half Size Z", def.halfSizeZ, d.halfSizeZ, 0.5f, 100.0f, "%.2f m");
        }
    }
    PG::EndCategory();

    if (PG::BeginCategory("Material", { ICON_MD_TEXTURE, "PBR Tint Emissive" }))
    {
        PG::Color("Tint", def.tint.data(), 3, d.tint.data(), false);
        PG::Slider("Metallic Scale", def.metallicScale, d.metallicScale, 0.0f, 1.0f);
        PG::Slider("Roughness Scale", def.roughnessScale, d.roughnessScale, 0.0f, 2.0f);
        PG::Color("Emissive Color", def.emissiveColor.data(), 3, d.emissiveColor.data(), false);
        PG::Slider("Emissive Intensity", def.emissiveIntensity, d.emissiveIntensity, 0.0f, 20.0f);
        if (PG::BeginCategory("Textures", { ICON_MD_IMAGE }))
        {
            PG::Path("Albedo", def.albedoPath);
            PG::Path("Normal", def.normalPath);
            PG::Path("Roughness", def.roughnessPath);
            PG::Path("Metallic", def.metallicPath);
            PG::Path("Emissive", def.emissivePath);
        }
        PG::EndCategory();
        if (def.planarReflection)
            PG::TextF("Planar Reflection", "Strength %.2f, resolution x%.2f",
                      def.reflectionStrength, def.reflectionResolutionScale);
    }
    PG::EndCategory();
}

// Component overrides only take effect when the actor is rebuilt, which
// waits for the edit gesture to end (a drag or text entry rebuilds once).
struct PendingActorRebuild
{
    bool pending = false;
    int  index   = -1;
};
PendingActorRebuild s_actorRebuild;

// Returns true when a non-widget edit (add/remove script, reset) happened.
bool DrawActorDetails(SE::SceneRuntime& scene, int index, ScriptCatalog& catalog)
{
    if (index < 0 || index >= static_cast<int>(scene.actors.size()))
        return false;
    auto& actor = scene.actors[index];
    if (!actor.transform)
        return false;

    DrawTransformCategory(*actor.transform);

    if (PG::BeginCategory("Actor", { ICON_MD_VIEW_IN_AR, "Class Lua" }))
    {
        PG::Path("Class", actor.def.actorClass);
        if (actor.spawned)
            PG::Text("Spawned", "fox.world.spawn (not saved)");
        if (!actor.def.resolveError.empty() && PG::FullWidth())
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(k_errorColor, "%s", actor.def.resolveError.c_str());
            ImGui::PopTextWrapPos();
        }
    }
    PG::EndCategory();

    bool changed = DrawActorClassProperties(actor.def, catalog, scene);

    ComponentTransformEdit transformEdit;
    if (DrawActorComponents(actor.def, catalog, scene, transformEdit))
    {
        s_actorRebuild = { true, index };
        changed = true;
    }
    if (transformEdit.part >= 0 && transformEdit.part < static_cast<int>(actor.parts.size()))
    {
        // Preview while dragging; the rebuild re-creates bodies at the new pose.
        auto* part = actor.parts[transformEdit.part].transform;
        part->position = { transformEdit.position[0], transformEdit.position[1], transformEdit.position[2] };
        part->eulerDeg = { transformEdit.rotation[0], transformEdit.rotation[1], transformEdit.rotation[2] };
        part->scale    = { transformEdit.scale[0], transformEdit.scale[1], transformEdit.scale[2] };
    }

    changed |= DrawScriptComponents(actor.def.scripts, catalog, scene);
    return changed;
}

bool DrawActorPartDetails(SE::SceneRuntime& scene, int index, int partIndex, ScriptCatalog& catalog)
{
    if (index < 0 || index >= static_cast<int>(scene.actors.size()))
        return false;
    auto& actor = scene.actors[index];
    if (partIndex < 0 || partIndex >= static_cast<int>(actor.parts.size()))
        return false;

    ComponentTransformEdit transformEdit;
    const bool changed = DrawActorPartComponent(actor.def, partIndex, catalog, scene, transformEdit);
    if (changed)
        s_actorRebuild = { true, index };
    if (transformEdit.part >= 0 && transformEdit.part < static_cast<int>(actor.parts.size()) &&
        actor.parts[transformEdit.part].transform)
    {
        auto* part = actor.parts[transformEdit.part].transform;
        part->position = { transformEdit.position[0], transformEdit.position[1], transformEdit.position[2] };
        part->eulerDeg = { transformEdit.rotation[0], transformEdit.rotation[1], transformEdit.rotation[2] };
        part->scale    = { transformEdit.scale[0], transformEdit.scale[1], transformEdit.scale[2] };
    }
    return changed;
}

void DrawSelectionDetails(SE::SceneRuntime& scene, const Selection& sel,
                          SE::AssetManager& assets, SE::Rhi::Device& device,
                          SE::ShaderLibrary& shaders)
{
    switch (sel.kind)
    {
    case Kind::World:           DrawWorldProps(scene); break;
    case Kind::Camera:          DrawCameraDetails(scene); break;
    case Kind::Sun:             DrawSunProps(scene); break;
    case Kind::SpotLight:       DrawSpotLightProps(scene, sel.index); break;
    case Kind::PointLight:      DrawPointLightProps(scene, sel.index); break;
    case Kind::Mesh:            DrawMeshDetails(scene, sel.index); break;
    case Kind::Object:          DrawObjectDetails(scene, sel.index); break;
    case Kind::Emitter:         DrawEmitterProps(scene, sel.index, assets, device, shaders); break;
    case Kind::Empty:           DrawEmptyDetails(scene, sel.index); break;
    case Kind::Decal:           DrawDecalDetails(scene, sel.index); break;
    case Kind::ReflectionProbe: DrawReflectionProbeProps(scene, sel.index); break;
    case Kind::Actor:
    case Kind::ActorPart:       break; // handled below with ScriptCatalog
    case Kind::None:            break;
    }
}

void ApplyPendingActorRebuild(SE::SceneRuntime& scene)
{
    if (!s_actorRebuild.pending || ImGui::IsAnyItemActive())
        return;
    if (s_actorRebuild.index >= 0 && s_actorRebuild.index < static_cast<int>(scene.actors.size()))
        scene.RebuildActor(s_actorRebuild.index);
    s_actorRebuild = {};
}

} // namespace

void DrawDetailsPanel(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                      PropertyUndoTracker& propertyUndo,
                      SE::AssetManager& assets, SE::Rhi::Device& device,
                      SE::ShaderLibrary& shaders, ScriptCatalog& scripts, bool playing)
{
    ImGui::Begin("Details");
    if (!scene.HasScene())
    {
        ImGui::TextDisabled("No scene loaded");
        ImGui::End();
        return;
    }
    const Selection primary = sel.Primary();
    if (primary.kind == Kind::None)
    {
        DrawSearchBox();
        ImGui::Spacing();
        ImGui::TextDisabled("Select an entity in the viewport or outliner\nto view its details.");
        ImGui::End();
        return;
    }

    // Play mode shows the live play-session values read-only; edits belong
    // to the edit state restored on Stop.
    if (playing)
        ImGui::BeginDisabled();
    DrawHeader(scene, sel, undo);
    if (playing)
        ImGui::EndDisabled();
    DrawSearchBox();
    if (playing)
        ImGui::TextColored(k_playColor, ICON_MD_PLAY_ARROW "  Playing: stop (F5) to edit");
    ImGui::Spacing();

    ImGui::BeginChild("##properties", { 0.0f, 0.0f }, ImGuiChildFlags_None);
    if (playing)
        ImGui::BeginDisabled();
    propertyUndo.Begin(scene, primary);
    PG::Begin("details", &s_detailsFilter);
    DrawSelectionDetails(scene, primary, assets, device, shaders);
    if (primary.kind == Kind::Actor && DrawActorDetails(scene, primary.index, scripts))
        propertyUndo.MarkEdited();
    else if (primary.kind == Kind::ActorPart &&
             DrawActorPartDetails(scene, primary.index, primary.part, scripts))
        propertyUndo.MarkEdited();
    PG::End();
    // Before End, so the undo entry's "after" state is the rebuilt actor.
    ApplyPendingActorRebuild(scene);
    propertyUndo.End(scene, undo, device, shaders);
    if (playing)
        ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::End();
}

} // namespace Editor
