#pragma once
#include "Engine/RHI/Rhi.h"
#include <array>
#include <deque>
#include <DirectXMath.h>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "Engine/AI/TrackNav.h"
#include "Engine/AI/AIDriver.h"
#include "Engine/AI/RacingLine.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Physics/CharacterController.h"
#include "Engine/Physics/OBB.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Physics/RigidBodyComponent.h"
#include "Engine/Audio/VehicleSound.h"
#include "Engine/Physics/Vehicle/Vehicle.h"
#include "Engine/Renderer/Bloom.h"
#include "Engine/Renderer/CascadedShadowMap.h"
#include "Engine/Renderer/ContactShadows.h"
#include "Engine/Renderer/DecalRenderer.h"
#include "Engine/Renderer/TireMarkSystem.h"
#include "Engine/Renderer/RacingLineAssist.h"
#include "Engine/Renderer/EnvironmentLighting.h"
#include "Engine/Renderer/FarSunShadow.h"
#include "Engine/Renderer/OcclusionCuller.h"
#include "Engine/Renderer/FSRUpscaler.h"
#include "Engine/Renderer/FXAA.h"
#include "Engine/Renderer/ForwardPipeline.h"
#include "Engine/Renderer/LightEnvironment.h"
#include "Engine/Renderer/LocalShadowAtlas.h"
#include "Engine/Renderer/MotionBlur.h"
#include "Engine/Renderer/ParticleSystem.h"
#include "Engine/Renderer/ShadowMaterial.h"
#include "Engine/Renderer/PathTracer.h"
#include "Engine/Renderer/GlobalIllumination.h"
#include "Engine/Renderer/RayScene.h"
#include "Engine/Renderer/RayReflections.h"
#include "Engine/Renderer/RTAO.h"
#include "Engine/Renderer/ShadowBatcher.h"
#include "Engine/Renderer/MirrorRenderer.h"
#include "Engine/Renderer/CabinOcclusion.h"
#include "Engine/Renderer/DriverRig.h"
#include "Engine/Renderer/VehicleDash.h"
#include "Engine/Renderer/ReflectionProbes.h"
#include "Engine/Renderer/RenderTarget.h"
#include "Engine/Renderer/GTAO.h"
#include "Engine/Core/GraphicsSettings.h"
#include "Engine/Renderer/SSAO.h"
#include "Engine/Renderer/SkyboxRenderer.h"
#include "Engine/Renderer/ProceduralSky.h"
#include "Engine/Renderer/SpotLight.h"
#include "Engine/Renderer/TAA.h"
#include "Engine/Renderer/ToneMap.h"
#include "Engine/Renderer/VolumetricFog.h"
#include "Engine/Scene/Camera/CameraComponent.h"
#include "Engine/Scene/Entity.h"
#include "Engine/Scene/LevelLoadOperation.h"
#include "Engine/Scene/LevelWorld.h"
#include "Engine/Scene/MeshAddOperation.h"
#include "Engine/Scene/SceneDescriptor.h"
#include "Engine/Scene/TransformComponent.h"

namespace SE {

class Renderer;
class InputManager;

// Owns a fully loaded level and everything needed to simulate and render it:
// forward pipeline, lights + shadow maps, post-process chain, physics, and
// particles. Levels load asynchronously and commit transactionally. The final
// tonemapped image lands in the output given to PostProcess, so the same
// runtime drives the game back buffer or an editor viewport render target.
//
// Tunable state is public in the style of the individual effect classes
// (ToneMap, Bloom, ...) so tooling UI can edit it directly.
struct RacingLineJob; // SceneRuntimeRacingLines.cpp
class Traffic;
class SceneExtension;

class SceneRuntime
{
public:
    struct LoadedMesh
    {
        SceneDescriptor::MeshEntry           def;
        AssetHandle<Mesh>                    mesh;
        std::vector<ForwardPipeline::SubMat> materials;
        TransformComponent*                  transform = nullptr;
        bool                                 visible   = true;
        std::vector<ShadowSubMesh>           shadowSubMeshes;
        DirectX::XMFLOAT4X4                  prevWorld = {};
        bool                                 prevWorldValid = false;
        std::shared_ptr<const StaticMeshCollider> collider; // set when def.collision
        DirectX::XMFLOAT4X4                  colliderWorld = {}; // pose the body was added at
    };

    struct LoadedObject
    {
        SceneDescriptor::SceneObject def;
        ForwardPipeline::SubMat      mat;
        bool                         visible = true;
        DirectX::XMFLOAT4X4          prevWorld = {};
        bool                         prevWorldValid = false;
    };

    // An empty entity: its world entity's transform is the source of truth.
    struct LoadedEmpty
    {
        SceneDescriptor::EmptyEntity def;
        TransformComponent*          transform = nullptr;
    };

    // A level decal (`decal` component): its world entity's transform places the
    // projected box (scale = size in metres). Tooling edits def.decal in place;
    // def's position/rotation/scale are refreshed from the transform on save.
    struct LoadedDecal
    {
        SceneDescriptor::DecalEntry def;
        TransformComponent*         transform = nullptr;
        bool                        visible   = true;  // the entity's active flag
        AssetHandle<Texture2D>      albedo;            // def.decal.albedo; null = white
        AssetHandle<Texture2D>      normal;            // def.decal.normal; null = surface normal kept
    };

    // A decal spawned by a script (fox.decal.spawn): not saved, gone on the next
    // scene load. The box is the unit cube under `world`, as for level decals.
    struct RuntimeDecalDesc
    {
        DirectX::XMFLOAT4X4  world = {};
        LevelDecalDefinition decal;
        float                lifetime = 0.0f; // seconds; 0 = until removed
        float                fadeTime = 1.0f; // opacity fades to 0 over the last fadeTime seconds
    };
    static constexpr size_t k_maxRuntimeDecals = 256;

    SceneRuntime();
    ~SceneRuntime();

    bool Init(Renderer& renderer, AssetManager& assets,
              InputManager& input, AudioDevice& audio, uint32_t width, uint32_t height);

    // The project's C++ module, or null: replaces the last one's extension and removes every vehicle, which
    // extensions follow. After Init, not while a scene loads. The module must outlive its use here.
    void SetGameModule(GameModule* module);
    SceneExtension* GetExtension() { return m_extension.get(); }
    Renderer& GetRenderer() { return *m_renderer; }
    AssetManager& GetAssets() { return *m_assets; }

    // Joins the async load worker. Call before the D3D device is released.
    void Shutdown();

    // --- Frame capture ---
    // Makes a run depend only on its frame count and time steps: GPU readbacks and
    // vehicle spawns block instead of finishing some frames later, and FSR 4 starts
    // switched off. Call before loading a scene. Slow.
    void SetDeterministic(bool enabled);
    bool IsDeterministic() const { return m_deterministic; }
    // Restarts everything that carries over between frames (temporal history, jitter,
    // dither, eye adaptation), so the frames that follow do not depend on earlier ones.
    void RestartFrameSequence();
    // The last frame's pre-exposed HDR image, as tone mapping read it.
    RenderTarget& GetSceneColor() { return m_sceneColorIsFsr ? m_fsrOutputRT : m_forwardHDR_RT; }
    float GetPreExposure() const { return m_preExposure; }

    // --- Async scene loading ---
    // levelJson, when non-empty, is FoxLevel JSON text loaded instead of
    // reading scenePath from disk; scenePath stays the scene's identity
    // (editor Play mode loads the unsaved editor state this way).
    void RequestSceneLoad(const std::string& scenePath, std::string levelJson = {});
    // Advances the load state machine; call once per frame before Update().
    // pumpMessages keeps the window responsive while the scene is applied;
    // return false from it to abort the apply. Returns true on the frame the
    // newly applied scene becomes active.
    bool TickSceneLoad(const std::function<bool()>& pumpMessages);
    bool IsLoading() const { return !m_loadingScenePath.empty(); }
    bool HasScene() const { return camera != nullptr; }
    LevelLoadStatus GetLoadStatus() const { return m_levelLoad.GetStatus(); }
    const std::string& GetLoadingScenePath() const { return m_loadingScenePath; }
    // Why the last load failed; empty once another load starts. Unlike
    // sceneLoadError, which the host clears when it has reported it.
    const std::string& GetLastLoadFailure() const { return m_lastLoadFailure; }
    // Called on the main thread when a newly loaded scene is about to replace
    // the current one: every fallible load step has passed and the outgoing
    // scene is still intact (the ScriptSystem runs on_destroy here).
    std::function<void()> onSceneUnloading;

    // --- Per-frame (only when HasScene() and not loading) ---
    void Update(float dt, float totalTime);
    // Vehicle sound from the frame's final camera: call after the scripts'
    // late update. Silent while the last Update had dt 0 (paused).
    void UpdateAudio(float frameDt);
    // Shadow passes + forward PBR pass + particles into the internal HDR RT.
    // width, height: the output PostProcess will be given this frame.
    void Render(uint32_t width, uint32_t height);
    // AO (SSAO or GTAO) -> fog -> FSR/TAA -> bloom -> tonemap (-> FXAA) into all of `output`
    // (display format, State::RenderTarget): the back buffer or an offscreen target.
    void PostProcess(const Rhi::TextureView& output, float frameDt);
    // After PostProcess into the back buffer and before the user interface: hands the frame to frame generation, if on.
    void GenerateFrame();

    // Jittered matrices used for this frame's scene rendering.
    DirectX::XMMATRIX GetView() const { return m_cachedView; }
    DirectX::XMMATRIX GetProj() const { return m_cachedProj; }

    // Smoothed GPU milliseconds per render scope (shadows, planar, mirrors, probes, forward,
    // contact_shadows, ao, fog, temporal, motion_blur, bloom, tonemap), in the order first run.
    const std::vector<Rhi::Device::ScopeTiming>& GetGpuTimings() const;
    // Smoothed GPU milliseconds from the start of the first scope to the end of the last.
    float GetGpuFrameMs() const;
    // Last frame's main-view draws: sun/point/spot shadow passes and the planar
    // reflection pass (the forward pass count is pipeline.GetLastDrawCalls()).
    uint32_t GetShadowDrawCalls() const { return m_shadowDrawCalls; }
    uint32_t GetPlanarDrawCalls() const { return m_planarDrawCalls; }

    void ResetTemporalHistory();
    void RefreshParticlePresets();
    static void ApplyParticleDescToSystem(const SceneDescriptor::ParticleEmitterDesc& d,
                                          ParticleSystem& ps);
    static void SyncParticleDescFromSystem(const ParticleSystem& ps,
                                           SceneDescriptor::ParticleEmitterDesc& d);

    // Stamps live tuning state (lights, post-process, physics, entity defs)
    // back into currentDesc so the edited scene can be serialized.
    void SyncDescriptorFromRuntime();

    // Entity state detached by Remove*. Insert* puts it back at the same index
    // so editor undo can restore removed entities (GPU resources included).
    struct DetachedPointLight
    {
        LightEnvironment::PointLight    light;
        SceneDescriptor::PointLightDesc desc;
        bool                            castShadow = false;
    };
    struct DetachedSpotLight
    {
        SpotLight                      light;
        SceneDescriptor::SpotLightDesc desc;
    };
    struct DetachedEmitter
    {
        std::unique_ptr<ParticleSystem>      system;
        SceneDescriptor::ParticleEmitterDesc desc;
        int                                  preset = -1;
    };

    // Runtime entity add/remove (editor tooling). Add* returns false when the
    // entity cannot be created (light capacity, missing device). Remove*
    // returns an empty state for out-of-range indices; Insert* clamps the
    // index to the current count.
    bool AddPointLight(const DirectX::XMFLOAT3& position);
    DetachedPointLight RemovePointLight(int index);
    bool InsertPointLight(int index, const DetachedPointLight& light);
    bool AddSpotLight(const DirectX::XMFLOAT3& position);
    DetachedSpotLight RemoveSpotLight(int index);
    bool InsertSpotLight(int index, const DetachedSpotLight& light);
    bool AddParticleEmitter(const DirectX::XMFLOAT3& position);
    DetachedEmitter RemoveParticleEmitter(int index);
    void InsertParticleEmitter(int index, DetachedEmitter emitter);
    bool AddSceneObject(SceneDescriptor::SceneObject::Type type,
                        const DirectX::XMFLOAT3& position);
    LoadedObject RemoveSceneObject(int index);
    void InsertSceneObject(int index, LoadedObject object);
    // The mesh's world entity is kept alive, so the returned transform stays
    // valid for a later InsertMesh.
    LoadedMesh RemoveMesh(int index);
    void InsertMesh(int index, LoadedMesh mesh);

    // Appends a copy of the entity at index (same live state, new slot) and
    // returns the new index, or -1 on failure/capacity.
    int DuplicatePointLight(int index);
    int DuplicateSpotLight(int index);
    int DuplicateParticleEmitter(int index);
    int DuplicateSceneObject(int index);
    int DuplicateMesh(int index);
    // Adds an already-uploaded mesh (see MeshAddOperation) as a new entity.
    int AddLoadedMesh(const std::string& path, AssetHandle<Mesh> mesh,
                      std::vector<ForwardPipeline::SubMat> materials,
                      const DirectX::XMFLOAT3& position);
    // Empty entities. Remove keeps the world entity alive (like meshes), so
    // the returned transform stays valid for a later InsertEmpty.
    bool AddEmpty(const DirectX::XMFLOAT3& position);
    LoadedEmpty RemoveEmpty(int index);
    void InsertEmpty(int index, LoadedEmpty empty);
    int DuplicateEmpty(int index);
    // Level decals, managed like empties (Remove keeps the world entity alive).
    // AddDecal places a white 2 x 1 x 2 m decal projecting straight down.
    bool AddDecal(const DirectX::XMFLOAT3& position);
    LoadedDecal RemoveDecal(int index);
    void InsertDecal(int index, LoadedDecal decal);
    int DuplicateDecal(int index);
    // Reloads the decal's albedo/normal from def.decal's paths (after tooling
    // edits them); a path that cannot be loaded leaves that texture null (logged).
    void ReloadDecalTextures(int index);

    // Runtime decals. Spawn returns the decal's id (never 0); past
    // k_maxRuntimeDecals the oldest is replaced. Textures load synchronously.
    uint32_t SpawnDecal(const RuntimeDecalDesc& desc);
    // False when no decal has this id (already expired or removed).
    bool DestroyDecal(uint32_t id);
    void ClearRuntimeDecals();
    size_t RuntimeDecalCount() const { return m_runtimeDecals.size(); }

    // --- Scripted entity state (fox.Entity / fox.Transform) ---
    // Pushes the entity's world position into the runtime state it drives:
    // point light, particle emitter and primitive positions (meshes and
    // empties render from their TransformComponent directly), then recurses
    // into its children. The camera is driven through fox.camera instead.
    void ApplyEntityTransform(const Entity& entity);
    // Sets entity.active and shows/hides what the entity renders (mesh,
    // primitive, point light, particle emitter).
    void SetEntityActive(Entity& entity, bool active);

    // --- Vehicles (spawned on demand, e.g. by scripts; not saved) ---
    // A spot light from the definition's "headlights" or "taillights" list, in vehicle space.
    struct VehicleLightDesc
    {
        DirectX::XMFLOAT3 position   = {};
        DirectX::XMFLOAT3 direction  = { 0.0f, -0.05f, 1.0f };
        DirectX::XMFLOAT3 color      = { 1.0f, 0.98f, 0.95f };
        float             intensity  = 25.0f;
        float             range      = 100.0f;
        float             innerAngle = 14.0f;
        float             outerAngle = 28.0f;
        float             shadowBias = 0.0005f;
        float             volumetricIntensity = 1.0f; // in-scattering in volumetric fog (inverse-square, so far weaker than the surface lighting)
    };
    // An emissive lamp mesh from the definition's "lamps" list (vehicle space, drawn with the
    // chassis): the lens or LED glow of the headlights ("head") or of the tail and brake lights
    // ("tail": the tail light bar, dim with the headlights on and full under braking; "brake":
    // the corner lamps, lit only while braking). The mesh's emissive texture is fully lit at
    // intensity 1; the part is not drawn while its lamp is off.
    enum class VehicleLampRole { Head, Brake, Tail };
    struct VehicleLampDesc
    {
        VehicleLampRole role      = VehicleLampRole::Head;
        std::string     mesh;     // resolved glTF path
        DirectX::XMFLOAT3 color   = { 1.0f, 1.0f, 1.0f }; // linear HDR, multiplies the mesh's emissive texture
        float           intensity = 30.0f; // emissive multiplier at full brightness
        float           offLevel  = 0.0f;  // fraction of `intensity` that stays lit when the lamp's lights are off
    };
    // A flat rear-view or side mirror from the definition's "mirrors" list.
    struct VehicleMirrorDesc
    {
        std::string       name;
        DirectX::XMFLOAT3 position     = {};    // vehicle space
        DirectX::XMFLOAT3 normal       = {};    // unit, vehicle space, faces the driver
        DirectX::XMFLOAT3 aim          = {};    // unit, reflection plane's normal; the normal unless set
        DirectX::XMFLOAT2 size         = {};    // m: width, height
        std::vector<DirectX::XMFLOAT2> outline; // glass corners (right, up) from `position`; empty: the rectangle
        float             reflectivity = 0.9f;  // fraction of the scene's light the glass returns
        uint32_t          resolution   = 512;   // width in pixels of the image it shows
        bool              hideCar      = false; // a camera's screen: its image leaves out the car itself
    };
    // A camera position from the definition's "cameras" block.
    struct VehicleCameraMount
    {
        DirectX::XMFLOAT3 position = {}; // vehicle space
        float             pitch    = 0.0f; // degrees, > 0 = up
        float             fov      = 0.0f; // vertical, degrees; 0 = the script's choice
    };
    struct VehicleMirror
    {
        VehicleMirrorDesc desc;
        RenderTarget      image;                // HDR view from the reflected eye; empty if creation failed
        MirrorFrame       frame = {};           // world placement this frame
        MirrorView        view  = {};           // reflected camera this frame (valid while visible)
        bool              visible = false;      // image rendered this frame: draw the surface
    };
    struct VehiclePart
    {
        AssetHandle<Mesh>                    mesh;
        std::vector<ForwardPipeline::SubMat> materials;
        std::vector<ShadowSubMesh>           shadowSubMeshes;
    };
    struct VehicleInstance
    {
        uint32_t                 id        = 0;
        EntityID                 entity    = 0;
        // AI driver while one drives the car (the vehicle's controller). Declared
        // before `vehicle` so it outlives it.
        std::unique_ptr<AIDriver> driver;
        std::unique_ptr<Vehicle> vehicle;
        std::unique_ptr<VehicleSound> sound; // null without audio or a sound definition
        std::unordered_map<std::string, VehicleCameraMount> cameraMounts; // "driver", "bumper"
        VehicleListenerView      listenerView = VehicleListenerView::Chase; // the camera, while this car is focused
        std::string              definitionPath;          // vehicle.json, keys its racing lines
        bool                     lineAssist = false;      // ground arrows along its optimal line
        int                      trackHint = -1;          // last main-loop segment (TrackPath::Project)
        TransformComponent*      transform = nullptr; // vehicle origin, physics-driven
        std::vector<VehicleMirror> mirrors;
        std::vector<VehicleLightDesc> headlights;
        std::vector<VehicleLightDesc> taillights; // red spots behind the car, lit like the brake lamps
        struct Lamp
        {
            VehicleLampDesc desc;
            VehiclePart     part;
            bool            lit = false; // drawn this frame
        };
        std::vector<Lamp>        lamps;
        bool                     headlightsOn = true;
        bool                     braking      = false; // brake pedal pressed this frame
        // Brightness of the taillight spots: full while braking, dim with the headlights
        // on, off otherwise.
        float BrakeLightLevel() const
        {
            constexpr float k_tailLevel = 0.2f;
            return braking ? 1.0f : (headlightsOn ? k_tailLevel : 0.0f);
        }
        VehiclePart              body;
        VehiclePart              steeringWheel; // optional
        VehiclePart              driverFigure;  // optional; posed by driverRig
        std::unique_ptr<DriverRig> driverRig;
        // The interior: `cockpit` is what the driver's camera sees (loaded once the car is
        // the focused one), `cockpitOutside` what every other camera sees instead. Without
        // an outside interior (cockpitAlways) `cockpit` is drawn for all of them.
        VehiclePart              cockpit;
        VehiclePart              cockpitOutside;
        bool                     cockpitAlways = false;
        std::string              cockpitPath;  // glTF still to load; empty once loaded
        std::unique_ptr<MeshAddOperation> cockpitLoad;
        CabinOcclusion::Desc     cabin; // no volume: the interior is lit like the outside
        bool                     insideView = false; // the camera sits at the driver's eye this frame
        // The live display ("dash"): its texture exists once the car has been seen from inside.
        std::unique_ptr<VehicleDash::Definition> dashDefinition; // until `dash` is created
        std::unique_ptr<VehicleDash> dash;
        LapClock                 lapClock;
        std::array<VehiclePart, VehicleDesc::WheelCount> wheels;   // suspension, steering, spin
        std::array<VehiclePart, VehicleDesc::WheelCount> spindles; // suspension, steering; optional
        std::array<std::unique_ptr<ParticleSystem>, VehicleDesc::WheelCount> tireSmoke;
        std::array<TireMarkSystem::TrailState, VehicleDesc::WheelCount>      tireMarkTrails;
        // Previous chassis and wheel transforms for per-object motion vectors
        // (TAA). Wheel rotation is part of the matrix, so spinning wheels need
        // their own previous pose instead of reusing this frame's.
        DirectX::XMFLOAT4X4 prevChassisWorld = {};
        DirectX::XMFLOAT4X4 prevSteeringWheelLocal = {};
        std::array<DirectX::XMFLOAT4X4, VehicleDesc::WheelCount> prevWheelLocal = {};
        std::array<DirectX::XMFLOAT4X4, VehicleDesc::WheelCount> prevSpindleLocal = {};
        bool                prevChassisValid = false;
        bool                prevWheelsValid  = false;
    };
    static constexpr size_t k_maxVehicleLamps = 4;
    enum class VehicleSpawnState { Idle, Loading, Failed };

    // Queues loading a vehicle definition and its meshes asynchronously; the
    // car appears in `vehicles` (upright, wheels on groundPosition) once its
    // meshes are uploaded. Spawns complete in request order. Returns the
    // vehicle id (0 when the definition is rejected, see GetVehicleSpawnError).
    uint32_t RequestVehicleSpawn(const std::string& vehiclePath,
                                 const DirectX::XMFLOAT3& groundPosition, float yawDeg);
    // Why the last RequestVehicleSpawn returned 0.
    const std::string& GetVehicleSpawnError() const { return m_vehicleSpawnError; }
    // Loading while queued, Failed once its loading failed, Idle when ready or unknown.
    VehicleSpawnState  GetVehicleSpawnState(uint32_t id) const;
    std::string        GetVehicleSpawnError(uint32_t id) const;
    // The ready vehicle with this id, or null (still loading, failed, removed).
    VehicleInstance* FindVehicle(uint32_t id);
    const VehicleInstance* FindVehicle(uint32_t id) const;
    void RemoveVehicles();
    // Removes one vehicle, or cancels its spawn. Unknown ids are ignored. Not
    // from inside a physics step.
    void RemoveVehicle(uint32_t id);
    // Puts the car upright on the ground position, at rest.
    void ResetVehicle(VehicleInstance& vehicle, const DirectX::XMFLOAT3& groundPosition, float yawDeg);

    // --- Physics balls (spawned on demand, e.g. by scripts; not saved) ---
    struct PhysicsBall
    {
        EntityID            entity    = 0;
        TransformComponent* transform = nullptr;
        RigidBodyComponent* body      = nullptr; // mass/friction/velocity edits reach the simulation
        BodyHandle          handle    = k_invalidBody;
        float               radius    = 0.5f;
        // Previous model matrix for per-object motion vectors (TAA).
        DirectX::XMFLOAT4X4 prevWorld = {};
        bool                prevWorldValid = false;
    };
    // Adds a dynamic sphere; it lives until RemoveBalls() or the next scene
    // load. Returns the ball's body, or k_invalidBody on failure.
    BodyHandle SpawnBall(const DirectX::XMFLOAT3& position, float radius,
                         const DirectX::XMFLOAT3& velocity = {});
    void RemoveBalls();

    // --- Actors (fox.actor placements and fox.world.spawn) ---
    // Every part is a child entity of the actor's root entity, so moving the
    // root (or a part) moves what it renders; kinematic colliders follow
    // their part each frame. A dynamic body instead drives the actor root.
    // A part shows (and has its body) while both the root and the part
    // entity are active; SetEntityActive on either refreshes it.
    struct ActorPart
    {
        ActorComponentDefinition def;
        TransformComponent*      transform = nullptr; // the part's child entity
        // mesh
        AssetHandle<Mesh>                    mesh;
        std::vector<ForwardPipeline::SubMat> materials;
        std::vector<ShadowSubMesh>           shadowSubMeshes;
        std::shared_ptr<const StaticMeshCollider> collider; // def.collision
        DirectX::XMFLOAT4X4                  prevWorld = {};
        bool                                 prevWorldValid = false;
        // point_light: position follows the part every frame
        LightEnvironment::PointLight         light;
        // particle_emitter
        std::unique_ptr<ParticleSystem>      particles;
        // Kinematic collider (box, sphere, mesh collision) or the dynamic body.
        BodyHandle                           body = k_invalidBody;
        DirectX::XMFLOAT3                    bodyPosition = {}; // last pose sent to MoveKinematic
        DirectX::XMFLOAT4                    bodyRotation = { 0.0f, 0.0f, 0.0f, 1.0f };
    };
    struct LoadedActor
    {
        SceneDescriptor::ActorEntry def;      // level placement state (+ resolved parts)
        Entity*                     entity    = nullptr;
        TransformComponent*         transform = nullptr;
        std::vector<ActorPart>      parts;
        bool                        spawned   = false; // fox.world.spawn: never saved
        int                         dynamicPart = -1;  // index of the part whose body moves the actor
    };
    // Main-thread lookup of an actor class (path -> components); the
    // ScriptSystem installs it while running. Without it actors have no parts.
    std::function<ResolvedActorClass(const std::string& classPath)> actorClassResolver;

    // Creates an actor at runtime (not saved). Meshes the level did not load
    // are imported synchronously. Returns null when the class does not
    // resolve (logged). def.resolved is filled from cls and def.components.
    LoadedActor* SpawnActor(SceneDescriptor::ActorEntry def, const ResolvedActorClass& cls);
    // Removes the actor, its parts, bodies and entities (and detaches any
    // other entity parented to it).
    void DestroyActor(EntityID root);
    LoadedActor* FindActor(EntityID root);
    const LoadedActor* FindActor(EntityID root) const;
    // The actor and part a part entity belongs to, or null.
    ActorPart* FindActorPart(EntityID partEntity, LoadedActor** actor = nullptr);

    // Editor tooling for placed actors (indices into actors). Each call
    // (re)builds the actor from its placement through actorClassResolver,
    // so it also picks up class edits; entity ids change on every rebuild.
    // Add/Duplicate return the new index, or -1 without a scene.
    int AddActor(const std::string& classPath, const DirectX::XMFLOAT3& position);
    // The placement with the root's current transform (what would be saved).
    SceneDescriptor::ActorEntry ActorPlacement(int index) const;
    SceneDescriptor::ActorEntry RemoveActor(int index);
    void InsertActor(int index, SceneDescriptor::ActorEntry def);
    int DuplicateActor(int index);
    void RebuildActor(int index);
    // Rebuilds the actor's parts from its class after a class edit (hot
    // reload), keeping the root entity, its transform and its scripts. Part
    // entities are replaced. On a class or override error the current parts
    // stay and false is returned (logged).
    bool ReloadActorParts(LoadedActor& actor);

    // Off: Update animates (particles, flicker) but does not step physics,
    // so dynamic actors keep their placement (editor edit mode).
    bool simulatePhysics = true;

    // The project's rendering settings (project.json `graphics`). The host sets them
    // before the first scene load; every scene load applies them to the renderer,
    // replacing whatever scripts changed through fox.graphics.
    GraphicsSettings graphics;

    // Pushes `graphics` into the live renderer (shadows, tone mapping, bloom, motion
    // blur, ambient occlusion, anti-aliasing). Temporal history restarts when the
    // anti-aliasing method changes; auto exposure keeps its adapted value.
    void ApplyGraphicsSettings();

    // Cascaded shadow range in metres; 0 keeps the camera far plane.
    float ShadowDistance() const { return m_shadowDistance; }

    // Re-renders every level reflection probe at the start of the next Render
    // (also done automatically after a level loads).
    void RecaptureReflectionProbes() { m_probesDirty = true; }
    // Level reflection probes (settings.reflectionProbes; the first 8 are
    // captured). Editor tooling edits them in place, then calls
    // RecaptureReflectionProbes once the edit is final.
    std::vector<SceneDescriptor::ReflectionProbeDesc>& ReflectionProbeDescs() { return m_reflectionProbeDescs; }
    const std::vector<SceneDescriptor::ReflectionProbeDesc>& ReflectionProbeDescs() const { return m_reflectionProbeDescs; }

    // Main view depth (standard Z: 0 near, 1 far) at render resolution, written with the
    // jittered projection by Render, in State::ShaderRead.
    const Rhi::TexturePtr& ReadSceneDepth(Rhi::CommandList& commands)
    {
        m_forwardHDR_RT.DepthTo(commands, Rhi::State::ShaderRead);
        return m_forwardHDR_RT.GetDepthTexture();
    }

    // --- Rendering subsystems ---
    SkyboxRenderer           skybox;
    ProceduralSky            proceduralSky;
    SceneDescriptor::SkyMode skyMode      = SceneDescriptor::SkyMode::Procedural;
    float                    skyTurbidity = 1.0f;
    AssetHandle<Texture2D>   environmentTexture;
    AssetHandle<Texture2D>   iblTexture;
    EnvironmentLighting      environmentLighting;
    LightEnvironment       lights;
    ForwardPipeline        pipeline;
    DecalRenderer          decalRenderer;
    TireMarkSystem         tireMarks;
    RacingLineAssist       lineAssist;
    CascadedShadowMap      shadowMap;
    LocalShadowAtlas       localShadowAtlas;
    // Cached sun shadow of the level's meshes past the cascades (settings.farSunShadow).
    FarSunShadow           farSunShadow;
    // Skips main-view submeshes hidden behind others.
    OcclusionCuller        occlusionCuller;
    ContactShadows         contactShadows;
    ToneMap                toneMap;
    Bloom                  bloom;
    // Ambient occlusion: RTAO when it is ray-traced, else the technique.
    enum class AOTechnique { SSAO, GTAO };
    bool                   aoEnabled   = true;
    AOTechnique            aoTechnique = AOTechnique::GTAO;
    SSAO                   ssao;
    GTAO                   gtao;
    RTAO                   rtao;
    // What is ray-traced now, where supported; the next scene load starts from the project's again.
    GraphicsSettings::RayTracing rayTracing;
    RayReflections         rayReflections;
    GlobalIllumination     globalIllumination;
    VolumetricFog          volFog;
    FXAA                   fxaa;
    TAA                    taa;
    MotionBlurParams       motionBlur;
    FSRUpscaler            fsr;
    bool                   fsrEnabled        = true;
    int                    fsrQuality        = 3; // 0=Quality 1=Balanced 2=Performance 3=Native AA
    bool                   fsrMachineLearning = true; // FSR 4 where it runs
    bool                   fsrSharpen        = true;
    float                  fsrSharpness      = 0.4f;
    float                  fsrVelocityFactor = 1.0f; // lower leaves ghost trails behind moving pixels
    bool                   frameGenerationEnabled = false; // where supported; only for GenerateFrame's callers

    // Global material overrides (scale texture-driven values)
    float matTint[3]     = { 1.0f, 1.0f, 1.0f };
    float roughnessScale = 1.0f;
    float metallic       = 1.0f;

    // --- Scene state ---
    LevelWorld       world;
    CameraComponent* camera = nullptr;

    std::vector<LoadedMesh>                        loadedMeshes;
    std::vector<LoadedObject>                      sceneObjects;
    std::vector<LoadedEmpty>                       emptyEntities;
    std::vector<LoadedDecal>                       decals;
    std::vector<LoadedActor>                       actors;
    std::vector<std::unique_ptr<ParticleSystem>>   particleSystems;
    std::vector<SceneDescriptor::ParticleEmitterDesc> particleEmitterDescs;
    std::vector<std::string>                       particlePresetFiles;
    std::vector<int>                               selectedParticlePreset;
    std::vector<SceneDescriptor::PointLightDesc>   pointLightDescs;
    std::vector<SpotLight>                         spotLights;
    std::vector<SceneDescriptor::SpotLightDesc>    spotLightDescs;
    bool                                           lightCastsShadow[8] = { true };
    float                                          pointShadowBias     = 0.015f;
    std::vector<LevelDiagnostic>                   levelDiagnostics;
    SceneDescriptor                                currentDesc;
    std::string                                    currentScenePath;
    std::string                                    lastRequestedScenePath; // for retry after a failed load
    std::string                                    lastRequestedSceneJson; // in-memory level text of that request (empty = file)
    std::string                                    sceneLoadError;

    // --- Physics ---
    PhysicsWorld            physicsWorld;
    // Level surface table (settings.physics.surfaces); never null once a level loaded.
    std::shared_ptr<const SurfaceTable> surfaces = std::make_shared<const SurfaceTable>();
    // AI track corridor (settings.ai.track), probed against the level's colliders
    // at load; null when the level names none.
    std::shared_ptr<const TrackNav> track;
    // Every car on the track as the AI drivers see it; made on first use
    // (null without a track), dropped with the vehicles.
    std::shared_ptr<Traffic> GetTraffic();

    // Racing lines of a vehicle definition on this level's track: loaded from
    // Cache/AI or computed on a worker thread (the car's envelope, its kerb
    // classes, then the lines), cached for the next run. Requests made before
    // the level has a track fail; a new level cancels the work in flight.
    enum class RacingLineState { None, Computing, Ready, Failed };
    RacingLineState RequestRacingLines(const std::string& vehiclePath);
    RacingLineState GetRacingLineState(const std::string& vehiclePath) const;
    std::shared_ptr<const RacingLineSet> GetRacingLines(const std::string& vehiclePath) const;
    std::string GetRacingLineError(const std::string& vehiclePath) const;
    // Every ready set (overlay, tools).
    std::vector<std::pair<std::string, std::shared_ptr<const RacingLineSet>>> GetAllRacingLines() const;
    BodyHandle              floorBody     = k_invalidBody;
    float                   floorY        = 0.0f;
    OBB                     obbFloor;
    CharacterController     cc;
    bool                    gravityEnabled = true;
    PhysicsWorld::RaycastHit rayHit      = {};
    bool                    rayHitValid  = false;
    // Declared after physicsWorld and world: vehicles and balls are destroyed first.
    std::vector<std::unique_ptr<VehicleInstance>> vehicles;
    uint32_t focusedVehicle = 0; // id of the car the camera follows (picks its inside/outside sounds); 0 = none
    std::vector<PhysicsBall> balls;

    // --- Debug toggles ---
    bool showColliders = false;
    bool showTrack     = false; // AI track corridor overlay
    bool drawDebugHelpers = true; // viewport-only; never serialized
    // Shown in place of the lit scene; needs ray tracing. Never serialized.
    enum class RayView
    {
        Off,
        Scene,    // what rays hit, against the depth buffer (RayScene::DrawComparison)
        Reference // PathTracer
    };
    RayView rayView = RayView::Off;
    bool RayTracingSupported() const { return m_rayScene.IsSupported(); }
    PathTracer pathTracer;
    bool castRay       = false;
    bool debugShadow   = false;

private:
    bool ApplyScene(const std::string& scenePath, PreparedLevel&& prepared,
                    const std::function<bool()>& pumpMessages);
    bool ImportSceneMeshes(const SceneDescriptor& desc, PreparedLevel& prepared,
                           const std::function<bool()>& pumpMessages,
                           std::vector<LoadedMesh>& outMeshes);
    bool CreateParticleSystems(const SceneDescriptor& desc, PreparedLevel& prepared,
                               const std::function<bool()>& pumpMessages,
                               std::vector<std::unique_ptr<ParticleSystem>>& outSystems,
                               std::vector<SceneDescriptor::ParticleEmitterDesc>& outDescs);
    std::vector<int> MatchParticlePresets(
        const std::vector<SceneDescriptor::ParticleEmitterDesc>& descs) const;
    void SetupPlanarReflection(Rhi::Device& device);
    void ApplySceneSettings(const SceneDescriptor& desc);
    void BeginAsyncSceneLoad(const std::string& scenePath);

    void UpdatePointLightFlicker(float time);
    void PumpVehicleSpawn();

    // Builds the actor's root components, parts (child entities of root in
    // scene) and bodies into the given world/physics: the incoming ones
    // during a scene apply. loadMissing imports meshes the asset cache lacks
    // (runtime spawns).
    bool BuildActor(LoadedActor& actor, Scene& scene, Entity& root, PhysicsWorld& physics,
                    bool loadMissing);
    void CreatePartBody(LoadedActor& actor, ActorPart& part, PhysicsWorld& physics);
    // The parts of BuildActor: from actor.def.resolved under actor.entity.
    void BuildActorParts(LoadedActor& actor, Scene& scene, PhysicsWorld& physics, bool loadMissing);
    // Resolves def through actorClassResolver (logging why it has no parts)
    // and builds it as a placed actor in the current world.
    LoadedActor CreatePlacedActor(SceneDescriptor::ActorEntry def);
    // Part visibility, light/emitter state and body presence from the root's
    // active flag and each part's enabled flag.
    void RefreshActorState(LoadedActor& actor);
    // Lights, emitters and kinematic bodies follow their parts; call before
    // the physics step.
    void UpdateActors();
    // Mesh, materials and (when collision) collider of a part mesh: from the
    // asset cache, or imported now when loadMissing.
    bool LoadActorMesh(ActorPart& part, bool loadMissing);
    // Box/sphere parts render a mesh built at their exact size, so editor
    // picking and framing read correct bounds. Shared by every part of the
    // same shape and size for the session.
    void LoadActorPrimitive(ActorPart& part);
    std::unordered_map<std::string, AssetHandle<Mesh>> m_primitiveMeshes;
    // Point lights of enabled actor parts, packed for LightEnvironment::Bind.
    std::vector<LightEnvironment::PointLight> m_actorLights;

    // One drawable mesh (a level/actor mesh or vehicle part) with the data
    // every render phase needs, so the shadow, reflection and lit passes stay
    // in step instead of duplicating the iteration.
    struct MeshInstance
    {
        const Mesh*        mesh              = nullptr;
        DirectX::XMMATRIX  model             = {};
        DirectX::XMMATRIX  prevModel         = {};
        const std::vector<ForwardPipeline::SubMat>* materials = nullptr;
        // Shadow inputs from BuildShadowSubMeshes.
        const std::vector<ShadowSubMesh>*   shadowSubMeshes  = nullptr;
        bool               castsShadows      = true;
        bool               isStatic          = true;
        bool               isLevel           = false; // from loadedMeshes
        // Projected decals shade it: off for vehicles and moving actor parts, which
        // would slide under world-fixed decals.
        bool               receivesDecals    = true;
    };
    template <typename Fn> void ForEachMeshInstance(Fn&& fn) const;
    template <typename Fn> void ForEachLoadedMeshInstance(Fn& fn) const;
    template <typename Fn> void ForEachActorMeshInstance(Fn& fn) const;
    template <typename Fn> void ForEachVehicleMeshInstance(Fn& fn) const;

    // Per-submesh shadow inputs: skips transparent materials and supplies
    // alpha-test maps for cutouts.
    static std::vector<ShadowSubMesh> BuildShadowSubMeshes(
        const std::vector<ForwardPipeline::SubMat>& materials);

    // Render phases
    void GatherShadowCasters();
    // Draws what is due of farSunShadow; needs GatherShadowCasters.
    void UpdateFarSunShadow();
    void RenderShadowMaps(DirectX::XMMATRIX view,
                          DirectX::XMMATRIX proj, float nearZ, float farZ);
    void RenderLocalShadowMaps(const Frustum* cameraFrustum,
                               DirectX::XMFLOAT3 cameraPos);
    Rhi::Bindings LightingBindings(DirectX::XMFLOAT3 eye, bool temporalResolve, bool withProbes);
    void RenderPlanarReflection();
    void RenderForwardPass();
    // Lit scene (skybox, meshes, balls, scene objects) into the current pass.
    // mainView also sets the motion-vector matrices, records previous transforms
    // and binds the planar reflector; probe captures pass false.
    void RenderSceneToTarget(DirectX::XMMATRIX view, DirectX::XMMATRIX proj,
                             const Rhi::Bindings& lighting, bool mainView,
                             ForwardPipeline::Stage stage = ForwardPipeline::Stage::Full);
    void CaptureReflectionProbes();
    void SubmitMeshInstances();
    void BuildRayScene();
    void DrawRayView();
    // Renders the view of every vehicle mirror that is near, facing and in front of
    // the camera; DrawMirrors puts the images on their surfaces in the lit pass.
    void RenderMirrorViews();
    // Ambient occlusion and contact shadows for the lit pass, from the prepass.
    void ComputeScreenOcclusion();
    bool UsesGlobalIllumination() const;
    void UpdateGlobalIllumination();
    DirectX::XMFLOAT3 m_giSunDirection = {}; // at the last update, to notice jumps
    float             m_giDaylight = 0.0f;
    bool UsesRayReflections() const;
    void ComputeRayReflections();
    PrepassRays::Frame RayFrame();
    void DrawMirrors(DirectX::XMMATRIX view, DirectX::XMMATRIX proj);
    void DrawBalls();
    void RecordPrevTransforms();
    void RenderDebugShapes();
    // The track corridor near the camera: centreline, legal/kerb/drivable/wall
    // edges, corners by type, pit lane, start line.
    void RenderTrackOverlay();
    bool UsesOcclusionCulling() const;
    void RenderParticles();
    void UpdateEnvironmentLighting(bool forceRebuild, bool markProbesDirty);
    void GetActiveDirectionalLight(DirectX::XMFLOAT3& outDir, DirectX::XMFLOAT3& outColor) const;
    // Sets skybox.{sunDir,sunColor,moonDir,moonColor,showDiscs} from the current sun
    // position, independent of GetActiveDirectionalLight's sun/moon handoff (both
    // discs can be visible at once, e.g. moonrise just after sunset).
    void UpdateSkyDiscs();

    // Post-process helpers
    float FsrUpscaleRatio() const;
    void  PrepareRenderTargets(uint32_t width, uint32_t height);
    void  ResizeRenderTargets(uint32_t rw, uint32_t rh, uint32_t w, uint32_t h);
    void  UpdateFsrLifetime(uint32_t rw, uint32_t rh, uint32_t w, uint32_t h);
    void  DispatchFsr(float frameDt);
    void  ApplyTemporalJitter(DirectX::XMMATRIX& proj);

    Renderer*      m_renderer = nullptr;
    AssetManager*  m_assets   = nullptr;
    InputManager*  m_input    = nullptr;
    AudioDevice*   m_audio    = nullptr;
    DirectX::XMFLOAT3 m_listenerPosition = {};
    DirectX::XMFLOAT3 m_listenerVelocity = {}; // smoothed camera velocity, for Doppler
    bool           m_listenerValid = false;

    // Display-resolution output size (window or editor viewport).
    uint32_t m_outputWidth  = 0;
    uint32_t m_outputHeight = 0;

    RenderTarget m_forwardHDR_RT;
    RenderTarget m_normalRT;
    RenderTarget m_velocityRT;
    RenderTarget m_ldrRT;
    RenderTarget m_fsrOutputRT;

    RenderTarget      m_planarReflectionRT;
    int               m_planarObjectIndex        = -1;
    float             m_planarReflectionY        = 0.0f;
    bool              m_planarReflectionReady    = false; // rendered this frame
    float             m_planarReflectionStrength = 1.0f;
    float             m_planarReflectionScale    = 0.5f;
    DirectX::XMMATRIX m_planarReflectionViewProj = DirectX::XMMatrixIdentity();

    DirectX::XMMATRIX m_viewProjNoJitter     = DirectX::XMMatrixIdentity();
    DirectX::XMMATRIX m_prevViewProjNoJitter = DirectX::XMMatrixIdentity();
    DirectX::XMMATRIX m_skyViewProjNoJitter     = DirectX::XMMatrixIdentity();
    DirectX::XMMATRIX m_prevSkyViewProjNoJitter = DirectX::XMMatrixIdentity();
    bool              m_havePrevViewProj     = false;
    DirectX::XMMATRIX m_cachedView           = DirectX::XMMatrixIdentity();
    bool              m_resetGeneration      = true; // the next frame has nothing in common with the last
    DirectX::XMMATRIX m_cachedProj           = DirectX::XMMatrixIdentity();
    DirectX::XMMATRIX m_cachedProjNoJitter   = DirectX::XMMatrixIdentity();
    float             m_shadowDistance        = 0.0f; // metres; 0 = camera far plane
    uint32_t          m_cutoutFrameIndex      = 0;    // cutout dither animation step
    MotionBlur        m_motionBlur;
    float             m_lastUpdateDt          = 0.0f;
    float             m_lastTotalTime         = 0.0f;
    float             m_flickerStart          = 0.0f; // the total time that lights flicker from
    bool              m_deterministic         = false;
    bool              m_sceneColorIsFsr       = false; // PostProcess tone mapped m_fsrOutputRT
    ReflectionProbes  m_reflectionProbes;
    MirrorRenderer    m_mirrorRenderer;
    uint32_t          m_hiddenVehicle         = 0; // vehicle id left out of the view being rendered
    std::vector<SceneDescriptor::ReflectionProbeDesc> m_reflectionProbeDescs;
    bool                     m_probesDirty       = false;
    SceneDescriptor::SkyMode m_builtSkyMode      = SceneDescriptor::SkyMode::Panorama;
    float                    m_builtSkyIntensity = 1.0f;
    float                    m_builtSkyRotation  = 0.0f;
    float                    m_builtSkySunElev   = 0.0f;
    float                    m_builtSkySunAzim   = 0.0f;
    float                    m_builtSkyTurbidity = 1.0f;
    float                    m_builtSkySunPower  = 3.0f;
    float                    m_skyStorageScale   = 1.0f; // scale the panorama and IBL maps are stored at
    float                    m_preExposure       = 1.0f; // this frame's (ToneMap::BeginFrame)
    float                    m_prevPreExposure   = 1.0f;
    float                    m_probeRadianceScale = 1.0f; // of the captured probes, this frame
    float                    m_probePreExposure  = 1.0f; // pre-exposure the probes were captured at
    float                    m_probeSunElev      = 0.0f;
    float                    m_probeSunAzim      = 0.0f;
    float                    m_probeSkyLuminance = 0.0f; // global sky average at the last capture

    uint32_t          m_shadowDrawCalls       = 0; // this frame's shadow draws
    ShadowBatcher     m_shadowBatcher;
    RayScene          m_rayScene;
    bool              m_raySceneBuilt = false; // this frame
    static constexpr float k_initialFrameDelta = 1.0f / 60.0f;
    float             m_frameDelta = k_initialFrameDelta; // seconds the last frame took; never 0
    float             m_referenceExposure = 0.0f; // log2, what the reference started with
    ShadowCasterList  m_shadowCasters;
    std::vector<AABB> m_movingBounds; // per frame, for the occlusion culler
    uint32_t          m_planarDrawCalls       = 0;

    LevelLoadOperation m_levelLoad;
    std::string        m_pendingSceneLoad;
    std::string        m_loadingScenePath;
    std::string        m_lastLoadFailure;
    bool               m_completeSceneLoadNextFrame = false;

    // Script-spawned decals, oldest first.
    struct RuntimeDecal
    {
        uint32_t               id = 0;
        RuntimeDecalDesc       desc;
        AssetHandle<Texture2D> albedo;
        AssetHandle<Texture2D> normal;
        float                  age = 0.0f;
    };
    std::vector<RuntimeDecal>  m_runtimeDecals;
    uint32_t                   m_nextDecalId = 1;
    std::vector<DecalInstance> m_frameDecals; // PrepareDecals scratch
    // Ages runtime decals and drops the expired ones.
    void UpdateRuntimeDecals(float dt);
    // Level and runtime decals of this frame into decalRenderer (before any lit pass).
    void PrepareDecals(DirectX::XMFLOAT3 eye);

    // Collect all enabled spot lights (scene spot lights + active vehicle headlights) up to k_maxSpotLights.
    int GatherActiveSpotLights(SpotLight* outLights, int maxCount) const;
    // Brake state and lamp visibility of every vehicle for this frame.
    void UpdateVehicleLamps();
    // Per frame, before anything is drawn: which car the camera sits in, its interior,
    // the drivers' arms and the live dash.
    void UpdateVehicleCockpits();
    void UpdateLapClocks(float dt);
    CabinOcclusion m_cabin;             // of the vehicle m_cabinVehicle, the one in view
    uint32_t       m_cabinVehicle = 0;
    // Uploads what is ready. Deterministic runs finish the mesh here, so it appears in the same frame every time.
    void PumpVehicleMesh(MeshAddOperation& operation);
    // Moves a finished mesh into the part; nothing for an optional part without one.
    static void TakeVehiclePart(MeshAddOperation& operation, VehiclePart& part);
    void UpdateVehicleSmoke(float dt);
    void UpdateVehicleTireMarks();
    // Lays the line assist arrows ahead of the first vehicle with lineAssist set.
    void UpdateLineAssist();
    // Hands AI drivers their car's racing lines once planned.
    void UpdateDrivers();
    void SyncTraffic(); // the traffic's cars from `vehicles`
    std::shared_ptr<Traffic> m_traffic;

    // Body + wheel meshes import on MeshAddOperation workers while the vehicle
    // id is already handed to scripts.
    struct PendingVehicle
    {
        uint32_t          id = 0;
        std::string       definitionPath;
        VehicleDesc       desc;
        VehicleSoundDesc  sound;
        std::unordered_map<std::string, VehicleCameraMount> cameraMounts;
        std::vector<VehicleMirrorDesc> mirrors;
        std::unique_ptr<DriverRig> driverRig;
        std::unique_ptr<VehicleDash::Definition> dash;
        std::string       cockpitPath;
        CabinOcclusion::Desc cabin;
        bool              cockpitAlways = false;
        std::vector<VehicleLightDesc> headlights;
        std::vector<VehicleLightDesc> taillights;
        std::vector<VehicleLampDesc>  lampDescs;
        DirectX::XMFLOAT3 groundPosition = {};
        float             yawDeg = 0.0f;
        // Empty paths (absent optional parts) leave their operations Idle. Started when
        // the spawn reaches the front of the queue.
        enum MeshSlot : size_t
        {
            Body,
            Wheels,
            Spindles       = Wheels + VehicleDesc::WheelCount,
            SteeringWheel  = Spindles + VehicleDesc::WheelCount,
            Driver,
            Cockpit,
            CockpitOutside,
            MeshSlotCount
        };
        std::array<std::string, MeshSlotCount> meshPaths;
        std::array<MeshAddOperation, MeshSlotCount> meshes;
        std::array<MeshAddOperation, k_maxVehicleLamps> lampMeshes; // one per lampDescs entry
        bool              started = false;
    };
    bool StartVehicleMeshes(PendingVehicle& pending);
    void FailPendingVehicle(const std::string& error);
    struct RacingLineEntry
    {
        std::shared_ptr<RacingLineJob> job; // while computing
        std::shared_ptr<const RacingLineSet> set;
        std::string error;
    };
    void PollRacingLines();
    void StartRacingLineJobs();
    // Stops the work in flight; keepReady keeps the finished sets for RevalidateRacingLines.
    void CancelRacingLines(bool keepReady = false);
    // Drops the finished sets that were planned for another track than the current one.
    void RevalidateRacingLines();
    std::unordered_map<std::string, RacingLineEntry> m_racingLines; // by vehicle definition path

    // Spawns load one at a time in request order, so later cars of the same
    // definition find its meshes cached.
    std::deque<std::unique_ptr<PendingVehicle>> m_pendingVehicles;
    std::unordered_map<uint32_t, std::string>  m_failedVehicleSpawns; // id -> reason, until the next scene
    bool                                       m_lineAssistReady = false;
    std::string                     m_vehicleSpawnError; // last RequestVehicleSpawn rejection
    uint32_t                        m_nextVehicleId = 1;

    GameModule* m_gameModule = nullptr;
    // Last: it uses everything above.
    std::unique_ptr<SceneExtension> m_extension;
};

} // namespace SE
