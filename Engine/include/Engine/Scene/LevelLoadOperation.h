#pragma once
#include "Engine/RHI/Rhi.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "Engine/Assets/AssetManager.h"
#include "Engine/Assets/MeshCache.h"
#include "Engine/Game/GameModule.h"
#include "Engine/Physics/Surface.h"
#include "Engine/Renderer/ForwardPipeline.h"
#include "Engine/Scene/LevelAsset.h"
#include "Engine/Scene/LevelDependencyPlan.h"
#include "Engine/Scene/SceneDescriptor.h"

namespace SE {

enum class LevelLoadState { Idle, Preparing, Uploading, Complete, Failed, Cancelled };

struct LevelStageTiming
{
    std::string name;
    double milliseconds = 0.0;
};

struct LevelLoadStatus
{
    LevelLoadState state = LevelLoadState::Idle;
    float progress = 0.0f;
    std::string currentAsset;
    uint32_t completedDependencies = 0;
    uint32_t dependencyCount = 0;
    uint32_t cacheHits = 0;
    uint32_t requiredFailures = 0;
    std::vector<LevelDiagnostic> warnings;
    std::string failureReason;
    std::vector<LevelStageTiming> timings;
};

struct PreparedLevel
{
    LevelAsset level;
    SceneDescriptor descriptor;
    LevelDependencyPlan plan;
    std::vector<AssetHandle<Mesh>> meshes;
    std::vector<std::vector<ForwardPipeline::SubMat>> materials;
    // Parallel to meshes; null unless the mesh entry requests collision.
    std::vector<std::shared_ptr<const StaticMeshCollider>> colliders;
    std::vector<ForwardPipeline::SubMat> objectMaterials;
    std::vector<AssetHandle<Texture2D>> particleTextures;
    // Parallel to descriptor.decals: albedo and normal (null when absent or not loaded).
    std::vector<std::pair<AssetHandle<Texture2D>, AssetHandle<Texture2D>>> decalTextures;
    AssetHandle<Texture2D> environment;
    AssetHandle<Texture2D> iblEnvironment; // reflectionPanorama override, else == environment
    std::vector<AssetHandle<Texture2D>> textures;
    // settings.physics.surfaces (empty table when the level names none).
    std::shared_ptr<const SurfaceTable> surfaces;
    std::unique_ptr<GameModule::LevelData> game; // what the project's C++ module prepared
    std::vector<LevelDiagnostic> diagnostics;
    std::vector<LevelStageTiming> timings;
};

// Static collision from a mesh's opaque submeshes (cut-out foliage, glass and
// decals stay non-solid), in the mesh's own space. Thread-safe.
std::shared_ptr<const StaticMeshCollider> BuildLevelMeshCollider(const MeshSourceData& source,
                                                                 std::string* error);

class LevelLoadOperation
{
public:
    LevelLoadOperation() = default;
    ~LevelLoadOperation();
    LevelLoadOperation(const LevelLoadOperation&) = delete;
    LevelLoadOperation& operator=(const LevelLoadOperation&) = delete;

    // levelJson, when non-empty, is FoxLevel JSON text parsed instead of
    // reading path; path then only names the level in diagnostics.
    // actorClasses holds the resolved class of every actor placement (the
    // script system resolves them on the main thread; see
    // SceneRuntime::actorClassResolver). Unlisted classes leave the actor
    // without components.
    // module (optional) prepares settings.game and must outlive the operation's results.
    bool Start(const std::string& path, AssetCacheSnapshot cache, std::string levelJson = {},
               ActorClassMap actorClasses = {}, const GameModule* module = nullptr);
    // Joins the worker and frees everything prepared but not taken.
    void Cancel();
    void PumpUploads(Rhi::Device& device, AssetManager& assets);
    // While Uploading: lets go of the cached assets that the level does not use.
    void DropOtherAssets();
    LevelLoadStatus GetStatus() const;
    std::unique_ptr<PreparedLevel> TakePreparedLevel();

private:
    struct CpuMesh
    {
        std::string path;
        MeshSourceData source;          // empty when only the collider was needed
        std::shared_ptr<const StaticMeshCollider> collider;
    };
    struct CpuTexture
    {
        LevelDependency dependency;
        TextureSourceData source;
        bool decoded = false;
        std::string error;
    };

    void Join();
    void Prepare(std::string path, const std::string& levelJson, const ActorClassMap& actorClasses,
                 const GameModule* module);
    // Applies the class components and overrides to every actor placement and
    // adds what their parts need to the dependency plan.
    void ResolveActors(PreparedLevel& prepared, const ActorClassMap& actorClasses);
    void SetTerminal(LevelLoadState state, const std::string& reason = {});
    void PublishProgress(float value, const std::string& current = {});
    void AddTiming(const char* name, std::chrono::steady_clock::duration elapsed);

    mutable std::mutex m_mutex;
    std::thread m_coordinator;
    std::atomic<bool> m_cancelled { false };
    LevelLoadStatus m_status;
    std::unique_ptr<PreparedLevel> m_prepared;
    std::vector<CpuMesh> m_cpuMeshes;
    std::vector<CpuTexture> m_cpuTextures;
    AssetCacheSnapshot m_cache;
    MeshCache m_meshCache;
    std::unordered_map<std::string, AssetHandle<Mesh>> m_readyMeshes;
    std::unordered_map<std::string, AssetHandle<Texture2D>> m_readyTextures;
    std::unordered_set<std::string> m_needed; // paths of the level's meshes and textures
    size_t m_meshUploadIndex = 0;
    size_t m_textureUploadIndex = 0;
    double m_uploadMilliseconds = 0.0;
};

} // namespace SE
