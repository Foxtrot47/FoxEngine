#include "EditorPropertyUndo.h"
#include "EditorUndo.h"

#include "Engine/Scene/SceneRuntime.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <optional>

namespace Editor {

using Kind = Selection::Kind;

// Everything the Details panel can edit for one entity. Only the members
// matching sel.kind are captured.
struct EntityState
{
    Selection sel;

    // Camera
    float fovDeg = 0.0f, nearZ = 0.0f, farZ = 0.0f;

    // Sun
    float elevDeg = 0.0f, azimDeg = 0.0f, sunIntensity = 0.0f;
    float sunColor[3] = {};
    float iblIntensity = 0.0f, diffuseIBLSaturation = 0.0f, pointShadowBias = 0.0f;
    SE::SceneDescriptor::SkyMode skyMode = SE::SceneDescriptor::SkyMode::Panorama;
    float skyIntensity = 1.0f, skyRotation = 0.0f, skyTurbidity = 1.0f;
    std::optional<SE::GraphicsSettings::RayTracing> rayTracing;

    // Spot light
    SE::SceneRuntime::DetachedSpotLight spot;

    // Point light
    SE::SceneRuntime::DetachedPointLight point;

    // Mesh
    SE::SceneDescriptor::MeshEntry meshDef;
    DirectX::XMFLOAT3 meshPosition = {}, meshEuler = {}, meshScale = {};

    // Object
    SE::SceneDescriptor::SceneObject objectDef;

    // Emitter
    SE::ParticleEmitterConfig            emitterConfig;
    bool                                 emitterEnabled = true;
    SE::SceneDescriptor::ParticleEmitterDesc emitterDesc;
    SE::AssetHandle<SE::Texture2D>       emitterTexture;
    int                                  emitterPreset = -1;

    // Empty
    SE::SceneDescriptor::EmptyEntity emptyDef;
    DirectX::XMFLOAT3 emptyPosition = {}, emptyEuler = {}, emptyScale = {};

    // Decal
    SE::SceneDescriptor::DecalEntry decalDef;
    DirectX::XMFLOAT3 decalPosition = {}, decalEuler = {}, decalScale = {};

    // Actor: the placement with its root transform
    SE::SceneDescriptor::ActorEntry actorDef;

    // Reflection probe
    SE::SceneDescriptor::ReflectionProbeDesc probe;
};

namespace {

const char* EditLabel(Kind kind)
{
    switch (kind)
    {
    case Kind::Camera:     return "Edit Camera";
    case Kind::Sun:        return "Edit Sun";
    case Kind::SpotLight:  return "Edit Spot Light";
    case Kind::PointLight: return "Edit Point Light";
    case Kind::Mesh:       return "Edit Mesh";
    case Kind::Object:     return "Edit Object";
    case Kind::Emitter:    return "Edit Emitter";
    case Kind::Empty:      return "Edit Empty";
    case Kind::Decal:      return "Edit Decal";
    case Kind::Actor:      return "Edit Actor";
    case Kind::ActorPart:  return "Edit Component";
    case Kind::ReflectionProbe: return "Edit Reflection Probe";
    default:               return "Edit";
    }
}

// Returns nullptr when the selection has no tracked state (World, None,
// stale index).
std::shared_ptr<const EntityState> Capture(SE::SceneRuntime& scene, const Selection& sel)
{
    auto s = std::make_shared<EntityState>();
    s->sel = sel;
    const int i = sel.index;
    switch (sel.kind)
    {
    case Kind::Camera:
        if (!scene.camera) return nullptr;
        s->fovDeg = scene.camera->fovDeg;
        s->nearZ  = scene.camera->nearZ;
        s->farZ   = scene.camera->farZ;
        return s;
    case Kind::Sun:
    {
        const auto& l = scene.lights;
        s->elevDeg      = l.elevDeg;
        s->azimDeg      = l.azimDeg;
        s->sunIntensity = l.lightIntensity;
        std::copy(std::begin(l.lightColor), std::end(l.lightColor), s->sunColor);
        s->iblIntensity         = l.iblIntensity;
        s->diffuseIBLSaturation = l.diffuseIBLSaturation;
        s->skyMode              = scene.skyMode;
        s->skyIntensity         = scene.skybox.intensity;
        s->skyRotation          = scene.skybox.rotationDegrees;
        s->skyTurbidity         = scene.skyTurbidity;
        s->pointShadowBias      = scene.pointShadowBias;
        s->rayTracing           = scene.levelRayTracing;
        return s;
    }
    case Kind::SpotLight:
        if (i < 0 || i >= (int)scene.spotLights.size()) return nullptr;
        s->spot.light = scene.spotLights[i];
        if (i < (int)scene.spotLightDescs.size())
            s->spot.desc = scene.spotLightDescs[i];
        return s;
    case Kind::PointLight:
        if (i < 0 || i >= scene.lights.numLights) return nullptr;
        s->point.light      = scene.lights.lights[i];
        s->point.castShadow = scene.lightCastsShadow[i];
        if (i < (int)scene.pointLightDescs.size())
            s->point.desc = scene.pointLightDescs[i];
        return s;
    case Kind::Mesh:
    {
        if (i < 0 || i >= (int)scene.loadedMeshes.size()) return nullptr;
        const auto& m = scene.loadedMeshes[i];
        if (!m.transform) return nullptr;
        s->meshDef      = m.def;
        s->meshPosition = m.transform->position;
        s->meshEuler    = m.transform->eulerDeg;
        s->meshScale    = m.transform->scale;
        return s;
    }
    case Kind::Object:
        if (i < 0 || i >= (int)scene.sceneObjects.size()) return nullptr;
        s->objectDef = scene.sceneObjects[i].def;
        return s;
    case Kind::Emitter:
    {
        if (i < 0 || i >= (int)scene.particleSystems.size()) return nullptr;
        const auto& ps = *scene.particleSystems[i];
        s->emitterConfig  = ps.config;
        s->emitterEnabled = ps.enabled;
        s->emitterTexture = ps.GetTexture();
        if (i < (int)scene.particleEmitterDescs.size())
            s->emitterDesc = scene.particleEmitterDescs[i];
        if (i < (int)scene.selectedParticlePreset.size())
            s->emitterPreset = scene.selectedParticlePreset[i];
        return s;
    }
    case Kind::Empty:
    {
        if (i < 0 || i >= (int)scene.emptyEntities.size()) return nullptr;
        const auto& e = scene.emptyEntities[i];
        if (!e.transform) return nullptr;
        s->emptyDef      = e.def;
        s->emptyPosition = e.transform->position;
        s->emptyEuler    = e.transform->eulerDeg;
        s->emptyScale    = e.transform->scale;
        return s;
    }
    case Kind::Decal:
    {
        if (i < 0 || i >= (int)scene.decals.size()) return nullptr;
        const auto& d = scene.decals[i];
        if (!d.transform) return nullptr;
        s->decalDef      = d.def;
        s->decalPosition = d.transform->position;
        s->decalEuler    = d.transform->eulerDeg;
        s->decalScale    = d.transform->scale;
        return s;
    }
    case Kind::Actor:
        if (i < 0 || i >= (int)scene.actors.size() || !scene.actors[i].transform) return nullptr;
        s->actorDef = scene.ActorPlacement(i);
        return s;
    case Kind::ActorPart:
        if (i < 0 || i >= (int)scene.actors.size() || sel.part < 0 ||
            sel.part >= (int)scene.actors[i].parts.size())
            return nullptr;
        s->actorDef = scene.ActorPlacement(i);
        return s;
    case Kind::ReflectionProbe:
        if (i < 0 || i >= (int)scene.ReflectionProbeDescs().size()) return nullptr;
        s->probe = scene.ReflectionProbeDescs()[i];
        return s;
    default:
        return nullptr;
    }
}

void Apply(SE::SceneRuntime& scene, const EntityState& s, SE::Rhi::Device& device)
{
    const int i = s.sel.index;
    switch (s.sel.kind)
    {
    case Kind::Camera:
        if (!scene.camera) return;
        scene.camera->fovDeg = s.fovDeg;
        scene.camera->nearZ  = s.nearZ;
        scene.camera->farZ   = s.farZ;
        return;
    case Kind::Sun:
    {
        auto& l = scene.lights;
        l.elevDeg        = s.elevDeg;
        l.azimDeg        = s.azimDeg;
        l.lightIntensity = s.sunIntensity;
        std::copy(std::begin(s.sunColor), std::end(s.sunColor), l.lightColor);
        l.iblIntensity         = s.iblIntensity;
        l.diffuseIBLSaturation = s.diffuseIBLSaturation;
        scene.skyMode                = s.skyMode;
        scene.skybox.intensity       = s.skyIntensity;
        scene.skybox.rotationDegrees = s.skyRotation;
        scene.skyTurbidity           = s.skyTurbidity;
        scene.pointShadowBias  = s.pointShadowBias;
        if (scene.levelRayTracing != s.rayTracing)
        {
            scene.levelRayTracing = s.rayTracing;
            scene.SetRayTracing(s.rayTracing.value_or(scene.graphics.rayTracing));
        }
        return;
    }
    case Kind::SpotLight:
        if (i < 0 || i >= (int)scene.spotLights.size()) return;
        scene.spotLights[i] = s.spot.light;
        if (i < (int)scene.spotLightDescs.size())
            scene.spotLightDescs[i] = s.spot.desc;
        return;
    case Kind::PointLight:
        if (i < 0 || i >= scene.lights.numLights) return;
        scene.lights.lights[i]  = s.point.light;
        scene.lightCastsShadow[i] = s.point.castShadow;
        if (i < (int)scene.pointLightDescs.size())
            scene.pointLightDescs[i] = s.point.desc;
        return;
    case Kind::Mesh:
    {
        if (i < 0 || i >= (int)scene.loadedMeshes.size()) return;
        auto& m = scene.loadedMeshes[i];
        if (!m.transform) return;
        m.def                 = s.meshDef;
        m.transform->position = s.meshPosition;
        m.transform->eulerDeg = s.meshEuler;
        m.transform->scale    = s.meshScale;
        return;
    }
    case Kind::Object:
        if (i < 0 || i >= (int)scene.sceneObjects.size()) return;
        scene.sceneObjects[i].def = s.objectDef;
        return;
    case Kind::Emitter:
    {
        if (i < 0 || i >= (int)scene.particleSystems.size()) return;
        auto& ps = *scene.particleSystems[i];
        const int oldMax = ps.config.maxParticles;
        ps.config  = s.emitterConfig;
        ps.enabled = s.emitterEnabled;
        ps.SetTexture(s.emitterTexture);
        // Preset loads can change the pool size; mirror their re-init.
        if (oldMax != ps.config.maxParticles)
            ps.Init(device);
        if (i < (int)scene.particleEmitterDescs.size())
            scene.particleEmitterDescs[i] = s.emitterDesc;
        if (i < (int)scene.selectedParticlePreset.size())
            scene.selectedParticlePreset[i] = s.emitterPreset;
        return;
    }
    case Kind::Empty:
    {
        if (i < 0 || i >= (int)scene.emptyEntities.size()) return;
        auto& e = scene.emptyEntities[i];
        if (!e.transform) return;
        e.def                 = s.emptyDef;
        e.transform->position = s.emptyPosition;
        e.transform->eulerDeg = s.emptyEuler;
        e.transform->scale    = s.emptyScale;
        return;
    }
    case Kind::Decal:
    {
        if (i < 0 || i >= (int)scene.decals.size()) return;
        auto& d = scene.decals[i];
        if (!d.transform) return;
        const bool texturesChanged = d.def.decal.albedo != s.decalDef.decal.albedo ||
                                     d.def.decal.normal != s.decalDef.decal.normal;
        d.def                 = s.decalDef;
        d.transform->position = s.decalPosition;
        d.transform->eulerDeg = s.decalEuler;
        d.transform->scale    = s.decalScale;
        if (texturesChanged)
            scene.ReloadDecalTextures(i);
        return;
    }
    case Kind::Actor:
    case Kind::ActorPart:
    {
        if (i < 0 || i >= (int)scene.actors.size()) return;
        auto& actor = scene.actors[i];
        // Class and component changes need new parts; the rest is placement state.
        if (actor.def.actorClass != s.actorDef.actorClass || actor.def.components != s.actorDef.components)
        {
            scene.RemoveActor(i);
            scene.InsertActor(i, s.actorDef);
            return;
        }
        const auto& d = s.actorDef;
        actor.def.name       = d.name;
        actor.def.properties = d.properties;
        actor.def.scripts    = d.scripts;
        actor.transform->position = { d.position[0], d.position[1], d.position[2] };
        actor.transform->eulerDeg = { d.rotation[0], d.rotation[1], d.rotation[2] };
        actor.transform->scale    = { d.scale[0], d.scale[1], d.scale[2] };
        return;
    }
    case Kind::ReflectionProbe:
    {
        auto& probes = scene.ReflectionProbeDescs();
        if (i < 0 || i >= (int)probes.size()) return;
        probes[i] = s.probe;
        scene.RecaptureReflectionProbes();
        return;
    }
    default:
        return;
    }
}

} // namespace

void PropertyUndoTracker::Begin(SE::SceneRuntime& scene, const Selection& sel)
{
    m_editedBefore = ImGui::GetCurrentContext()->ActiveIdHasBeenEditedThisFrame;
    // Mid-interaction: keep the pre-edit snapshot.
    if (m_pending && m_before && m_before->sel.Is(sel.kind, sel.index))
        return;
    m_pending = false;
    m_before  = Capture(scene, sel);
}

void PropertyUndoTracker::End(SE::SceneRuntime& scene, UndoStack& undo,
                              SE::Rhi::Device& device)
{
    if (!m_before)
        return;
    if (!m_editedBefore && ImGui::GetCurrentContext()->ActiveIdHasBeenEditedThisFrame)
        m_pending = true;
    // Wait for drags/text entry to finish so one gesture is one entry.
    if (!m_pending || ImGui::IsAnyItemActive())
        return;
    m_pending = false;
    // Probe captures are expensive: refresh once the gesture is final, not per drag frame.
    if (m_before->sel.kind == Kind::ReflectionProbe)
        scene.RecaptureReflectionProbes();

    std::shared_ptr<const EntityState> after = Capture(scene, m_before->sel);
    if (!after)
        return;
    std::shared_ptr<const EntityState> before = std::move(m_before);
    m_before = after;
    SE::SceneRuntime* scenePtr = &scene;
    SE::Rhi::Device* devicePtr = &device;
    undo.Push({ EditLabel(before->sel.kind),
                [scenePtr, before, devicePtr] { Apply(*scenePtr, *before, *devicePtr); },
                [scenePtr, after, devicePtr]  { Apply(*scenePtr, *after, *devicePtr); } });
}

} // namespace Editor
