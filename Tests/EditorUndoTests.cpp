#include "EditorEntityOps.h"
#include "EditorGizmo.h"
#include "EditorUndo.h"
#include "Engine/Scene/SceneRuntime.h"
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using Kind = Editor::Selection::Kind;

namespace {
void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

// Order-sensitive fingerprints of every structural entity list.
std::string Lights(const SE::SceneRuntime& s)
{
    std::string out;
    for (int i = 0; i < s.lights.numLights; ++i)
        out += s.pointLightDescs[i].name + (s.lightCastsShadow[i] ? "+" : "-") +
               std::to_string(static_cast<int>(s.lights.lights[i].position.x)) + ",";
    return out;
}
std::string Spots(const SE::SceneRuntime& s)
{
    std::string out;
    for (size_t i = 0; i < s.spotLights.size(); ++i)
        out += s.spotLightDescs[i].name + ":" +
               std::to_string(static_cast<int>(s.spotLights[i].position.x)) + ",";
    return out;
}
std::string Objects(const SE::SceneRuntime& s)
{
    std::string out;
    for (const auto& o : s.sceneObjects) out += o.def.name + ",";
    return out;
}
std::string Meshes(const SE::SceneRuntime& s)
{
    std::string out;
    for (const auto& m : s.loadedMeshes) out += m.def.name + ",";
    return out;
}
std::string Emitters(const SE::SceneRuntime& s)
{
    std::string out;
    for (size_t i = 0; i < s.particleSystems.size(); ++i)
        out += s.particleEmitterDescs[i].name + ":" +
               std::to_string(s.selectedParticlePreset[i]) +
               (s.particleSystems[i] ? "" : "!null") + ",";
    return out;
}
std::string All(const SE::SceneRuntime& s)
{
    return Lights(s) + "|" + Spots(s) + "|" + Objects(s) + "|" + Meshes(s) + "|" + Emitters(s);
}

// Three entities of every deletable kind with distinguishable state. GPU
// resources are not needed: emitters are left uninitialized.
void Populate(SE::SceneRuntime& scene)
{
    for (int i = 0; i < 3; ++i)
    {
        const std::string n = std::to_string(i);
        Require(scene.AddPointLight({ static_cast<float>(i), 0.0f, 0.0f }), "add light");
        scene.pointLightDescs[i].name = "L" + n;
        scene.lightCastsShadow[i] = (i == 1);

        Require(scene.AddSpotLight({ static_cast<float>(i), 0.0f, 0.0f }), "add spot light");
        scene.spotLightDescs[i].name = "S" + n;

        SE::SceneRuntime::LoadedObject object;
        object.def.name = "O" + n;
        scene.sceneObjects.push_back(object);

        SE::SceneRuntime::LoadedMesh mesh;
        mesh.def.name = "M" + n;
        scene.loadedMeshes.push_back(mesh);

        scene.particleSystems.push_back(std::make_unique<SE::ParticleSystem>());
        SE::SceneDescriptor::ParticleEmitterDesc desc;
        desc.name = "E" + n;
        scene.particleEmitterDescs.push_back(desc);
        scene.selectedParticlePreset.push_back(10 + i);
    }
}

void TestDeleteUndoRestoresIndices()
{
    SE::SceneRuntime scene;
    Populate(scene);
    const std::string initial = All(scene);
    Editor::UndoStack undo;
    Editor::SelectionSet sel;

    for (Kind kind : { Kind::PointLight, Kind::SpotLight, Kind::Object, Kind::Mesh, Kind::Emitter })
    {
        sel.Set(kind, 1);
        Require(Editor::DeleteSelection(scene, sel, undo), "delete middle entity");
        Require(sel.Empty(), "delete clears selection");
    }
    const std::string deleted = All(scene);
    Require(deleted == "L0-0,L2-2,|S0:0,S2:2,|O0,O2,|M0,M2,|E0:10,E2:12,", "middle entities removed");

    while (undo.CanUndo()) undo.Undo();
    Require(All(scene) == initial, "undo reinserts at original index with full state");
    Require(sel.Primary().Is(Kind::PointLight, 1), "undoing a delete selects the restored entity");

    while (undo.CanRedo()) undo.Redo();
    Require(All(scene) == deleted, "redo deletes the same entities again");
}

// Entries recorded after a structural edit address indices that only exist
// in that state; undoing in order must keep them consistent.
void TestDuplicateAndSpawnRoundTrip()
{
    SE::SceneRuntime scene;
    Populate(scene);
    Editor::UndoStack undo;
    Editor::SelectionSet sel;

    sel.Set(Kind::PointLight, 1);
    Require(Editor::DeleteSelection(scene, sel, undo), "delete L1");
    sel.Set(Kind::PointLight, 0);
    Require(Editor::DuplicateSelection(scene, sel, undo), "duplicate L0");
    Require(sel.IsOnly({ Kind::PointLight, 2 }), "duplicate selects the appended copy");
    Require(Lights(scene) == "L0-0,L2-2,L0-0,", "duplicate appended");

    SE::SceneRuntime::LoadedObject spawned;
    spawned.def.name = "New";
    scene.sceneObjects.push_back(spawned);
    const Editor::Selection added{ Kind::Object, static_cast<int>(scene.sceneObjects.size()) - 1 };
    sel.Set(added);
    Editor::PushSpawnUndo(scene, undo, sel, added, "Add");
    Require(std::string(undo.UndoLabel()) == "Add", "spawn label");

    undo.Undo();
    Require(Objects(scene) == "O0,O1,O2,", "undo spawn removes it");
    Require(sel.Empty(), "undo spawn deselects it");
    undo.Undo();
    Require(Lights(scene) == "L0-0,L2-2,", "undo duplicate removes the copy");
    Require(sel.IsOnly({ Kind::PointLight, 0 }), "undo duplicate reselects the original");
    undo.Undo();
    Require(Lights(scene) == "L0-0,L1+1,L2-2,", "undo delete restores L1 in place");

    undo.Redo();
    undo.Redo();
    undo.Redo();
    Require(Lights(scene) == "L0-0,L2-2,L0-0,", "redo replays delete + duplicate");
    Require(Objects(scene) == "O0,O1,O2,New,", "redo restores the spawned object");
    Require(sel.IsOnly({ Kind::Object, 3 }), "redo spawn selects it");
}

void TestLightCapacityRoundTrip()
{
    SE::SceneRuntime scene;
    while (scene.lights.numLights < 8)
        Require(scene.AddPointLight({ 0.0f, 0.0f, 0.0f }), "fill lights");
    scene.pointLightDescs[0].name = "first";
    Editor::UndoStack undo;
    Editor::SelectionSet sel;
    sel.Set(Kind::PointLight, 0);
    Require(Editor::DeleteSelection(scene, sel, undo), "delete at capacity");
    Require(scene.lights.numLights == 7, "light removed");
    undo.Undo();
    Require(scene.lights.numLights == 8 && scene.pointLightDescs[0].name == "first",
            "undo refills the full light table at the original slot");
}

void TestBringAndAlignWithView()
{
    SE::SceneRuntime scene;
    SE::TransformComponent meshTx;
    meshTx.position = { 1.0f, 2.0f, 3.0f };
    meshTx.eulerDeg = { 10.0f, 20.0f, 30.0f };
    meshTx.scale    = { 2.0f, 2.0f, 2.0f };
    SE::SceneRuntime::LoadedMesh mesh;
    mesh.def.name = "Box";
    mesh.transform = &meshTx;
    scene.loadedMeshes.push_back(mesh);

    Require(scene.AddSpotLight({ 0.0f, 5.0f, 0.0f }), "add spot light for align");
    scene.spotLights[0].direction = { 0.0f, -1.0f, 0.0f };

    Editor::UndoStack undo;
    Editor::Selection meshSel;
    meshSel.Set(Kind::Mesh, 0);
    Editor::SelectionSet meshSet;
    meshSet.Set(meshSel);

    Require(Editor::BringSelectionToView(scene, meshSet, undo, { 10.0f, 4.0f, -5.0f }),
            "bring mesh to view");
    Require(std::fabs(meshTx.position.x - 10.0f) < 0.001f &&
            std::fabs(meshTx.position.y - 4.0f) < 0.001f &&
            std::fabs(meshTx.position.z + 5.0f) < 0.001f,
            "bring moved mesh position");
    Require(std::fabs(meshTx.eulerDeg.y - 20.0f) < 0.001f &&
            std::fabs(meshTx.scale.x - 2.0f) < 0.001f,
            "bring preserved rotation and scale");

    Require(Editor::AlignSelectionWithView(scene, meshSel, undo, { 3.0f, 6.0f, 9.0f }, { 1.0f, 0.0f, 0.0f }),
            "align mesh with view");
    Require(std::fabs(meshTx.position.x - 3.0f) < 0.001f &&
            std::fabs(meshTx.position.y - 6.0f) < 0.001f &&
            std::fabs(meshTx.position.z - 9.0f) < 0.001f,
            "align moved mesh to eye");
    Require(std::fabs(meshTx.eulerDeg.x) < 0.01f &&
            std::fabs(meshTx.eulerDeg.y - 90.0f) < 0.01f &&
            std::fabs(meshTx.eulerDeg.z) < 0.01f,
            "align oriented mesh +Z along +X");

    Editor::Selection spotSel;
    spotSel.Set(Kind::SpotLight, 0);
    Require(Editor::AlignSelectionWithView(scene, spotSel, undo, { 2.0f, 3.0f, 4.0f }, { 0.0f, 0.0f, 1.0f }),
            "align spot light with view");
    Require(std::fabs(scene.spotLights[0].position.x - 2.0f) < 0.001f &&
            std::fabs(scene.spotLights[0].direction.z - 1.0f) < 0.001f,
            "align updated spot light position and direction");

    undo.Undo();
    Require(std::fabs(scene.spotLights[0].position.y - 5.0f) < 0.001f &&
            std::fabs(scene.spotLights[0].direction.y + 1.0f) < 0.001f,
            "undo restored spot light");
    undo.Undo();
    undo.Undo();
    Require(std::fabs(meshTx.position.x - 1.0f) < 0.001f &&
            std::fabs(meshTx.eulerDeg.y - 20.0f) < 0.001f,
            "undo restored mesh");
}

bool Near(float a, float b)
{
    return std::fabs(a - b) < 0.001f;
}

std::string Probes(const SE::SceneRuntime& s)
{
    std::string out;
    for (const auto& p : s.ReflectionProbeDescs())
        out += std::to_string(static_cast<int>(p.position[0])) + ":" +
               std::to_string(static_cast<int>(p.extents[0])) + ",";
    return out;
}

// One entry deletes every selected entity; the selection maintained across
// undo/redo keeps addressing the same entities while indices shift.
void TestMultiDeleteUndoRedo()
{
    SE::SceneRuntime scene;
    Populate(scene);
    const std::string initial = All(scene);
    Editor::UndoStack undo;
    Editor::SelectionSet sel;
    sel.Set(Kind::World); // not structural: ignored
    sel.Add({ Kind::PointLight, 0 });
    sel.Add({ Kind::Object, 2 });
    sel.Add({ Kind::PointLight, 2 });
    sel.Add({ Kind::Mesh, 1 });
    sel.Add({ Kind::SpotLight, 1 });

    Require(Editor::DeleteSelection(scene, sel, undo), "multi delete");
    Require(sel.Empty(), "multi delete clears the selection");
    const std::string deleted = All(scene);
    Require(deleted == "L1+1,|S0:0,S2:2,|O0,O1,|M0,M2,|E0:10,E1:11,E2:12,",
            "every selected structural entity removed");

    sel.Set(Kind::PointLight, 0); // L1 after the delete
    undo.Undo();
    Require(!undo.CanUndo(), "one undo entry for the whole delete");
    Require(All(scene) == initial, "undo reinserts every entity at its original index");
    const std::vector<Editor::Selection> restored = {
        { Kind::PointLight, 1 }, { Kind::PointLight, 0 }, { Kind::Object, 2 },
        { Kind::PointLight, 2 }, { Kind::Mesh, 1 }, { Kind::SpotLight, 1 } };
    Require(sel.Items() == restored,
            "undo shifts the live selection and reselects the restored entities, primary last");

    undo.Redo();
    Require(All(scene) == deleted, "redo deletes the same entities again");
    Require(sel.IsOnly({ Kind::PointLight, 0 }), "redo shifts the surviving selection down");
}

void TestMultiDuplicateUndo()
{
    SE::SceneRuntime scene;
    Populate(scene);
    const std::string initial = All(scene);
    Editor::UndoStack undo;
    Editor::SelectionSet sel;
    sel.Set(Kind::Object, 0);
    sel.Add({ Kind::PointLight, 1 });
    sel.Add({ Kind::SpotLight, 2 });
    const std::vector<Editor::Selection> sources = sel.Items();

    Require(Editor::DuplicateSelection(scene, sel, undo), "multi duplicate");
    Require(Objects(scene) == "O0,O1,O2,O0," && Lights(scene) == "L0-0,L1+1,L2-2,L1+1," &&
            Spots(scene) == "S0:0,S1:1,S2:2,S2:2,",
            "a copy of every selected entity appended");
    const std::vector<Editor::Selection> copies = {
        { Kind::Object, 3 }, { Kind::PointLight, 3 }, { Kind::SpotLight, 3 } };
    Require(sel.Items() == copies, "copies selected, primary copy last");

    undo.Undo();
    Require(!undo.CanUndo(), "one undo entry for the whole duplicate");
    Require(All(scene) == initial, "undo removes every copy");
    Require(sel.Items() == sources, "undo reselects the originals");

    undo.Redo();
    Require(Objects(scene) == "O0,O1,O2,O0," && sel.Items() == copies, "redo restores the copies");
}

void TestReflectionProbeUndo()
{
    SE::SceneRuntime scene;
    Editor::UndoStack undo;
    Editor::SelectionSet sel;

    const int index = Editor::AddReflectionProbe(scene, { 1.0f, 2.0f, 3.0f });
    Require(index == 0 && Probes(scene) == "1:4,", "probe added with 4 m half extents");
    const Editor::Selection probe{ Kind::ReflectionProbe, index };
    sel.Set(probe);
    Editor::PushSpawnUndo(scene, undo, sel, probe, "Add Reflection Probe");
    Require(Editor::IsStructural(scene, probe), "probes are structural");
    Require(Editor::SupportsGizmoOp(Kind::ReflectionProbe, Editor::GizmoOp::Scale) &&
            !Editor::SupportsGizmoOp(Kind::ReflectionProbe, Editor::GizmoOp::Rotate),
            "probes translate and scale");

    Editor::TransformSnapshot before;
    Require(Editor::CaptureTransform(scene, probe, before), "capture probe");
    Require(Near(before.position.y, 2.0f) && Near(before.scale.z, 4.0f),
            "probe snapshot: position and half extents");
    Editor::TransformSnapshot after = before;
    after.position.x = 5.0f;
    after.scale = { 2.0f, 3.0f, -1.0f };
    Editor::ApplyTransform(scene, probe, after);
    Editor::PushTransformUndo(scene, undo, probe, before, after);
    Require(Probes(scene) == "5:2," && Near(scene.ReflectionProbeDescs()[0].extents[2], 1.0f),
            "scale writes positive half extents");

    Require(Editor::DuplicateSelection(scene, sel, undo), "duplicate probe");
    Require(Probes(scene) == "5:2,5:2," && sel.IsOnly({ Kind::ReflectionProbe, 1 }),
            "probe copy appended and selected");
    sel.Set(probe);
    Require(Editor::DeleteSelection(scene, sel, undo), "delete probe");
    Require(Probes(scene) == "5:2,", "probe removed");

    undo.Undo();
    Require(Probes(scene) == "5:2,5:2," && sel.IsOnly(probe), "undo delete reinserts the probe");
    undo.Undo();
    Require(Probes(scene) == "5:2,", "undo duplicate removes the copy");
    undo.Undo();
    Require(Probes(scene) == "1:4,", "undo transform restores position and extents");
    undo.Undo();
    Require(Probes(scene).empty(), "undo add removes the probe");
    while (undo.CanRedo()) undo.Redo();
    Require(Probes(scene) == "5:2,", "redo replays add, transform, duplicate and delete");

    while (Editor::AddReflectionProbe(scene, { 0.0f, 0.0f, 0.0f }) >= 0) {}
    Require(scene.ReflectionProbeDescs().size() == 8, "probes cap at the 8 the renderer captures");
}

void TestSpotLightEulerRoundTrip()
{
    SE::SceneRuntime scene;
    Require(scene.AddSpotLight({ 0.0f, 4.0f, 0.0f }), "add spot light");
    const Editor::Selection spot{ Kind::SpotLight, 0 };
    Require(Editor::SupportsGizmoOp(Kind::SpotLight, Editor::GizmoOp::Rotate) &&
            !Editor::SupportsGizmoOp(Kind::SpotLight, Editor::GizmoOp::Scale) &&
            !Editor::SupportsGizmoOp(Kind::PointLight, Editor::GizmoOp::Rotate),
            "spot lights rotate, point lights do not");

    const float len = std::sqrt(0.3f * 0.3f + 0.5f * 0.5f + 0.8f * 0.8f);
    scene.spotLights[0].direction = { 0.3f / len, -0.5f / len, 0.8f / len };
    const DirectX::XMFLOAT3 authored = scene.spotLights[0].direction;
    Editor::TransformSnapshot a;
    Require(Editor::CaptureTransform(scene, spot, a) && a.euler.z == 0.0f, "capture spot rotation");
    Editor::ApplyTransform(scene, spot, a);
    const DirectX::XMFLOAT3& d = scene.spotLights[0].direction;
    Require(d.x == authored.x && d.y == authored.y && d.z == authored.z,
            "applying the captured rotation keeps the direction exact");

    a.euler = { 30.0f, -120.0f, 0.0f };
    Editor::ApplyTransform(scene, spot, a);
    Require(Near(scene.spotLights[0].direction.y, -0.5f), "pitch 30 aims the light 30 degrees down");
    Editor::TransformSnapshot b, c;
    Require(Editor::CaptureTransform(scene, spot, b) && Near(b.euler.x, 30.0f) &&
            Near(b.euler.y, -120.0f) && b.euler.z == 0.0f,
            "capture recovers pitch and yaw");
    Editor::ApplyTransform(scene, spot, b);
    Require(Editor::CaptureTransform(scene, spot, c) && c.euler.x == b.euler.x && c.euler.y == b.euler.y,
            "capture -> apply -> capture is stable");

    scene.spotLights[0].direction = { 0.0f, -1.0f, 0.0f };
    Require(Editor::CaptureTransform(scene, spot, a) && Near(a.euler.x, 90.0f), "straight down is pitch 90");
    Editor::ApplyTransform(scene, spot, a);
    Require(scene.spotLights[0].direction.y == -1.0f && scene.spotLights[0].direction.x == 0.0f,
            "straight down survives a round trip");
}

void TestSnapBringAndVisibility()
{
    SE::SceneRuntime scene;
    scene.floorY = 0.0f;
    Require(scene.AddPointLight({ 1.0f, 5.0f, 0.0f }), "add light");
    SE::SceneRuntime::LoadedObject ball;
    ball.def.type = SE::SceneDescriptor::SceneObject::Type::Sphere;
    ball.def.radius = 1.0f;
    ball.def.position = { 3.0f, 5.0f, 0.0f };
    scene.sceneObjects.push_back(ball);
    const auto& light = scene.lights.lights[0].position;
    const auto& ballPos = scene.sceneObjects[0].def.position;

    Editor::UndoStack undo;
    Editor::SelectionSet sel;
    sel.Set(Kind::PointLight, 0);
    sel.Add({ Kind::Object, 0 });

    Require(Editor::SnapSelectionToFloor(scene, sel, undo), "snap selection to floor");
    Require(Near(light.y, 0.0f) && Near(ballPos[1], 1.0f),
            "point targets land on the floor, shapes rest their bottom on it");
    undo.Undo();
    Require(!undo.CanUndo() && Near(light.y, 5.0f) && Near(ballPos[1], 5.0f),
            "one undo entry restores every snapped entity");

    Require(Editor::BringSelectionToView(scene, sel, undo, { 10.0f, 2.0f, 10.0f }), "bring selection");
    Require(Near(ballPos[0], 10.0f) && Near(ballPos[1], 2.0f) && Near(ballPos[2], 10.0f) &&
            Near(light.x, 8.0f) && Near(light.y, 2.0f) && Near(light.z, 10.0f),
            "the primary lands on the point, the others keep their offset");
    undo.Undo();
    Require(Near(ballPos[0], 3.0f) && Near(light.x, 1.0f), "undo bring");

    Editor::HideSelection(scene, sel);
    Require(!Editor::IsEntityVisible(scene, { Kind::PointLight, 0 }) &&
            !Editor::IsEntityVisible(scene, { Kind::Object, 0 }), "hide selection");
    Require(!Editor::HasVisibilityToggle(scene, { Kind::ReflectionProbe, 0 }) &&
            Editor::IsEntityVisible(scene, { Kind::Empty, 0 }), "entities without a toggle report visible");
    Editor::UnhideAll(scene);
    Require(Editor::IsEntityVisible(scene, { Kind::PointLight, 0 }) &&
            Editor::IsEntityVisible(scene, { Kind::Object, 0 }), "unhide all");

    Editor::SelectAll(scene, sel);
    Require(sel.Count() == 2 && sel.Primary().Is(Kind::Object, 0), "select all keeps the primary last");
}

// Alt+drag folds its transform into the Duplicate entry, or reverts it.
void TestAmendAndRevert()
{
    std::string trace;
    Editor::UndoStack undo;
    undo.Push({ "Duplicate", [&trace] { trace += "-dup"; }, [&trace] { trace += "+dup"; } });
    undo.Amend({ "Transform", [&trace] { trace += "-move"; }, [&trace] { trace += "+move"; } });
    Require(std::string(undo.UndoLabel()) == "Duplicate", "amend keeps the entry's label");
    undo.Undo();
    Require(trace == "-move-dup" && !undo.CanUndo(), "one step undoes the move, then the duplicate");
    undo.Redo();
    Require(trace == "-move-dup+dup+move", "redo duplicates, then moves");
    undo.Revert();
    Require(!undo.CanUndo() && !undo.CanRedo(), "revert leaves no redo step");
}

void TestActorPartSelectionAndTransform()
{
    Editor::SelectionSet sel;
    sel.Set(Kind::ActorPart, 0, 1);
    sel.Add({ Kind::ActorPart, 2, 0 });
    sel.OnRemoved({ Kind::Actor, 0 });
    Require(sel.Count() == 1 && sel.Primary().Is(Kind::ActorPart, 1, 0),
            "removing actor 0 drops its parts and shifts later actors' parts");
    sel.OnInserted({ Kind::Actor, 1 });
    Require(sel.Primary().Is(Kind::ActorPart, 2, 0),
            "inserting actor 1 shifts later actors' parts back up");

    SE::SceneRuntime scene;
    SE::TransformComponent actorRoot;
    actorRoot.position = { 10.0f, 0.0f, -2.0f };
    actorRoot.eulerDeg = { 0.0f, 90.0f, 0.0f };
    SE::TransformComponent partLocal;
    partLocal.position = { 0.0f, 1.5f, 2.0f };
    partLocal.SetParent(&actorRoot);

    SE::SceneRuntime::LoadedActor actor;
    actor.transform = &actorRoot;
    SE::SceneRuntime::ActorPart part;
    part.def.name = "flames";
    part.transform = &partLocal;
    actor.parts.push_back(std::move(part));
    scene.actors.push_back(std::move(actor));

    Editor::TransformSnapshot snap;
    Require(Editor::CaptureTransform(scene, { Kind::ActorPart, 0, 0 }, snap),
            "capture actor part world transform");
    // +Z(2) rotated +90 deg around Y maps to +X(2) -> world = (12, 1.5, -2)
    Require(Near(snap.position.x, 12.0f) && Near(snap.position.y, 1.5f) && Near(snap.position.z, -2.0f),
            "actor part world position includes parent rotation and translation");

    snap.position.y += 1.0f;
    Editor::ApplyTransform(scene, { Kind::ActorPart, 0, 0 }, snap);
    Require(Near(partLocal.position.x, 0.0f) && Near(partLocal.position.y, 2.5f) && Near(partLocal.position.z, 2.0f),
            "translate-only apply updates local position without drifting rotation or scale");
    Require(partLocal.eulerDeg.x == 0.0f && partLocal.eulerDeg.y == 0.0f && partLocal.eulerDeg.z == 0.0f,
            "translate-only apply keeps local rotation bit-exact");
    Require(scene.actors[0].def.components.contains("flames"),
            "apply syncs actor component override json");

    // Clear raw stack pointers before local TransformComponents leave scope.
    scene.actors[0].parts[0].transform = nullptr;
    scene.actors[0].transform = nullptr;
    partLocal.parent = nullptr;
    actorRoot.children.clear();
}
}

int main()
{
    TestDeleteUndoRestoresIndices();
    TestDuplicateAndSpawnRoundTrip();
    TestLightCapacityRoundTrip();
    TestBringAndAlignWithView();
    TestMultiDeleteUndoRedo();
    TestMultiDuplicateUndo();
    TestReflectionProbeUndo();
    TestSpotLightEulerRoundTrip();
    TestSnapBringAndVisibility();
    TestAmendAndRevert();
    TestActorPartSelectionAndTransform();
    std::puts("EditorUndoTests: all eleven groups passed");
    return 0;
}
