#include "EditorGizmo.h"
#include "EditorEntityOps.h"

#include "Engine/Scene/SceneRuntime.h"
#include <ImGuizmo.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <memory>

using namespace DirectX;

namespace Editor {

namespace {

using Kind = Selection::Kind;

constexpr float k_minProbeExtent  = 0.05f;
constexpr float k_pointHalfExtent = 0.25f; // world box of point targets (lights, emitters, empties)
// A decal projects through the unit cube [-0.5, 0.5]^3 under its transform.
const SE::AABB k_decalBox = SE::AABB::FromCenterExtents({ 0.0f, 0.0f, 0.0f }, { 0.5f, 0.5f, 0.5f });
constexpr float k_floorProbeLift  = 0.01f; // floor rays start this far above the entity's bottom

bool operator==(const XMFLOAT3& a, const XMFLOAT3& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool SameTransform(const TransformSnapshot& a, const TransformSnapshot& b)
{
    return a.position == b.position && a.euler == b.euler && a.scale == b.scale;
}

bool InRange(int index, size_t count)
{
    return index >= 0 && index < static_cast<int>(count);
}

// (pitch, yaw, 0) in degrees turning +Z onto dir; the AlignSelectionWithView
// convention, matching XMMatrixRotationRollPitchYaw.
XMFLOAT3 EulerFromDirection(const XMFLOAT3& dir)
{
    const float horizontal = std::sqrt(dir.x * dir.x + dir.z * dir.z);
    return { XMConvertToDegrees(std::atan2(-dir.y, horizontal)),
             XMConvertToDegrees(std::atan2(dir.x, dir.z)), 0.0f };
}

XMFLOAT3 DirectionFromEuler(const XMFLOAT3& euler)
{
    const float pitch = XMConvertToRadians(euler.x);
    const float yaw   = XMConvertToRadians(euler.y);
    return { std::cos(pitch) * std::sin(yaw), -std::sin(pitch), std::cos(pitch) * std::cos(yaw) };
}

XMMATRIX EulerRotation(const XMFLOAT3& euler)
{
    return XMMatrixRotationRollPitchYaw(XMConvertToRadians(euler.x), XMConvertToRadians(euler.y),
                                        XMConvertToRadians(euler.z));
}

void SnapshotToMatrix(const TransformSnapshot& s, XMFLOAT4X4& out)
{
    XMStoreFloat4x4(&out, XMMatrixScaling(s.scale.x, s.scale.y, s.scale.z) * EulerRotation(s.euler) *
                              XMMatrixTranslation(s.position.x, s.position.y, s.position.z));
}

// Inverts XMMatrixRotationRollPitchYaw (pitch/yaw/roll in degrees) for an
// orthonormal rotation in r's upper 3x3.
XMFLOAT3 EulerFromRotation(const XMFLOAT4X4& r)
{
    // R = Rz(roll) * Rx(pitch) * Ry(yaw) (row-vector convention):
    //   r[2][1] = -sin(pitch), r[2][0] = cos(pitch)sin(yaw),
    //   r[2][2] = cos(pitch)cos(yaw), r[0][1] = sin(roll)cos(pitch),
    //   r[1][1] = cos(roll)cos(pitch)
    const float pitch = std::asin(std::clamp(-r.m[2][1], -1.0f, 1.0f));
    float yaw, roll;
    if (std::fabs(std::cos(pitch)) > 1e-4f)
    {
        yaw  = std::atan2(r.m[2][0], r.m[2][2]);
        roll = std::atan2(r.m[0][1], r.m[1][1]);
    }
    else // gimbal lock: fold roll into yaw
    {
        yaw  = std::atan2(-r.m[0][2], r.m[0][0]);
        roll = 0.0f;
    }
    return { XMConvertToDegrees(pitch), XMConvertToDegrees(yaw), XMConvertToDegrees(roll) };
}

// Splits an SRT matrix into translation, rotation (normalized rows) and per-axis scale.
void Decompose(const XMFLOAT4X4& m, XMFLOAT3& position, XMFLOAT4X4& rotation, XMFLOAT3& scale)
{
    position = { m.m[3][0], m.m[3][1], m.m[3][2] };
    float len[3];
    XMStoreFloat4x4(&rotation, XMMatrixIdentity());
    for (int i = 0; i < 3; ++i)
    {
        len[i] = std::sqrt(m.m[i][0] * m.m[i][0] + m.m[i][1] * m.m[i][1] + m.m[i][2] * m.m[i][2]);
        if (len[i] > 1e-6f)
            for (int j = 0; j < 3; ++j)
                rotation.m[i][j] = m.m[i][j] / len[i];
    }
    scale = { len[0], len[1], len[2] };
}

float Ratio(float now, float start)
{
    return std::fabs(start) > 1e-6f ? now / start : 1.0f;
}

TransformSnapshot WorldSnapshot(const SE::TransformComponent& t)
{
    XMFLOAT4X4 worldMat;
    XMStoreFloat4x4(&worldMat, t.GetWorldMatrix());
    TransformSnapshot snap;
    XMFLOAT4X4 rot;
    Decompose(worldMat, snap.position, rot, snap.scale);
    snap.euler = EulerFromRotation(rot);
    return snap;
}

void SyncActorPartTransform(SE::SceneRuntime::LoadedActor& actor, SE::SceneRuntime::ActorPart& part)
{
    if (!part.transform)
        return;
    const auto& t = *part.transform;
    part.def.transform.position        = { t.position.x, t.position.y, t.position.z };
    part.def.transform.rotationDegrees = { t.eulerDeg.x, t.eulerDeg.y, t.eulerDeg.z };
    part.def.transform.scale           = { t.scale.x, t.scale.y, t.scale.z };
    if (!actor.def.components.is_object())
        actor.def.components = nlohmann::json::object();
    nlohmann::json& comp = actor.def.components[part.def.name];
    if (!comp.is_object())
        comp = nlohmann::json::object();
    comp["position"] = { t.position.x, t.position.y, t.position.z };
    comp["rotation"] = { t.eulerDeg.x, t.eulerDeg.y, t.eulerDeg.z };
    comp["scale"]    = { t.scale.x, t.scale.y, t.scale.z };
}

// One entity's transform before and after an edit.
struct TransformChange
{
    Selection         sel;
    TransformSnapshot before;
    TransformSnapshot after;
};

void ApplyChanges(SE::SceneRuntime& scene, const std::vector<TransformChange>& changes, bool after)
{
    bool probe = false;
    for (const TransformChange& c : changes)
    {
        ApplyTransform(scene, c.sel, after ? c.after : c.before);
        probe |= c.sel.kind == Kind::ReflectionProbe;
    }
    if (probe)
        scene.RecaptureReflectionProbes();
}

UndoStack::Entry MakeTransformEntry(SE::SceneRuntime& scene, const char* label,
                                    std::vector<TransformChange> changes)
{
    auto shared = std::make_shared<const std::vector<TransformChange>>(std::move(changes));
    return { label,
             [&scene, shared] { ApplyChanges(scene, *shared, false); },
             [&scene, shared] { ApplyChanges(scene, *shared, true); } };
}

} // namespace

// --- Transform snapshot (undo) ------------------------------------------------

bool HasFullTransform(Selection::Kind kind)
{
    return kind == Kind::Mesh || kind == Kind::Empty || kind == Kind::Decal || kind == Kind::Actor ||
           kind == Kind::ActorPart;
}

bool SupportsGizmoOp(Selection::Kind kind, GizmoOp op)
{
    switch (op)
    {
    case GizmoOp::Translate:
        return HasFullTransform(kind) || kind == Kind::PointLight || kind == Kind::SpotLight ||
               kind == Kind::Emitter || kind == Kind::Object || kind == Kind::ReflectionProbe;
    case GizmoOp::Rotate:
        return HasFullTransform(kind) || kind == Kind::SpotLight;
    case GizmoOp::Scale:
        return HasFullTransform(kind) || kind == Kind::ReflectionProbe;
    default:
        return false;
    }
}

bool CaptureTransform(SE::SceneRuntime& scene, const Selection& sel, TransformSnapshot& out)
{
    out = TransformSnapshot{};
    const SE::TransformComponent* t = nullptr;
    switch (sel.kind)
    {
    case Kind::Mesh:
        if (!InRange(sel.index, scene.loadedMeshes.size())) return false;
        t = scene.loadedMeshes[sel.index].transform;
        break;
    case Kind::Empty:
        if (!InRange(sel.index, scene.emptyEntities.size())) return false;
        t = scene.emptyEntities[sel.index].transform;
        break;
    case Kind::Decal:
        if (!InRange(sel.index, scene.decals.size())) return false;
        t = scene.decals[sel.index].transform;
        break;
    case Kind::Actor:
        if (!InRange(sel.index, scene.actors.size())) return false;
        t = scene.actors[sel.index].transform;
        break;
    case Kind::ActorPart:
    {
        if (!InRange(sel.index, scene.actors.size())) return false;
        const auto& parts = scene.actors[sel.index].parts;
        if (!InRange(sel.part, parts.size()) || !parts[sel.part].transform) return false;
        out = WorldSnapshot(*parts[sel.part].transform);
        return true;
    }
    case Kind::PointLight:
        if (sel.index < 0 || sel.index >= scene.lights.numLights) return false;
        out.position = scene.lights.lights[sel.index].position;
        return true;
    case Kind::SpotLight:
    {
        if (!InRange(sel.index, scene.spotLights.size())) return false;
        const SE::SpotLight& light = scene.spotLights[sel.index];
        out.position = light.position;
        out.euler    = EulerFromDirection(light.direction);
        return true;
    }
    case Kind::Emitter:
        if (!InRange(sel.index, scene.particleSystems.size()) || !scene.particleSystems[sel.index])
            return false;
        out.position = scene.particleSystems[sel.index]->config.position;
        return true;
    case Kind::Object:
    {
        if (!InRange(sel.index, scene.sceneObjects.size())) return false;
        const auto& p = scene.sceneObjects[sel.index].def.position;
        out.position = { p[0], p[1], p[2] };
        return true;
    }
    case Kind::ReflectionProbe:
    {
        const auto& probes = scene.ReflectionProbeDescs();
        if (!InRange(sel.index, probes.size())) return false;
        const auto& probe = probes[sel.index];
        out.position = { probe.position[0], probe.position[1], probe.position[2] };
        out.scale    = { probe.extents[0], probe.extents[1], probe.extents[2] };
        return true;
    }
    default:
        return false;
    }
    if (!t)
        return false;
    out = { t->position, t->eulerDeg, t->scale };
    return true;
}

void ApplyTransform(SE::SceneRuntime& scene, const Selection& sel, const TransformSnapshot& s)
{
    switch (sel.kind)
    {
    case Kind::Mesh:
    {
        if (!InRange(sel.index, scene.loadedMeshes.size())) return;
        auto& loaded = scene.loadedMeshes[sel.index];
        if (!loaded.transform) return;
        loaded.transform->position = s.position;
        loaded.transform->eulerDeg = s.euler;
        loaded.transform->scale    = s.scale;
        loaded.def.position = { s.position.x, s.position.y, s.position.z };
        loaded.def.rotation = { s.euler.x, s.euler.y, s.euler.z };
        loaded.def.scale    = { s.scale.x, s.scale.y, s.scale.z };
        return;
    }
    case Kind::Empty:
    {
        if (!InRange(sel.index, scene.emptyEntities.size())) return;
        auto& empty = scene.emptyEntities[sel.index];
        if (!empty.transform) return;
        empty.transform->position = s.position;
        empty.transform->eulerDeg = s.euler;
        empty.transform->scale    = s.scale;
        empty.def.position = { s.position.x, s.position.y, s.position.z };
        empty.def.rotation = { s.euler.x, s.euler.y, s.euler.z };
        empty.def.scale    = { s.scale.x, s.scale.y, s.scale.z };
        return;
    }
    case Kind::Decal:
    {
        if (!InRange(sel.index, scene.decals.size())) return;
        auto& decal = scene.decals[sel.index];
        if (!decal.transform) return;
        decal.transform->position = s.position;
        decal.transform->eulerDeg = s.euler;
        decal.transform->scale    = s.scale;
        decal.def.position = { s.position.x, s.position.y, s.position.z };
        decal.def.rotation = { s.euler.x, s.euler.y, s.euler.z };
        decal.def.scale    = { s.scale.x, s.scale.y, s.scale.z };
        return;
    }
    case Kind::Actor:
    {
        if (!InRange(sel.index, scene.actors.size())) return;
        auto* t = scene.actors[sel.index].transform;
        if (!t) return;
        t->position = s.position;
        t->eulerDeg = s.euler;
        t->scale    = s.scale;
        return;
    }
    case Kind::ActorPart:
    {
        if (!InRange(sel.index, scene.actors.size())) return;
        auto& actor = scene.actors[sel.index];
        if (!InRange(sel.part, actor.parts.size()) || !actor.parts[sel.part].transform) return;
        auto& part = actor.parts[sel.part];
        const XMMATRIX parentMat = actor.transform ? actor.transform->GetWorldMatrix() : XMMatrixIdentity();
        const XMMATRIX invParent = XMMatrixInverse(nullptr, parentMat);
        const TransformSnapshot beforeWorld = WorldSnapshot(*part.transform);
        if (s.euler == beforeWorld.euler && s.scale == beforeWorld.scale)
        {
            const XMVECTOR deltaWorld = XMVectorSubtract(XMLoadFloat3(&s.position),
                                                         XMLoadFloat3(&beforeWorld.position));
            const XMVECTOR localPos = XMVectorAdd(XMLoadFloat3(&part.transform->position),
                                                  XMVector3TransformNormal(deltaWorld, invParent));
            XMStoreFloat3(&part.transform->position, localPos);
        }
        else
        {
            XMFLOAT4X4 worldMatF;
            SnapshotToMatrix(s, worldMatF);
            XMFLOAT4X4 localMatF;
            XMStoreFloat4x4(&localMatF, XMLoadFloat4x4(&worldMatF) * invParent);
            XMFLOAT3 localPos, localScale;
            XMFLOAT4X4 localRot;
            Decompose(localMatF, localPos, localRot, localScale);
            part.transform->position = localPos;
            part.transform->eulerDeg = EulerFromRotation(localRot);
            part.transform->scale    = localScale;
        }
        SyncActorPartTransform(actor, part);
        return;
    }
    case Kind::PointLight:
        if (sel.index < 0 || sel.index >= scene.lights.numLights) return;
        scene.lights.lights[sel.index].position = s.position;
        return;
    case Kind::SpotLight:
    {
        if (!InRange(sel.index, scene.spotLights.size())) return;
        SE::SpotLight& light = scene.spotLights[sel.index];
        light.position = s.position;
        // Position-only edits keep the authored direction bit-exact.
        const XMFLOAT3 current = EulerFromDirection(light.direction);
        if (current.x != s.euler.x || current.y != s.euler.y)
            light.direction = DirectionFromEuler(s.euler);
        return;
    }
    case Kind::Emitter:
        if (!InRange(sel.index, scene.particleSystems.size()) || !scene.particleSystems[sel.index])
            return;
        scene.particleSystems[sel.index]->config.position = s.position;
        return;
    case Kind::Object:
        if (!InRange(sel.index, scene.sceneObjects.size())) return;
        scene.sceneObjects[sel.index].def.position = { s.position.x, s.position.y, s.position.z };
        return;
    case Kind::ReflectionProbe:
    {
        auto& probes = scene.ReflectionProbeDescs();
        if (!InRange(sel.index, probes.size())) return;
        auto& probe = probes[sel.index];
        probe.position = { s.position.x, s.position.y, s.position.z };
        probe.extents  = { (std::max)(std::fabs(s.scale.x), k_minProbeExtent),
                           (std::max)(std::fabs(s.scale.y), k_minProbeExtent),
                           (std::max)(std::fabs(s.scale.z), k_minProbeExtent) };
        return;
    }
    default:
        return;
    }
}

void PushTransformUndo(SE::SceneRuntime& scene, UndoStack& undo, Selection sel,
                       const TransformSnapshot& before, const TransformSnapshot& after)
{
    if (SameTransform(before, after))
        return;
    if (sel.kind == Kind::ReflectionProbe) // the edit is final once recorded
        scene.RecaptureReflectionProbes();
    undo.Push(MakeTransformEntry(scene, "Transform", { { sel, before, after } }));
}

bool BringSelectionToView(SE::SceneRuntime& scene, const SelectionSet& sel,
                          UndoStack& undo, const XMFLOAT3& position)
{
    const Selection primary = sel.Primary();
    TransformSnapshot pivot;
    if (!CaptureTransform(scene, primary, pivot))
        return false;
    const XMFLOAT3 delta = { position.x - pivot.position.x, position.y - pivot.position.y,
                             position.z - pivot.position.z };

    std::vector<TransformChange> changes;
    for (const Selection& s : sel.Items())
    {
        TransformChange c{ s };
        if (!CaptureTransform(scene, s, c.before))
            continue;
        c.after = c.before;
        if (s == primary)
            c.after.position = position;
        else
            c.after.position = { c.before.position.x + delta.x, c.before.position.y + delta.y,
                                 c.before.position.z + delta.z };
        if (!SameTransform(c.before, c.after))
            changes.push_back(c);
    }
    if (changes.empty())
        return true;
    ApplyChanges(scene, changes, true);
    undo.Push(MakeTransformEntry(scene, "Bring to View", std::move(changes)));
    return true;
}

bool AlignSelectionWithView(SE::SceneRuntime& scene, const Selection& sel,
                            UndoStack& undo, const XMFLOAT3& eye,
                            const XMFLOAT3& forward)
{
    TransformSnapshot before;
    if (!CaptureTransform(scene, sel, before))
        return false;

    XMFLOAT3 dir;
    XMStoreFloat3(&dir, XMVector3Normalize(XMLoadFloat3(&forward)));

    TransformSnapshot after = before;
    after.position = eye;
    if (SupportsGizmoOp(sel.kind, GizmoOp::Rotate))
        after.euler = EulerFromDirection(dir);
    if (SameTransform(before, after))
        return true;
    std::vector<TransformChange> changes = { { sel, before, after } };
    ApplyChanges(scene, changes, true);
    undo.Push(MakeTransformEntry(scene, "Align with View", std::move(changes)));
    return true;
}

namespace {

// --- Bounds ----------------------------------------------------------------------

// Grows [wmin, wmax] by the 8 corners of box transformed by world.
void AccumulateBox(const SE::AABB& b, FXMMATRIX world, XMVECTOR& wmin, XMVECTOR& wmax)
{
    for (int i = 0; i < 8; ++i)
    {
        XMVECTOR corner = XMVectorSet((i & 1) ? b.max.x : b.min.x,
                                      (i & 2) ? b.max.y : b.min.y,
                                      (i & 4) ? b.max.z : b.min.z, 1.0f);
        corner = XMVector3TransformCoord(corner, world);
        wmin = XMVectorMin(wmin, corner);
        wmax = XMVectorMax(wmax, corner);
    }
}

bool AccumulateMesh(const SE::Mesh* mesh, const SE::TransformComponent* transform,
                    XMVECTOR& wmin, XMVECTOR& wmax)
{
    if (!mesh || !transform || !mesh->GetBounds().IsValid())
        return false;
    AccumulateBox(mesh->GetBounds(), transform->GetWorldMatrix(), wmin, wmax);
    return true;
}

SE::AABB ObjectBox(const SE::SceneDescriptor::SceneObject& d)
{
    using Type = SE::SceneDescriptor::SceneObject::Type;
    const XMFLOAT3 center = { d.position[0], d.position[1], d.position[2] };
    return d.type == Type::Sphere
        ? SE::AABB::FromCenterExtents(center, { d.radius, d.radius, d.radius })
        : SE::AABB::FromCenterExtents(center, { d.halfSizeX, 0.05f, d.halfSizeZ });
}

// World AABB of the entity's geometry (mesh and actor parts, shapes, probe
// box). False for point targets and entities without geometry.
bool ExtentBounds(SE::SceneRuntime& scene, const Selection& sel, XMFLOAT3& outMin, XMFLOAT3& outMax)
{
    XMVECTOR wmin = XMVectorReplicate(FLT_MAX), wmax = XMVectorReplicate(-FLT_MAX);
    bool any = false;
    switch (sel.kind)
    {
    case Kind::Mesh:
        if (InRange(sel.index, scene.loadedMeshes.size()))
        {
            const auto& loaded = scene.loadedMeshes[sel.index];
            any = AccumulateMesh(loaded.mesh.get(), loaded.transform, wmin, wmax);
        }
        break;
    case Kind::Actor:
        if (InRange(sel.index, scene.actors.size()))
            for (const auto& part : scene.actors[sel.index].parts)
                any |= AccumulateMesh(part.mesh.get(), part.transform, wmin, wmax);
        break;
    case Kind::ActorPart:
        if (InRange(sel.index, scene.actors.size()) &&
            InRange(sel.part, scene.actors[sel.index].parts.size()))
        {
            const auto& part = scene.actors[sel.index].parts[sel.part];
            any = AccumulateMesh(part.mesh.get(), part.transform, wmin, wmax);
        }
        break;
    case Kind::Decal:
        if (InRange(sel.index, scene.decals.size()) && scene.decals[sel.index].transform)
        {
            AccumulateBox(k_decalBox, scene.decals[sel.index].transform->GetWorldMatrix(), wmin, wmax);
            any = true;
        }
        break;
    case Kind::Object:
        if (InRange(sel.index, scene.sceneObjects.size()))
        {
            const SE::AABB box = ObjectBox(scene.sceneObjects[sel.index].def);
            outMin = box.min;
            outMax = box.max;
            return true;
        }
        return false;
    case Kind::ReflectionProbe:
    {
        const auto& probes = scene.ReflectionProbeDescs();
        if (!InRange(sel.index, probes.size()))
            return false;
        const auto& p = probes[sel.index];
        outMin = { p.position[0] - p.extents[0], p.position[1] - p.extents[1], p.position[2] - p.extents[2] };
        outMax = { p.position[0] + p.extents[0], p.position[1] + p.extents[1], p.position[2] + p.extents[2] };
        return true;
    }
    default:
        return false;
    }
    if (!any)
        return false;
    XMStoreFloat3(&outMin, wmin);
    XMStoreFloat3(&outMax, wmax);
    return true;
}

// --- Picking ---------------------------------------------------------------------

struct PickRay
{
    XMVECTOR origin;
    XMVECTOR dir; // normalized, world space
};

// Unjittered: picking must match what the gizmo and icons draw.
XMMATRIX ViewProj(const SE::SceneRuntime& scene, float aspect)
{
    return scene.camera->GetViewMatrix() * scene.camera->GetProjectionMatrix(aspect);
}

bool ValidRect(const SE::SceneRuntime& scene, ImVec2 imageMin, ImVec2 imageMax)
{
    return scene.HasScene() && imageMax.x - imageMin.x > 0.0f && imageMax.y - imageMin.y > 0.0f;
}

PickRay BuildPickRay(SE::SceneRuntime& scene, ImVec2 imageMin, ImVec2 imageMax,
                     ImVec2 mousePos)
{
    const float w = imageMax.x - imageMin.x;
    const float h = imageMax.y - imageMin.y;
    const float ndcX = ((mousePos.x - imageMin.x) / w) * 2.0f - 1.0f;
    const float ndcY = 1.0f - ((mousePos.y - imageMin.y) / h) * 2.0f;

    const XMMATRIX invVP = XMMatrixInverse(nullptr, ViewProj(scene, w / h));
    XMVECTOR pNear = XMVector3TransformCoord(XMVectorSet(ndcX, ndcY, 1.0f, 1.0f), invVP);
    XMVECTOR pFar  = XMVector3TransformCoord(XMVectorSet(ndcX, ndcY, 0.0f, 1.0f), invVP);
    return { pNear, XMVector3Normalize(XMVectorSubtract(pFar, pNear)) };
}

// tOut is the entry distance (0 when the origin is inside); tExitOut the exit.
bool RayAABB(XMVECTOR origin, XMVECTOR dir, const SE::AABB& box, float& tOut,
             float* tExitOut = nullptr)
{
    const float ro[3] = { XMVectorGetX(origin), XMVectorGetY(origin), XMVectorGetZ(origin) };
    const float rd[3] = { XMVectorGetX(dir),    XMVectorGetY(dir),    XMVectorGetZ(dir) };
    const float bmin[3] = { box.min.x, box.min.y, box.min.z };
    const float bmax[3] = { box.max.x, box.max.y, box.max.z };

    float tMin = 0.0f, tMax = FLT_MAX;
    for (int i = 0; i < 3; ++i)
    {
        if (std::fabs(rd[i]) < 1e-8f)
        {
            if (ro[i] < bmin[i] || ro[i] > bmax[i])
                return false;
            continue;
        }
        float t1 = (bmin[i] - ro[i]) / rd[i];
        float t2 = (bmax[i] - ro[i]) / rd[i];
        if (t1 > t2) std::swap(t1, t2);
        tMin = (std::max)(tMin, t1);
        tMax = (std::min)(tMax, t2);
        if (tMin > tMax)
            return false;
    }
    tOut = tMin;
    if (tExitOut)
        *tExitOut = tMax;
    return true;
}

// World-space hit distance for box in transform's local space, or FLT_MAX on
// miss. With insideUsesExit, a ray starting inside the box scores the exit
// distance (level geometry around the camera stays a fallback hit);
// otherwise it misses.
float HitDistanceLocalBox(const PickRay& ray, const SE::AABB& box, const SE::TransformComponent& transform,
                          bool insideUsesExit)
{
    XMMATRIX world    = transform.GetWorldMatrix();
    XMMATRIX invWorld = XMMatrixInverse(nullptr, world);
    XMVECTOR lo = XMVector3TransformCoord(ray.origin, invWorld);
    XMVECTOR ld = XMVector3TransformNormal(ray.dir, invWorld);
    float t, tExit;
    if (!RayAABB(lo, ld, box, t, &tExit))
        return FLT_MAX;
    if (t <= 0.0f)
    {
        if (!insideUsesExit)
            return FLT_MAX;
        t = tExit;
    }
    XMVECTOR hitWorld = XMVector3TransformCoord(XMVectorAdd(lo, XMVectorScale(ld, t)), world);
    return XMVectorGetX(XMVector3Length(XMVectorSubtract(hitWorld, ray.origin)));
}

// Mesh hit tested in mesh-local space against the mesh AABB.
float HitDistanceMesh(const PickRay& ray, const SE::Mesh* mesh, const SE::TransformComponent* transform,
                      bool insideUsesExit = true)
{
    if (!mesh || !transform || !mesh->GetBounds().IsValid())
        return FLT_MAX;
    return HitDistanceLocalBox(ray, mesh->GetBounds(), *transform, insideUsesExit);
}

// Nearest hit over an actor's mesh parts; actors without meshes pick through
// a proxy box at the root, like point lights.
float HitDistanceActor(const PickRay& ray, const SE::SceneRuntime::LoadedActor& actor)
{
    float best = FLT_MAX;
    bool hasMesh = false;
    for (const auto& part : actor.parts)
        if (part.mesh)
        {
            hasMesh = true;
            best = (std::min)(best, HitDistanceMesh(ray, part.mesh.get(), part.transform));
        }
    if (!hasMesh && actor.transform)
    {
        XMFLOAT3 p;
        XMStoreFloat3(&p, actor.transform->GetWorldMatrix().r[3]);
        float t;
        if (RayAABB(ray.origin, ray.dir, SE::AABB::FromCenterExtents(p, { 0.5f, 0.5f, 0.5f }), t))
            best = t;
    }
    return best;
}

float HitDistanceObject(const PickRay& ray, const SE::SceneRuntime::LoadedObject& lo)
{
    float t;
    return RayAABB(ray.origin, ray.dir, ObjectBox(lo.def), t) ? t : FLT_MAX;
}

// Level meshes drawn in the viewport: hidden ones are skipped, and
// collider-only ones show (as wireframe) only with Show Colliders on.
bool MeshPickable(const SE::SceneRuntime& scene, int index)
{
    const auto& loaded = scene.loadedMeshes[index];
    if (!IsEntityVisible(scene, { Kind::Mesh, index }))
        return false;
    return loaded.def.visible || (scene.showColliders && loaded.collider);
}

// Projects world points through viewProj into the image rect.
struct ScreenProjector
{
    XMMATRIX viewProj;
    ImVec2   imageMin;
    float    width;
    float    height;

    static constexpr float k_minW = 1e-4f; // in front of the eye

    ImVec2 ToScreen(float ndcX, float ndcY) const
    {
        return { imageMin.x + (ndcX * 0.5f + 0.5f) * width,
                 imageMin.y + (0.5f - ndcY * 0.5f) * height };
    }

    bool Point(const XMFLOAT3& p, ImVec2& out) const
    {
        XMFLOAT4 clip;
        XMStoreFloat4(&clip, XMVector4Transform(XMVectorSet(p.x, p.y, p.z, 1.0f), viewProj));
        if (clip.w <= k_minW)
            return false;
        out = ToScreen(clip.x / clip.w, clip.y / clip.w);
        return true;
    }

    // Screen rect of the visible part of the box: the corners in front of the
    // eye plus where box edges cross the near limit.
    bool Box(const XMFLOAT3& bmin, const XMFLOAT3& bmax, ImVec2& outMin, ImVec2& outMax) const
    {
        static constexpr int k_edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
                                                { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
                                                { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
        XMFLOAT4 clip[8];
        for (int i = 0; i < 8; ++i)
        {
            const XMVECTOR corner = XMVectorSet((i & 1) ? bmax.x : bmin.x, (i & 2) ? bmax.y : bmin.y,
                                                (i & 4) ? bmax.z : bmin.z, 1.0f);
            XMStoreFloat4(&clip[i], XMVector4Transform(corner, viewProj));
        }
        float minX = FLT_MAX, minY = FLT_MAX, maxX = -FLT_MAX, maxY = -FLT_MAX;
        bool any = false;
        auto include = [&](float x, float y, float w) {
            const float nx = x / w, ny = y / w;
            minX = (std::min)(minX, nx); maxX = (std::max)(maxX, nx);
            minY = (std::min)(minY, ny); maxY = (std::max)(maxY, ny);
            any = true;
        };
        for (const XMFLOAT4& c : clip)
            if (c.w > k_minW)
                include(c.x, c.y, c.w);
        for (const auto& e : k_edges)
        {
            const XMFLOAT4& a = clip[e[0]];
            const XMFLOAT4& b = clip[e[1]];
            if ((a.w > k_minW) == (b.w > k_minW))
                continue;
            const float t = (k_minW - a.w) / (b.w - a.w);
            include(a.x + t * (b.x - a.x), a.y + t * (b.y - a.y), k_minW);
        }
        if (!any)
            return false;
        outMin = ToScreen(minX, maxY);
        outMax = ToScreen(maxX, minY);
        return true;
    }
};

// --- Gizmo drag ------------------------------------------------------------------

struct DragItem
{
    Selection         sel;
    TransformSnapshot before;
};

struct DragState
{
    bool       active     = false;
    bool       duplicated = false; // Alt+drag: the Duplicate undo entry is ours to amend
    GizmoOp    op         = GizmoOp::None;
    XMFLOAT4X4 matrix     = {};    // gizmo matrix carried through the drag
    // The primary's pose when the drag started: pivot, rotation, scale.
    XMFLOAT3   pivot      = {};
    XMFLOAT4X4 rotation   = {};
    XMFLOAT3   scale      = {};
    std::vector<DragItem> items;  // every selected entity with a transform
};
DragState s_drag;

float SnapStep(GizmoOp op, const GizmoSettings& settings)
{
    switch (op)
    {
    case GizmoOp::Translate: return settings.translationSnap ? settings.translationStep : 0.0f;
    case GizmoOp::Rotate: return settings.rotationSnap ? settings.rotationStep : 0.0f;
    case GizmoOp::Scale: return settings.scaleSnap ? settings.scaleStep : 0.0f;
    default: return 0.0f;
    }
}

// The requested operation when any selected entity supports it (the others
// follow the pivot), else Translate.
GizmoOp DisplayedOp(const SelectionSet& sel, GizmoOp op)
{
    for (const Selection& s : sel.Items())
        if (SupportsGizmoOp(s.kind, op))
            return op;
    return GizmoOp::Translate;
}

// Runs ImGuizmo over the viewport rect and returns true when the matrix
// was modified this frame.
bool RunManipulate(SE::SceneRuntime& scene, GizmoOp op, const GizmoSettings& settings,
                   ImVec2 imageMin, ImVec2 imageMax, XMFLOAT4X4& matrix)
{
    ImGuizmo::SetOrthographic(scene.camera->orthographic);
    ImGuizmo::SetDrawlist();
    const float w = imageMax.x - imageMin.x;
    const float h = imageMax.y - imageMin.y;
    ImGuizmo::SetRect(imageMin.x, imageMin.y, w, h);

    // Unjittered matrices; jittered ones make the gizmo shimmer under TAA/FSR.
    XMFLOAT4X4 view, proj;
    XMStoreFloat4x4(&view, scene.camera->GetViewMatrix());
    XMStoreFloat4x4(&proj, scene.camera->GetProjectionMatrix(w / h));
    // Ordinary depth: ImGuizmo tells by it what is behind the camera.
    proj._33 = proj._34 - proj._33;
    proj._43 = proj._44 - proj._43;

    const ImGuizmo::OPERATION operation =
        op == GizmoOp::Rotate ? ImGuizmo::ROTATE :
        op == GizmoOp::Scale  ? ImGuizmo::SCALE  : ImGuizmo::TRANSLATE;
    const ImGuizmo::MODE mode = settings.localSpace ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
    const float step = SnapStep(op, settings);
    const float snap[3] = { step, step, step };
    return ImGuizmo::Manipulate(&view.m[0][0], &proj.m[0][0], operation, mode,
                                &matrix.m[0][0], nullptr, step > 0.0f ? snap : nullptr);
}

void BeginDrag(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo, GizmoOp op,
               const XMFLOAT4X4& start)
{
    s_drag.active = true;
    s_drag.op     = op;
    s_drag.matrix = start;
    // UE Alt+drag: the copies are manipulated and the originals stay put.
    s_drag.duplicated = ImGui::GetIO().KeyAlt && DuplicateSelection(scene, sel, undo);
    Decompose(start, s_drag.pivot, s_drag.rotation, s_drag.scale);
    s_drag.items.clear();
    for (const Selection& s : sel.Items())
    {
        if (s.kind == Kind::ActorPart && sel.Contains(Kind::Actor, s.index))
            continue; // parent actor drag already transforms child parts
        DragItem item{ s };
        if (CaptureTransform(scene, s, item.before))
            s_drag.items.push_back(item);
    }
}

// Applies the primary's world-space change since the drag started to every
// dragged entity; kinds without rotation or scale only follow the pivot.
void ApplyDrag(SE::SceneRuntime& scene)
{
    XMFLOAT3 pivotNow, scaleNow;
    XMFLOAT4X4 rotationNow;
    Decompose(s_drag.matrix, pivotNow, rotationNow, scaleNow);

    const XMVECTOR pivot0 = XMLoadFloat3(&s_drag.pivot);
    const XMVECTOR pivot1 = XMLoadFloat3(&pivotNow);
    const XMMATRIX r0     = XMLoadFloat4x4(&s_drag.rotation);
    const XMMATRIX r0T    = XMMatrixTranspose(r0);
    // Row vectors: v * r0 * delta = v * rotationNow.
    const XMMATRIX delta  = r0T * XMLoadFloat4x4(&rotationNow);
    const XMVECTOR ratio  = XMVectorSet(Ratio(scaleNow.x, s_drag.scale.x),
                                        Ratio(scaleNow.y, s_drag.scale.y),
                                        Ratio(scaleNow.z, s_drag.scale.z), 0.0f);

    for (const DragItem& item : s_drag.items)
    {
        TransformSnapshot next = item.before;
        const XMVECTOR position = XMLoadFloat3(&item.before.position);
        const XMVECTOR offset   = XMVectorSubtract(position, pivot0);
        switch (s_drag.op)
        {
        case GizmoOp::Rotate:
            XMStoreFloat3(&next.position, XMVectorAdd(pivot1, XMVector3TransformNormal(offset, delta)));
            if (SupportsGizmoOp(item.sel.kind, GizmoOp::Rotate))
            {
                XMFLOAT4X4 rotation;
                XMStoreFloat4x4(&rotation, EulerRotation(item.before.euler) * delta);
                next.euler = EulerFromRotation(rotation);
                if (item.sel.kind == Kind::SpotLight)
                    next.euler.z = 0.0f; // a direction has no roll
            }
            break;
        case GizmoOp::Scale:
        {
            // ImGuizmo scales along the pivot's local axes.
            const XMVECTOR local = XMVectorMultiply(XMVector3TransformNormal(offset, r0T), ratio);
            XMStoreFloat3(&next.position, XMVectorAdd(pivot1, XMVector3TransformNormal(local, r0)));
            if (SupportsGizmoOp(item.sel.kind, GizmoOp::Scale))
                XMStoreFloat3(&next.scale, XMVectorMultiply(XMLoadFloat3(&item.before.scale), ratio));
            break;
        }
        default:
            XMStoreFloat3(&next.position, XMVectorAdd(position, XMVectorSubtract(pivot1, pivot0)));
            break;
        }
        ApplyTransform(scene, item.sel, next);
    }
}

// One undo entry for the whole drag; an Alt+drag folds it into its
// Duplicate entry, or drops the duplicate when nothing moved.
void EndDrag(SE::SceneRuntime& scene, UndoStack& undo)
{
    std::vector<TransformChange> changes;
    bool probe = false;
    for (const DragItem& item : s_drag.items)
    {
        TransformChange c{ item.sel, item.before };
        if (CaptureTransform(scene, item.sel, c.after) && !SameTransform(c.before, c.after))
        {
            probe |= c.sel.kind == Kind::ReflectionProbe;
            changes.push_back(c);
        }
    }
    if (changes.empty())
    {
        if (s_drag.duplicated)
            undo.Revert();
    }
    else
    {
        if (probe)
            scene.RecaptureReflectionProbes();
        UndoStack::Entry entry = MakeTransformEntry(scene, "Transform", std::move(changes));
        if (s_drag.duplicated)
            undo.Amend(std::move(entry));
        else
            undo.Push(std::move(entry));
    }
    s_drag.active     = false;
    s_drag.duplicated = false;
    s_drag.items.clear();
}

} // namespace

bool DrawGizmo(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
               GizmoOp op, const GizmoSettings& settings, ImVec2 imageMin, ImVec2 imageMax)
{
    TransformSnapshot current;
    if (op == GizmoOp::None || !ValidRect(scene, imageMin, imageMax) ||
        !CaptureTransform(scene, sel.Primary(), current))
    {
        if (s_drag.active)
            EndDrag(scene, undo);
        return false;
    }

    const GizmoOp shown = s_drag.active ? s_drag.op : DisplayedOp(sel, op);
    XMFLOAT4X4 matrix;
    if (s_drag.active)
        matrix = s_drag.matrix;
    else
        SnapshotToMatrix(current, matrix);
    const XMFLOAT4X4 start = matrix;

    const bool changed  = RunManipulate(scene, shown, settings, imageMin, imageMax, matrix);
    const bool usingNow = ImGuizmo::IsUsing();
    if (usingNow && !s_drag.active)
        BeginDrag(scene, sel, undo, shown, start);
    if (s_drag.active)
    {
        s_drag.matrix = matrix;
        if (changed)
            ApplyDrag(scene);
        if (!usingNow)
            EndDrag(scene, undo);
    }
    return ImGuizmo::IsOver() || usingNow;
}

bool IsGizmoDragging()
{
    return s_drag.active;
}

// --- Bounds ------------------------------------------------------------------------

bool GetEntityWorldBounds(SE::SceneRuntime& scene, const Selection& sel,
                          XMFLOAT3& outMin, XMFLOAT3& outMax)
{
    TransformSnapshot snap;
    if (!CaptureTransform(scene, sel, snap))
        return false;
    if (ExtentBounds(scene, sel, outMin, outMax))
        return true;
    const XMFLOAT3& p = snap.position;
    outMin = { p.x - k_pointHalfExtent, p.y - k_pointHalfExtent, p.z - k_pointHalfExtent };
    outMax = { p.x + k_pointHalfExtent, p.y + k_pointHalfExtent, p.z + k_pointHalfExtent };
    return true;
}

bool GetSelectionBounds(SE::SceneRuntime& scene, const Selection& sel,
                        XMFLOAT3& outCenter, float& outRadius)
{
    TransformSnapshot snap;
    if (!CaptureTransform(scene, sel, snap))
        return false;
    outCenter = snap.position;
    outRadius = 2.0f; // sensible framing for point targets (lights, emitters)

    XMFLOAT3 bmin, bmax;
    if (ExtentBounds(scene, sel, bmin, bmax))
    {
        const XMVECTOR wmin = XMLoadFloat3(&bmin), wmax = XMLoadFloat3(&bmax);
        XMStoreFloat3(&outCenter, XMVectorScale(XMVectorAdd(wmin, wmax), 0.5f));
        outRadius = 0.5f * XMVectorGetX(XMVector3Length(XMVectorSubtract(wmax, wmin)));
    }
    else if (sel.kind == Kind::Emitter)
    {
        outRadius = (std::max)(scene.particleSystems[sel.index]->config.spawnRadius, 2.0f);
    }
    else if (sel.kind == Kind::ActorPart && InRange(sel.index, scene.actors.size()) &&
             InRange(sel.part, scene.actors[sel.index].parts.size()))
    {
        const auto& part = scene.actors[sel.index].parts[sel.part];
        if (part.def.type == SE::ActorComponentType::ParticleEmitter && part.particles)
            outRadius = (std::max)(part.particles->config.spawnRadius, 2.0f);
        else if (part.def.type == SE::ActorComponentType::PointLight)
            outRadius = (std::max)(part.light.radius * 0.25f, 1.5f);
    }
    outRadius = (std::max)(outRadius, 0.5f);
    return true;
}

bool GetSelectionBounds(SE::SceneRuntime& scene, const SelectionSet& sel,
                        XMFLOAT3& outCenter, float& outRadius)
{
    XMVECTOR wmin = XMVectorReplicate(FLT_MAX), wmax = XMVectorReplicate(-FLT_MAX);
    int count = 0;
    for (const Selection& s : sel.Items())
    {
        XMFLOAT3 center;
        float radius;
        if (!GetSelectionBounds(scene, s, center, radius))
            continue;
        if (count++ == 0)
        {
            outCenter = center;
            outRadius = radius;
        }
        const XMVECTOR c = XMLoadFloat3(&center);
        const XMVECTOR r = XMVectorReplicate(radius);
        wmin = XMVectorMin(wmin, XMVectorSubtract(c, r));
        wmax = XMVectorMax(wmax, XMVectorAdd(c, r));
    }
    if (count <= 1)
        return count == 1;

    // Sphere around the union's centre that encloses every entity's sphere.
    const XMVECTOR center = XMVectorScale(XMVectorAdd(wmin, wmax), 0.5f);
    float radius = 0.0f;
    for (const Selection& s : sel.Items())
    {
        XMFLOAT3 c;
        float r;
        if (GetSelectionBounds(scene, s, c, r))
            radius = (std::max)(radius,
                XMVectorGetX(XMVector3Length(XMVectorSubtract(XMLoadFloat3(&c), center))) + r);
    }
    XMStoreFloat3(&outCenter, center);
    outRadius = radius;
    return true;
}

// --- Floor snapping ------------------------------------------------------------------

namespace {

// A physics hit on the entity itself: an actor's own bodies, or a level
// mesh's own collider, which stays at the pose the mesh was loaded at.
bool IsSelfHit(const SE::SceneRuntime& scene, const Selection& self,
               const SE::PhysicsWorld::RaycastHit& hit)
{
    if (self.kind == Kind::Actor)
    {
        const auto& actor = scene.actors[self.index];
        if (hit.transform && hit.transform == actor.transform)
            return true;
        for (const auto& part : actor.parts)
            if ((hit.body != SE::k_invalidBody && part.body == hit.body) ||
                (hit.transform && hit.transform == part.transform))
                return true;
        return false;
    }
    if (self.kind == Kind::ActorPart && InRange(self.index, scene.actors.size()) &&
        InRange(self.part, scene.actors[self.index].parts.size()))
    {
        const auto& part = scene.actors[self.index].parts[self.part];
        return (hit.body != SE::k_invalidBody && part.body == hit.body) ||
               (hit.transform && hit.transform == part.transform);
    }
    if (self.kind == Kind::Mesh)
    {
        const auto& loaded = scene.loadedMeshes[self.index];
        if (!loaded.collider || !loaded.mesh || !loaded.mesh->GetBounds().IsValid() ||
            hit.kind != SE::PhysicsWorld::RaycastHit::Kind::Mesh)
            return false;
        XMVECTOR wmin = XMVectorReplicate(FLT_MAX), wmax = XMVectorReplicate(-FLT_MAX);
        AccumulateBox(loaded.mesh->GetBounds(), XMLoadFloat4x4(&loaded.colliderWorld), wmin, wmax);
        const XMVECTOR margin = XMVectorReplicate(k_floorProbeLift);
        const XMVECTOR p = XMLoadFloat3(&hit.point);
        return XMVector3InBounds(XMVectorSubtract(p, XMVectorScale(XMVectorAdd(wmin, wmax), 0.5f)),
                                 XMVectorAdd(XMVectorScale(XMVectorSubtract(wmax, wmin), 0.5f), margin));
    }
    return false;
}

// Height of the first surface below base: physics colliders (skipping the
// entity's own), then the tops of other meshes' bounds, then the physics floor.
bool FindFloorBelow(SE::SceneRuntime& scene, const Selection& self, const XMFLOAT3& base, float& outY)
{
    const float startY = base.y + k_floorProbeLift;
    SE::Ray ray;
    ray.origin    = { base.x, startY, base.z };
    ray.direction = { 0.0f, -1.0f, 0.0f };
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        SE::PhysicsWorld::RaycastHit hit;
        if (!scene.physicsWorld.Raycast(ray, hit))
            break;
        if (!IsSelfHit(scene, self, hit))
        {
            outY = hit.point.y;
            return true;
        }
        ray.origin.y = hit.point.y - k_floorProbeLift;
    }

    float best = -FLT_MAX;
    auto consider = [&](const Selection& other) {
        XMFLOAT3 bmin, bmax;
        if (other == self || !ExtentBounds(scene, other, bmin, bmax))
            return;
        if (base.x >= bmin.x && base.x <= bmax.x && base.z >= bmin.z && base.z <= bmax.z &&
            bmax.y <= startY)
            best = (std::max)(best, bmax.y);
    };
    for (int i = 0; i < static_cast<int>(scene.loadedMeshes.size()); ++i)
        if (MeshPickable(scene, i))
            consider({ Kind::Mesh, i });
    for (int i = 0; i < static_cast<int>(scene.actors.size()); ++i)
        consider({ Kind::Actor, i });
    if (best > -FLT_MAX)
    {
        outY = best;
        return true;
    }

    if (scene.floorY < base.y)
    {
        outY = scene.floorY;
        return true;
    }
    return false;
}

} // namespace

bool SnapSelectionToFloor(SE::SceneRuntime& scene, const SelectionSet& sel, UndoStack& undo)
{
    std::vector<TransformChange> changes;
    for (const Selection& s : sel.Items())
    {
        TransformChange c{ s };
        if (!CaptureTransform(scene, s, c.before))
            continue;
        // Geometry rests its bounds' bottom on the floor; point targets
        // (lights, emitters, empties, probe centres) land on it.
        XMFLOAT3 base = c.before.position;
        XMFLOAT3 bmin, bmax;
        if (s.kind != Kind::ReflectionProbe && s.kind != Kind::Decal && ExtentBounds(scene, s, bmin, bmax))
            base = { (bmin.x + bmax.x) * 0.5f, bmin.y, (bmin.z + bmax.z) * 0.5f };
        float floorY;
        if (!FindFloorBelow(scene, s, base, floorY))
            continue;
        c.after = c.before;
        c.after.position.y += floorY - base.y;
        if (!SameTransform(c.before, c.after))
            changes.push_back(c);
    }
    if (changes.empty())
        return false;
    ApplyChanges(scene, changes, true);
    undo.Push(MakeTransformEntry(scene, "Snap to Floor", std::move(changes)));
    return true;
}

// --- Picking ------------------------------------------------------------------------

Selection PickScene(SE::SceneRuntime& scene, ImVec2 imageMin, ImVec2 imageMax,
                    ImVec2 mousePos)
{
    Selection result;
    if (!ValidRect(scene, imageMin, imageMax))
        return result;

    const PickRay ray = BuildPickRay(scene, imageMin, imageMax, mousePos);
    float best = FLT_MAX;
    auto consider = [&](float d, Kind kind, int index) {
        if (d < best)
        {
            best = d;
            result.Set(kind, index);
        }
    };

    for (int i = 0; i < static_cast<int>(scene.loadedMeshes.size()); ++i)
        if (MeshPickable(scene, i))
        {
            const auto& loaded = scene.loadedMeshes[i];
            consider(HitDistanceMesh(ray, loaded.mesh.get(), loaded.transform), Kind::Mesh, i);
        }
    for (int i = 0; i < static_cast<int>(scene.sceneObjects.size()); ++i)
        if (IsEntityVisible(scene, { Kind::Object, i }))
            consider(HitDistanceObject(ray, scene.sceneObjects[i]), Kind::Object, i);
    for (int i = 0; i < static_cast<int>(scene.actors.size()); ++i)
        consider(HitDistanceActor(ray, scene.actors[i]), Kind::Actor, i);
    // Decals pick through their projected box (from outside only) or their icon.
    for (int i = 0; i < static_cast<int>(scene.decals.size()); ++i)
        if (scene.decals[i].transform && IsEntityVisible(scene, { Kind::Decal, i }))
            consider(HitDistanceLocalBox(ray, k_decalBox, *scene.decals[i].transform, false), Kind::Decal, i);

    // Invisible helpers: small proxy boxes for lights and emitters. Probes
    // are picked through their viewport icon instead of their large box.
    auto considerPoint = [&](const XMFLOAT3& p, Kind kind, int index) {
        if (!IsEntityVisible(scene, { kind, index }))
            return;
        float t;
        if (RayAABB(ray.origin, ray.dir, SE::AABB::FromCenterExtents(p, { 0.5f, 0.5f, 0.5f }), t))
            consider(t, kind, index);
    };
    for (int i = 0; i < scene.lights.numLights; ++i)
        considerPoint(scene.lights.lights[i].position, Kind::PointLight, i);
    for (int i = 0; i < static_cast<int>(scene.spotLights.size()); ++i)
        considerPoint(scene.spotLights[i].position, Kind::SpotLight, i);
    for (int i = 0; i < static_cast<int>(scene.particleSystems.size()); ++i)
        if (scene.particleSystems[i])
            considerPoint(scene.particleSystems[i]->config.position, Kind::Emitter, i);
    return result;
}

std::vector<Selection> PickSceneRect(SE::SceneRuntime& scene, ImVec2 imageMin, ImVec2 imageMax,
                                     ImVec2 rectMin, ImVec2 rectMax)
{
    std::vector<Selection> result;
    if (!ValidRect(scene, imageMin, imageMax))
        return result;

    const float w = imageMax.x - imageMin.x;
    const float h = imageMax.y - imageMin.y;
    const ScreenProjector projector{ ViewProj(scene, w / h), imageMin, w, h };
    const ImVec2 lo = { (std::min)(rectMin.x, rectMax.x), (std::min)(rectMin.y, rectMax.y) };
    const ImVec2 hi = { (std::max)(rectMin.x, rectMax.x), (std::max)(rectMin.y, rectMax.y) };

    auto addBounds = [&](Kind kind, int index) {
        const Selection s{ kind, index };
        XMFLOAT3 bmin, bmax;
        ImVec2 smin, smax;
        if (GetEntityWorldBounds(scene, s, bmin, bmax) && projector.Box(bmin, bmax, smin, smax) &&
            smin.x <= hi.x && smax.x >= lo.x && smin.y <= hi.y && smax.y >= lo.y)
            result.push_back(s);
    };
    auto addPoint = [&](Kind kind, int index) {
        const Selection s{ kind, index };
        TransformSnapshot snap;
        ImVec2 p;
        if (IsEntityVisible(scene, s) && CaptureTransform(scene, s, snap) &&
            projector.Point(snap.position, p) &&
            p.x >= lo.x && p.x <= hi.x && p.y >= lo.y && p.y <= hi.y)
            result.push_back(s);
    };

    for (int i = 0; i < static_cast<int>(scene.loadedMeshes.size()); ++i)
        if (MeshPickable(scene, i))
            addBounds(Kind::Mesh, i);
    for (int i = 0; i < static_cast<int>(scene.sceneObjects.size()); ++i)
        if (IsEntityVisible(scene, { Kind::Object, i }))
            addBounds(Kind::Object, i);
    for (int i = 0; i < static_cast<int>(scene.actors.size()); ++i)
        addBounds(Kind::Actor, i);
    for (int i = 0; i < static_cast<int>(scene.decals.size()); ++i)
        if (IsEntityVisible(scene, { Kind::Decal, i }))
            addBounds(Kind::Decal, i);
    for (int i = 0; i < scene.lights.numLights; ++i)
        addPoint(Kind::PointLight, i);
    for (int i = 0; i < static_cast<int>(scene.spotLights.size()); ++i)
        addPoint(Kind::SpotLight, i);
    for (int i = 0; i < static_cast<int>(scene.particleSystems.size()); ++i)
        addPoint(Kind::Emitter, i);
    for (int i = 0; i < static_cast<int>(scene.emptyEntities.size()); ++i)
        addPoint(Kind::Empty, i);
    for (int i = 0; i < static_cast<int>(scene.ReflectionProbeDescs().size()); ++i)
        addPoint(Kind::ReflectionProbe, i);
    return result;
}

bool RaycastViewport(SE::SceneRuntime& scene, ImVec2 imageMin, ImVec2 imageMax,
                     ImVec2 mousePos, XMFLOAT3& outPoint)
{
    if (!ValidRect(scene, imageMin, imageMax))
        return false;
    const PickRay ray = BuildPickRay(scene, imageMin, imageMax, mousePos);

    SE::Ray physicsRay;
    XMStoreFloat3(&physicsRay.origin, ray.origin);
    XMStoreFloat3(&physicsRay.direction, ray.dir);
    SE::PhysicsWorld::RaycastHit hit;
    if (scene.physicsWorld.Raycast(physicsRay, hit))
    {
        outPoint = hit.point;
        return true;
    }

    float best = FLT_MAX;
    for (int i = 0; i < static_cast<int>(scene.loadedMeshes.size()); ++i)
        if (MeshPickable(scene, i))
        {
            const auto& loaded = scene.loadedMeshes[i];
            best = (std::min)(best, HitDistanceMesh(ray, loaded.mesh.get(), loaded.transform, false));
        }
    for (const auto& actor : scene.actors)
        for (const auto& part : actor.parts)
            best = (std::min)(best, HitDistanceMesh(ray, part.mesh.get(), part.transform, false));
    if (best < FLT_MAX)
    {
        XMStoreFloat3(&outPoint, XMVectorAdd(ray.origin, XMVectorScale(ray.dir, best)));
        return true;
    }

    const float dirY = XMVectorGetY(ray.dir);
    if (std::fabs(dirY) < 1e-6f)
        return false;
    const float t = -XMVectorGetY(ray.origin) / dirY;
    if (t <= 0.0f)
        return false;
    XMStoreFloat3(&outPoint, XMVectorAdd(ray.origin, XMVectorScale(ray.dir, t)));
    return true;
}

} // namespace Editor
