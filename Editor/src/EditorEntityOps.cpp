#include "EditorEntityOps.h"
#include "EditorUndo.h"

#include "Engine/Scene/SceneRuntime.h"
#include "Engine/Renderer/ReflectionProbes.h"
#include <algorithm>
#include <memory>
#include <vector>

namespace Editor {

namespace {

using Kind = Selection::Kind;

constexpr int   k_maxReflectionProbes = static_cast<int>(SE::k_maxReflectionProbes);
constexpr float k_probeHalfExtent     = 4.0f;
// Below the half extent, so the probe reaches full weight inside its box.
constexpr float k_probeBlendDistance  = 2.0f;

// One removed entity of any deletable kind; only the member matching the
// selection kind is populated.
struct DetachedEntity
{
    SE::SceneRuntime::DetachedPointLight     light;
    SE::SceneRuntime::DetachedSpotLight      spotLight;
    SE::SceneRuntime::DetachedEmitter        emitter;
    SE::SceneRuntime::LoadedObject           object;
    SE::SceneRuntime::LoadedMesh             mesh;
    SE::SceneRuntime::LoadedEmpty            empty;
    SE::SceneRuntime::LoadedDecal            decal;
    SE::SceneDescriptor::ActorEntry          actor;
    SE::SceneDescriptor::ReflectionProbeDesc probe;
};

bool IsStructuralKind(Kind kind)
{
    return kind == Kind::PointLight || kind == Kind::SpotLight || kind == Kind::Mesh ||
           kind == Kind::Object || kind == Kind::Emitter || kind == Kind::Empty ||
           kind == Kind::Actor || kind == Kind::ReflectionProbe || kind == Kind::Decal;
}

bool InRange(const SE::SceneRuntime& scene, const Selection& entity)
{
    if (entity.kind == Kind::ActorPart)
        return entity.index >= 0 && entity.index < static_cast<int>(scene.actors.size()) &&
               entity.part >= 0 &&
               entity.part < static_cast<int>(scene.actors[entity.index].parts.size());
    return entity.index >= 0 && entity.index < EntityCount(scene, entity.kind);
}

void Detach(SE::SceneRuntime& scene, Selection target, DetachedEntity& out)
{
    switch (target.kind)
    {
    case Kind::PointLight: out.light     = scene.RemovePointLight(target.index); break;
    case Kind::SpotLight:  out.spotLight = scene.RemoveSpotLight(target.index); break;
    case Kind::Emitter:    out.emitter = scene.RemoveParticleEmitter(target.index); break;
    case Kind::Object:     out.object  = scene.RemoveSceneObject(target.index); break;
    case Kind::Mesh:       out.mesh    = scene.RemoveMesh(target.index); break;
    case Kind::Empty:      out.empty   = scene.RemoveEmpty(target.index); break;
    case Kind::Decal:      out.decal   = scene.RemoveDecal(target.index); break;
    case Kind::Actor:      out.actor   = scene.RemoveActor(target.index); break;
    case Kind::ReflectionProbe:
    {
        auto& probes = scene.ReflectionProbeDescs();
        if (target.index < 0 || target.index >= static_cast<int>(probes.size()))
            break;
        out.probe = probes[target.index];
        probes.erase(probes.begin() + target.index);
        scene.RecaptureReflectionProbes();
        break;
    }
    default: break;
    }
}

void Attach(SE::SceneRuntime& scene, Selection target, DetachedEntity& in)
{
    switch (target.kind)
    {
    case Kind::PointLight: scene.InsertPointLight(target.index, in.light); break;
    case Kind::SpotLight:  scene.InsertSpotLight(target.index, in.spotLight); break;
    case Kind::Emitter:    scene.InsertParticleEmitter(target.index, std::move(in.emitter)); break;
    case Kind::Object:     scene.InsertSceneObject(target.index, std::move(in.object)); break;
    case Kind::Mesh:       scene.InsertMesh(target.index, std::move(in.mesh)); break;
    case Kind::Empty:      scene.InsertEmpty(target.index, std::move(in.empty)); break;
    case Kind::Decal:      scene.InsertDecal(target.index, std::move(in.decal)); break;
    case Kind::Actor:      scene.InsertActor(target.index, in.actor); break;
    case Kind::ReflectionProbe:
    {
        auto& probes = scene.ReflectionProbeDescs();
        const int index = std::clamp(target.index, 0, static_cast<int>(probes.size()));
        probes.insert(probes.begin() + index, in.probe);
        scene.RecaptureReflectionProbes();
        break;
    }
    default: break;
    }
}

// Appends a copy of source; returns its index or -1.
int DuplicateEntity(SE::SceneRuntime& scene, Selection source)
{
    switch (source.kind)
    {
    case Kind::PointLight: return scene.DuplicatePointLight(source.index);
    case Kind::SpotLight:  return scene.DuplicateSpotLight(source.index);
    case Kind::Mesh:       return scene.DuplicateMesh(source.index);
    case Kind::Object:     return scene.DuplicateSceneObject(source.index);
    case Kind::Emitter:    return scene.DuplicateParticleEmitter(source.index);
    case Kind::Empty:      return scene.DuplicateEmpty(source.index);
    case Kind::Decal:      return scene.DuplicateDecal(source.index);
    case Kind::Actor:      return scene.DuplicateActor(source.index);
    case Kind::ReflectionProbe:
    {
        auto& probes = scene.ReflectionProbeDescs();
        if (source.index < 0 || source.index >= static_cast<int>(probes.size()) ||
            static_cast<int>(probes.size()) >= k_maxReflectionProbes)
            return -1;
        const SE::SceneDescriptor::ReflectionProbeDesc copy = probes[source.index];
        probes.push_back(copy);
        scene.RecaptureReflectionProbes();
        return static_cast<int>(probes.size()) - 1;
    }
    default: return -1;
    }
}

} // namespace

int EntityCount(const SE::SceneRuntime& scene, Selection::Kind kind)
{
    switch (kind)
    {
    case Kind::World:
    case Kind::Camera:
    case Kind::Sun:             return scene.HasScene() ? 1 : 0;
    case Kind::SpotLight:       return static_cast<int>(scene.spotLights.size());
    case Kind::PointLight:      return scene.lights.numLights;
    case Kind::Mesh:            return static_cast<int>(scene.loadedMeshes.size());
    case Kind::Object:          return static_cast<int>(scene.sceneObjects.size());
    case Kind::Emitter:         return static_cast<int>(scene.particleSystems.size());
    case Kind::Empty:           return static_cast<int>(scene.emptyEntities.size());
    case Kind::Decal:           return static_cast<int>(scene.decals.size());
    case Kind::Actor:           return static_cast<int>(scene.actors.size());
    case Kind::ReflectionProbe: return static_cast<int>(scene.ReflectionProbeDescs().size());
    default:                    return 0;
    }
}

bool IsSpawnedActor(const SE::SceneRuntime& scene, const Selection& entity)
{
    return (entity.kind == Kind::Actor || entity.kind == Kind::ActorPart) &&
           InRange(scene, entity) && scene.actors[entity.index].spawned;
}

bool IsStructural(const SE::SceneRuntime& scene, const Selection& entity)
{
    return IsStructuralKind(entity.kind) && InRange(scene, entity) &&
           !IsSpawnedActor(scene, entity);
}

int AddReflectionProbe(SE::SceneRuntime& scene, const DirectX::XMFLOAT3& position)
{
    auto& probes = scene.ReflectionProbeDescs();
    if (static_cast<int>(probes.size()) >= k_maxReflectionProbes)
        return -1;
    SE::SceneDescriptor::ReflectionProbeDesc probe;
    probe.position      = { position.x, position.y, position.z };
    probe.extents       = { k_probeHalfExtent, k_probeHalfExtent, k_probeHalfExtent };
    probe.blendDistance = k_probeBlendDistance;
    probes.push_back(probe);
    scene.RecaptureReflectionProbes();
    return static_cast<int>(probes.size()) - 1;
}

void PushSpawnUndo(SE::SceneRuntime& scene, UndoStack& undo, SelectionSet& sel,
                   Selection spawned, const char* label)
{
    if (!IsStructuralKind(spawned.kind))
        return;
    auto slot = std::make_shared<DetachedEntity>();
    SelectionSet* selection = &sel;
    undo.Push({ label,
                [&scene, selection, spawned, slot] {
                    Detach(scene, spawned, *slot);
                    selection->OnRemoved(spawned);
                },
                [&scene, selection, spawned, slot] {
                    Attach(scene, spawned, *slot);
                    selection->OnInserted(spawned);
                    selection->Set(spawned);
                } });
}

bool DeleteSelection(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo)
{
    std::vector<Selection> selected; // selection order, primary last
    for (const Selection& s : sel.Items())
        if (IsStructural(scene, s))
            selected.push_back(s);
    if (selected.empty())
        return false;

    // Descending index per kind, so each removal leaves the next index valid;
    // undo walks the list backwards, reinserting in ascending order.
    std::vector<Selection> removed = selected;
    std::sort(removed.begin(), removed.end(), [](const Selection& a, const Selection& b) {
        return a.kind != b.kind ? a.kind < b.kind : a.index > b.index;
    });
    auto slots = std::make_shared<std::vector<DetachedEntity>>(removed.size());
    for (size_t i = 0; i < removed.size(); ++i)
        Detach(scene, removed[i], (*slots)[i]);
    sel.Clear();

    SelectionSet* selection = &sel;
    undo.Push({ "Delete",
                [&scene, selection, removed, selected, slots] {
                    for (size_t i = removed.size(); i-- > 0;)
                    {
                        Attach(scene, removed[i], (*slots)[i]);
                        selection->OnInserted(removed[i]);
                    }
                    for (const Selection& s : selected)
                        selection->Add(s);
                },
                [&scene, selection, removed, slots] {
                    for (size_t i = 0; i < removed.size(); ++i)
                    {
                        Detach(scene, removed[i], (*slots)[i]);
                        selection->OnRemoved(removed[i]);
                    }
                } });
    return true;
}

bool DuplicateSelection(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo)
{
    const std::vector<Selection> sources = sel.Items();
    std::vector<Selection> copies; // creation order: ascending index per kind
    copies.reserve(sources.size());
    for (const Selection& s : sources)
    {
        if (!IsStructural(scene, s))
            continue;
        const int index = DuplicateEntity(scene, s);
        if (index >= 0)
            copies.push_back({ s.kind, index });
    }
    if (copies.empty())
        return false;

    sel.Clear();
    for (const Selection& c : copies)
        sel.Add(c);

    auto slots = std::make_shared<std::vector<DetachedEntity>>(copies.size());
    SelectionSet* selection = &sel;
    undo.Push({ "Duplicate",
                [&scene, selection, copies, sources, slots] {
                    for (size_t i = copies.size(); i-- > 0;)
                    {
                        Detach(scene, copies[i], (*slots)[i]);
                        selection->OnRemoved(copies[i]);
                    }
                    for (const Selection& s : sources)
                        selection->Add(s);
                },
                [&scene, selection, copies, slots] {
                    for (size_t i = 0; i < copies.size(); ++i)
                    {
                        Attach(scene, copies[i], (*slots)[i]);
                        selection->OnInserted(copies[i]);
                    }
                    selection->Clear();
                    for (const Selection& c : copies)
                        selection->Add(c);
                } });
    return true;
}

bool HasVisibilityToggle(const SE::SceneRuntime& scene, const Selection& entity)
{
    switch (entity.kind)
    {
    case Kind::PointLight:
    case Kind::SpotLight:
    case Kind::Mesh:
    case Kind::Object:
    case Kind::Decal:
        return InRange(scene, entity);
    case Kind::Emitter:
        return InRange(scene, entity) && scene.particleSystems[entity.index] != nullptr;
    case Kind::Actor:
        return InRange(scene, entity) && scene.actors[entity.index].entity != nullptr;
    case Kind::ActorPart:
    {
        if (!InRange(scene, entity))
            return false;
        const auto& part = scene.actors[entity.index].parts[entity.part];
        return part.transform != nullptr && part.transform->GetOwner() != nullptr;
    }
    default:
        return false;
    }
}

bool IsEntityVisible(const SE::SceneRuntime& scene, const Selection& entity)
{
    if (!HasVisibilityToggle(scene, entity))
        return true;
    switch (entity.kind)
    {
    case Kind::PointLight: return scene.lights.lights[entity.index].enabled;
    case Kind::SpotLight:  return scene.spotLights[entity.index].enabled;
    case Kind::Mesh:       return scene.loadedMeshes[entity.index].visible;
    case Kind::Object:     return scene.sceneObjects[entity.index].visible;
    case Kind::Decal:      return scene.decals[entity.index].visible;
    case Kind::Emitter:    return scene.particleSystems[entity.index]->enabled;
    case Kind::Actor:      return scene.actors[entity.index].entity->active;
    case Kind::ActorPart:  return scene.actors[entity.index].parts[entity.part].transform->GetOwner()->active;
    default:               return true;
    }
}

void SetEntityVisible(SE::SceneRuntime& scene, const Selection& entity, bool visible)
{
    if (!HasVisibilityToggle(scene, entity))
        return;
    switch (entity.kind)
    {
    case Kind::PointLight: scene.lights.lights[entity.index].enabled = visible; break;
    case Kind::SpotLight:  scene.spotLights[entity.index].enabled = visible; break;
    case Kind::Mesh:       scene.loadedMeshes[entity.index].visible = visible; break;
    case Kind::Object:     scene.sceneObjects[entity.index].visible = visible; break;
    case Kind::Decal:      scene.decals[entity.index].visible = visible; break;
    case Kind::Emitter:    scene.particleSystems[entity.index]->enabled = visible; break;
    case Kind::Actor:      scene.SetEntityActive(*scene.actors[entity.index].entity, visible); break;
    case Kind::ActorPart:
        scene.SetEntityActive(*scene.actors[entity.index].parts[entity.part].transform->GetOwner(), visible);
        break;
    default: break;
    }
}

void HideSelection(SE::SceneRuntime& scene, const SelectionSet& sel)
{
    for (const Selection& s : sel.Items())
        SetEntityVisible(scene, s, false);
}

void UnhideAll(SE::SceneRuntime& scene)
{
    for (Kind kind : { Kind::PointLight, Kind::SpotLight, Kind::Mesh, Kind::Object, Kind::Emitter,
                       Kind::Actor, Kind::Decal })
    {
        const int count = EntityCount(scene, kind);
        for (int i = 0; i < count; ++i)
            SetEntityVisible(scene, { kind, i }, true);
    }
    for (int i = 0; i < static_cast<int>(scene.actors.size()); ++i)
    {
        const int parts = static_cast<int>(scene.actors[i].parts.size());
        for (int p = 0; p < parts; ++p)
            SetEntityVisible(scene, { Kind::ActorPart, i, p }, true);
    }
}

void SelectAll(const SE::SceneRuntime& scene, SelectionSet& sel)
{
    const Selection primary = sel.Primary();
    sel.Clear();
    for (Kind kind : { Kind::Sun, Kind::SpotLight, Kind::PointLight, Kind::Mesh, Kind::Object,
                       Kind::Emitter, Kind::Empty, Kind::Actor, Kind::ReflectionProbe, Kind::Decal })
    {
        const int count = EntityCount(scene, kind);
        for (int i = 0; i < count; ++i)
            sel.Add({ kind, i });
    }
    if (sel.Contains(primary))
        sel.Add(primary); // keep the gizmo pivot
}

void SelectAllOfKind(const SE::SceneRuntime& scene, SelectionSet& sel, Selection::Kind kind)
{
    if (kind == Kind::None || kind == Kind::ActorPart)
        return;
    const Selection primary = sel.Primary();
    sel.Clear();
    const int count = EntityCount(scene, kind);
    for (int i = 0; i < count; ++i)
        sel.Add({ kind, i });
    if (sel.Contains(primary))
        sel.Add(primary);
}

} // namespace Editor
