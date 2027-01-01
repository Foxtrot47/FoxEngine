#include "Engine/Scene/LevelLoadOperation.h"
#include "Engine/Scene/LevelAssetLoader.h"
#include "Engine/Scene/MeshMaterialUtil.h"
#include "Engine/Scene/SceneLoader.h"
#include "Engine/Physics/PhysicsWorld.h"
#include <algorithm>
#include <filesystem>
#include <unordered_set>

namespace SE {
namespace {

AssetHandle<Texture2D> FindTexture(AssetManager& assets, const std::string& path)
{
    const std::string normalized = LevelDependencyPlan::NormalizePath(path);
    return normalized.empty() ? AssetHandle<Texture2D>{} : assets.FindTexture(normalized);
}

void ResolveEnvironmentTextures(AssetManager& assets, PreparedLevel& prepared)
{
    const std::string environmentPath = prepared.descriptor.skybox.empty()
        ? prepared.descriptor.reflectionPanorama : prepared.descriptor.skybox;
    prepared.environment = FindTexture(assets, environmentPath);
    if (!prepared.environment) prepared.environment = assets.GetDefaultBlack();
    // A dedicated reflection panorama drives IBL (e.g. an interior probe);
    // the skybox remains the visual background.
    prepared.iblEnvironment = prepared.descriptor.reflectionPanorama.empty()
        ? prepared.environment
        : FindTexture(assets, prepared.descriptor.reflectionPanorama);
    if (!prepared.iblEnvironment) prepared.iblEnvironment = prepared.environment;
}

ForwardPipeline::SubMat ResolveObjectMaterial(AssetManager& assets,
                                              const SceneDescriptor::SceneObject& object)
{
    ForwardPipeline::SubMat mat;
    mat.albedo = FindTexture(assets, object.albedoPath);
    mat.normal = FindTexture(assets, object.normalPath);
    mat.roughness = FindTexture(assets, object.roughnessPath);
    mat.metallic = FindTexture(assets, object.metallicPath);
    mat.emissive = FindTexture(assets, object.emissivePath);
    if (!mat.albedo) mat.albedo = assets.GetDefaultWhite();
    if (!mat.normal) mat.normal = assets.GetDefaultNormal();
    if (!mat.roughness) mat.roughness = assets.GetDefaultWhite();
    if (!mat.metallic) mat.metallic = assets.GetDefaultBlack();
    if (!mat.emissive) mat.emissive = assets.GetDefaultBlack();
    return mat;
}

} // namespace

std::shared_ptr<const StaticMeshCollider> BuildLevelMeshCollider(const MeshSourceData& source,
                                                                 std::string* error)
{
    std::vector<DirectX::XMFLOAT3> vertices;
    std::vector<uint32_t> indices;
    std::vector<SurfaceId> surfaces;
    bool anySurface = false;
    for (const auto& subMesh : source.subMeshes)
    {
        if (subMesh.material.alphaMode != AlphaMode::Opaque)
            continue;
        const SurfaceId surface = InternSurface(subMesh.material.surface);
        anySurface = anySurface || surface != k_defaultSurface;
        const auto append = [&](DirectX::FXMMATRIX transform) {
            surfaces.insert(surfaces.end(), subMesh.indexCount / 3, surface);
            const uint32_t base = static_cast<uint32_t>(vertices.size());
            for (uint32_t i = 0; i < subMesh.vertexCount; ++i)
            {
                const MeshVertex& v = source.vertices[subMesh.firstVertex + i];
                DirectX::XMStoreFloat3(&vertices.emplace_back(), DirectX::XMVector3Transform(
                    DirectX::XMVectorSet(v.x, v.y, v.z, 1.0f), transform));
            }
            for (uint32_t i = 0; i < subMesh.indexCount; ++i)
                indices.push_back(base + source.indices[subMesh.firstIndex + i]);
        };
        if (subMesh.instanceCount == 0)
            append(DirectX::XMMatrixIdentity());
        for (uint32_t i = 0; i < subMesh.instanceCount; ++i)
            append(DirectX::XMLoadFloat4x4(&source.instances[subMesh.firstInstance + i].transform));
    }
    if (!anySurface)
        surfaces.clear();
    return PhysicsWorld::BuildStaticMeshCollider(vertices, indices, error, surfaces);
}

namespace {

LevelAssetLoadResult LoadLevel(const std::string& path, const std::string& levelJson)
{
    if (levelJson.empty())
        return LevelAssetLoader::LoadFromFile(path);
    try
    {
        return LevelAssetLoader::Parse(nlohmann::json::parse(levelJson), path);
    }
    catch (const nlohmann::json::exception& error)
    {
        LevelAssetLoadResult result;
        result.diagnostics.push_back({ LevelDiagnosticSeverity::Error, "/",
                                       "JSON parse error in '" + path + "': " + error.what() });
        return result;
    }
}

// Diagnostics path of an actor placement in the level file.
std::string ActorPath(const SceneDescriptor::ActorEntry& actor)
{
    return "actor '" + actor.name + "' (" + actor.actorClass + ")";
}

} // namespace

LevelLoadOperation::~LevelLoadOperation() { Cancel(); }

void LevelLoadOperation::Join()
{
    if (m_coordinator.joinable()) m_coordinator.join();
}

bool LevelLoadOperation::Start(const std::string& path, AssetCacheSnapshot cache,
                               std::string levelJson, ActorClassMap actorClasses, const GameModule* module)
{
    Cancel();
    {
        std::lock_guard lock(m_mutex);
        m_status = {};
        m_status.state = LevelLoadState::Preparing;
        m_cache = std::move(cache);
        m_readyMeshes = m_cache.meshes;
        m_readyTextures = m_cache.textures;
        m_meshUploadIndex = 0;
        m_textureUploadIndex = 0;
        m_uploadMilliseconds = 0.0;
    }
    m_cancelled.store(false);
    m_coordinator = std::thread([this, path, levelJson = std::move(levelJson),
                                 actorClasses = std::move(actorClasses), module] {
        try { Prepare(path, levelJson, actorClasses, module); }
        catch (const std::exception& exception) { SetTerminal(LevelLoadState::Failed, exception.what()); }
        catch (...) { SetTerminal(LevelLoadState::Failed, "Unknown CPU preparation failure"); }
    });
    return true;
}

void LevelLoadOperation::Cancel()
{
    m_cancelled.store(true);
    Join();
    std::lock_guard lock(m_mutex);
    if (m_status.state == LevelLoadState::Preparing || m_status.state == LevelLoadState::Uploading)
        m_status.state = LevelLoadState::Cancelled;
    m_prepared.reset();
    m_cpuMeshes.clear();
    m_cpuTextures.clear();
}

void LevelLoadOperation::SetTerminal(LevelLoadState state, const std::string& reason)
{
    std::lock_guard lock(m_mutex);
    m_status.state = state;
    m_status.failureReason = reason;
}

void LevelLoadOperation::PublishProgress(float value, const std::string& current)
{
    std::lock_guard lock(m_mutex);
    m_status.progress = (std::max)(m_status.progress, (std::min)(value, 1.0f));
    if (!current.empty()) m_status.currentAsset = current;
}

void LevelLoadOperation::AddTiming(const char* name, std::chrono::steady_clock::duration elapsed)
{
    std::lock_guard lock(m_mutex);
    m_status.timings.push_back({ name, std::chrono::duration<double, std::milli>(elapsed).count() });
}

void LevelLoadOperation::ResolveActors(PreparedLevel& prepared, const ActorClassMap& actorClasses)
{
    for (auto& actor : prepared.descriptor.actors)
    {
        const auto found = actorClasses.find(LevelDependencyPlan::NormalizePath(actor.actorClass));
        if (found == actorClasses.end())
            actor.resolveError = "the actor class was not resolved (no script session)";
        else if (!found->second.error.empty())
            actor.resolveError = found->second.error;
        if (!actor.resolveError.empty())
        {
            prepared.diagnostics.push_back({ LevelDiagnosticSeverity::Warning, ActorPath(actor),
                                             actor.resolveError + "; the actor has no components" });
            continue;
        }
        ActorResolveResult resolved = ResolveActorComponents(found->second.components, actor.components);
        for (const std::string& warning : resolved.warnings)
            prepared.diagnostics.push_back({ LevelDiagnosticSeverity::Warning, ActorPath(actor), warning });
        if (!resolved.Succeeded())
        {
            actor.resolveError = resolved.error;
            prepared.diagnostics.push_back({ LevelDiagnosticSeverity::Warning, ActorPath(actor),
                                             resolved.error + "; the actor has no components" });
            continue;
        }
        actor.resolved = std::move(resolved.components);
        const std::string owner = "/actors/" + actor.name;
        for (const auto& part : actor.resolved)
        {
            if (part.type == ActorComponentType::Mesh)
                prepared.plan.Add(part.mesh, LevelDependencyKind::Mesh, true, owner + "/" + part.name);
            else if (part.type == ActorComponentType::ParticleEmitter)
                prepared.plan.Add(part.emitter.texture, LevelDependencyKind::ParticleTexture, false,
                                  owner + "/" + part.name);
        }
    }
}

void LevelLoadOperation::Prepare(std::string path, const std::string& levelJson,
                                 const ActorClassMap& actorClasses, const GameModule* module)
{
    using Clock = std::chrono::steady_clock;
    const auto parseStart = Clock::now();
    const auto result = LoadLevel(path, levelJson);
    if (m_cancelled.load()) return;
    if (!result.Succeeded()) { SetTerminal(LevelLoadState::Failed, "Level parsing failed"); return; }

    auto prepared = std::make_unique<PreparedLevel>();
    prepared->level = result.asset;
    prepared->diagnostics = result.diagnostics;
    prepared->plan = LevelDependencyPlan::Build(prepared->level);
    if (!SceneLoader::BuildDescriptor(prepared->level, prepared->descriptor))
    {
        SetTerminal(LevelLoadState::Failed, "Could not build runtime level descriptor");
        return;
    }
    ResolveActors(*prepared, actorClasses);
    {
        auto surfaces = std::make_shared<SurfaceTable>();
        std::string surfaceError;
        if (!prepared->descriptor.physics.surfaces.empty() &&
            !surfaces->Load(prepared->descriptor.physics.surfaces, &surfaceError))
        {
            SetTerminal(LevelLoadState::Failed, surfaceError);
            return;
        }
        prepared->surfaces = std::move(surfaces);
    }
    if (!prepared->descriptor.ai.track.empty())
    {
        auto track = std::make_shared<TrackNav>();
        std::string trackError;
        if (!track->Load(prepared->descriptor.ai.track, &trackError))
        {
            SetTerminal(LevelLoadState::Failed, trackError);
            return;
        }
        prepared->track = std::move(track);
    }
    if (module)
    {
        std::string moduleError;
        prepared->game = module->PrepareLevel(prepared->descriptor.game, moduleError);
        if (!moduleError.empty())
        {
            SetTerminal(LevelLoadState::Failed, moduleError);
            return;
        }
    }
    AddTiming("Parse level", Clock::now() - parseStart);
    {
        std::lock_guard lock(m_mutex);
        m_status.dependencyCount = static_cast<uint32_t>(prepared->plan.dependencies.size());
    }
    PublishProgress(0.05f, path);

    // Meshes flagged for collision also need their geometry on the CPU: an
    // already-cached mesh is re-imported when its collider isn't cached yet.
    std::unordered_set<std::string> collisionPaths;
    for (const auto& entry : prepared->descriptor.meshes)
        if (entry.collision)
            collisionPaths.insert(LevelDependencyPlan::NormalizePath(entry.path));
    for (const auto& actor : prepared->descriptor.actors)
        for (const auto& part : actor.resolved)
            if (part.type == ActorComponentType::Mesh && part.collision)
                collisionPaths.insert(LevelDependencyPlan::NormalizePath(part.mesh));
    std::vector<LevelDependency> meshDependencies;
    for (const auto& dependency : prepared->plan.dependencies)
        if (dependency.kind == LevelDependencyKind::Mesh) meshDependencies.push_back(dependency);
    std::vector<LevelDependency> meshes;
    for (const auto& dependency : meshDependencies)
    {
        const bool meshCached = m_cache.meshes.find(dependency.path) != m_cache.meshes.end();
        const bool needsCollider = collisionPaths.count(dependency.path) != 0 &&
                                   m_cache.colliders.find(dependency.path) == m_cache.colliders.end();
        if (!meshCached || needsCollider)
            meshes.push_back(dependency);
        else
        {
            std::lock_guard lock(m_mutex);
            ++m_status.cacheHits;
            ++m_status.completedDependencies;
        }
    }
    std::vector<CpuMesh> cpuMeshes(meshes.size());
    std::atomic<size_t> meshCursor { 0 };
    std::atomic<bool> meshFailed { false };
    std::string meshFailure;
    std::mutex failureMutex;
    const auto meshStart = Clock::now();
    const unsigned hardware = std::thread::hardware_concurrency();
    const unsigned available = hardware > 1 ? hardware - 1 : 1;
    const unsigned meshWorkers = (std::min)(available, static_cast<unsigned>(meshes.size()));
    std::vector<std::thread> workers;
    for (unsigned w = 0; w < meshWorkers; ++w)
    {
        workers.emplace_back([&] {
            for (;;)
            {
                const size_t index = meshCursor.fetch_add(1);
                if (index >= meshes.size() || m_cancelled.load()) return;
                CpuMesh item;
                item.path = meshes[index].path;
                std::string error;
                bool ok = false;
                try
                {
                    ok = m_meshCache.Load(item.path, item.source,
                        [this](float) { return !m_cancelled.load(); }, &error);
                    if (ok && collisionPaths.count(item.path) != 0)
                    {
                        std::string colliderError;
                        item.collider = BuildLevelMeshCollider(item.source, &colliderError);
                        if (!item.collider)
                        {
                            std::lock_guard lock(m_mutex);
                            m_status.warnings.push_back({ LevelDiagnosticSeverity::Warning, item.path,
                                "Collision not built: " + colliderError });
                        }
                    }
                }
                catch (const std::exception& exception)
                {
                    ok = false;
                    error = exception.what();
                }
                if (!ok && !m_cancelled.load())
                {
                    meshFailed.store(true);
                    std::lock_guard failureLock(failureMutex);
                    if (meshFailure.empty()) meshFailure = "Required mesh failed: " + item.path + " (" + error + ")";
                }
                // A cached mesh was only re-imported for its collider.
                if (m_cache.meshes.find(item.path) != m_cache.meshes.end())
                    item.source = {};
                cpuMeshes[index] = std::move(item);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    AddTiming("Import geometry", Clock::now() - meshStart);
    PublishProgress(0.50f, meshes.empty() ? path : meshes.back().path);
    if (m_cancelled.load()) return;
    if (meshFailed.load())
    {
        std::lock_guard lock(m_mutex);
        ++m_status.requiredFailures;
        m_status.state = LevelLoadState::Failed;
        m_status.failureReason = meshFailure;
        return;
    }

    std::unordered_set<std::string> texturePaths;
    std::vector<LevelDependency> textures;
    auto addTexture = [&](LevelDependency dependency, bool dynamic) {
        dependency.path = LevelDependencyPlan::NormalizePath(dependency.path);
        if (!dependency.path.empty() && texturePaths.insert(dependency.path).second)
        {
            textures.push_back(dependency);
            if (dynamic) prepared->plan.dependencies.push_back(dependency);
        }
    };
    const auto plannedDependencies = prepared->plan.dependencies;
    for (const auto& dependency : plannedDependencies)
        if (dependency.kind != LevelDependencyKind::Mesh && dependency.kind != LevelDependencyKind::Surfaces &&
            dependency.kind != LevelDependencyKind::Track)
            addTexture(dependency, false);
    for (const auto& mesh : cpuMeshes)
        for (const auto& subMesh : mesh.source.subMeshes)
            ForEachTexturePath(subMesh.material, [&](const std::string& raw) {
                addTexture({ MaterialTexturePath(mesh.source.directory, raw), mesh.path,
                             LevelDependencyKind::Texture, false }, true);
            });
    for (const auto& dependency : meshDependencies)
    {
        const auto cached = m_cache.meshes.find(dependency.path);
        if (cached == m_cache.meshes.end()) continue;
        const auto& mesh = *cached->second;
        for (uint32_t i = 0; i < mesh.GetSubMeshCount(); ++i)
            ForEachTexturePath(mesh.GetSubMeshInfo(i), [&](const std::string& raw) {
                addTexture({ MaterialTexturePath(mesh.GetDirectory(), raw),
                             dependency.path, LevelDependencyKind::Texture, false }, true);
            });
    }

    std::vector<LevelDependency> textureTasks;
    textureTasks.reserve(textures.size());
    for (const auto& dependency : textures)
    {
        if (m_cache.textures.find(dependency.path) == m_cache.textures.end())
            textureTasks.push_back(dependency);
        else
        {
            std::lock_guard lock(m_mutex);
            ++m_status.cacheHits;
            ++m_status.completedDependencies;
        }
    }
    {
        std::lock_guard lock(m_mutex);
        m_status.dependencyCount = static_cast<uint32_t>(meshDependencies.size() + textures.size());
    }

    std::vector<CpuTexture> cpuTextures(textureTasks.size());
    std::atomic<size_t> textureCursor { 0 };
    const auto textureStart = Clock::now();
    workers.clear();
    const unsigned textureWorkers = (std::min)(available, static_cast<unsigned>(textureTasks.size()));
    for (unsigned w = 0; w < textureWorkers; ++w)
    {
        workers.emplace_back([&] {
            for (;;)
            {
                const size_t index = textureCursor.fetch_add(1);
                if (index >= textureTasks.size() || m_cancelled.load()) return;
                CpuTexture item;
                item.dependency = textureTasks[index];
                try
                {
                    item.decoded = Texture2D::Decode(item.dependency.path, item.source,
                        item.dependency.kind == LevelDependencyKind::Environment
                            ? TextureDecodeMode::Environment : TextureDecodeMode::Color, &item.error);
                }
                catch (const std::exception& exception) { item.error = exception.what(); }
                cpuTextures[index] = std::move(item);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    AddTiming("Decode textures", Clock::now() - textureStart);
    {
        std::lock_guard lock(m_mutex);
        for (const auto& texture : cpuTextures)
            if (!texture.decoded)
                m_status.warnings.push_back({ LevelDiagnosticSeverity::Warning,
                    texture.dependency.path, "Optional dependency failed: " + texture.error });
    }
    PublishProgress(0.80f, textures.empty() ? path : textures.back().path);
    if (m_cancelled.load()) return;

    {
        std::lock_guard lock(m_mutex);
        m_cpuMeshes = std::move(cpuMeshes);
        m_cpuTextures = std::move(cpuTextures);
        m_prepared = std::move(prepared);
        m_status.state = LevelLoadState::Uploading;
        m_status.progress = (std::max)(m_status.progress, 0.80f);
    }
}

void LevelLoadOperation::PumpUploads(Rhi::Device& device, AssetManager& assets)
{
    using Clock = std::chrono::steady_clock;
    const auto frameStart = Clock::now();
    std::lock_guard lock(m_mutex);
    if (m_status.state != LevelLoadState::Uploading || !m_prepared) return;
    while (std::chrono::duration<double, std::milli>(Clock::now() - frameStart).count() < 16.0)
    {
        if (m_cancelled.load()) { m_status.state = LevelLoadState::Cancelled; return; }
        if (m_meshUploadIndex < m_cpuMeshes.size())
        {
            auto& cpu = m_cpuMeshes[m_meshUploadIndex++];
            m_status.currentAsset = cpu.path;
            auto mesh = assets.FindMesh(cpu.path);
            if (!mesh)
            {
                mesh = std::make_shared<Mesh>();
                if (!mesh->Upload(device, std::move(cpu.source)))
                {
                    ++m_status.requiredFailures;
                    m_status.state = LevelLoadState::Failed;
                    m_status.failureReason = "Required mesh upload failed: " + cpu.path;
                    return;
                }
                assets.CacheMesh(cpu.path, mesh);
            }
            if (cpu.collider)
                assets.CacheCollider(cpu.path, cpu.collider);
            m_readyMeshes[cpu.path] = std::move(mesh);
        }
        else if (m_textureUploadIndex < m_cpuTextures.size())
        {
            auto& cpu = m_cpuTextures[m_textureUploadIndex++];
            m_status.currentAsset = cpu.dependency.path;
            if (cpu.decoded)
            {
                auto texture = assets.FindTexture(cpu.dependency.path);
                if (!texture)
                {
                    texture = std::make_shared<Texture2D>();
                    if (!texture->Upload(device, cpu.source)) texture.reset();
                    else assets.CacheTexture(cpu.dependency.path, texture);
                }
                if (texture)
                {
                    m_readyTextures[cpu.dependency.path] = texture;
                    m_prepared->textures.push_back(std::move(texture));
                }
            }
        }
        else break;
        ++m_status.completedDependencies;
        m_status.progress = (std::max)(m_status.progress, 0.80f + 0.19f *
            static_cast<float>(m_status.completedDependencies) /
            static_cast<float>((std::max)(1u, m_status.dependencyCount)));
    }
    m_uploadMilliseconds += std::chrono::duration<double, std::milli>(Clock::now() - frameStart).count();
    if (m_meshUploadIndex < m_cpuMeshes.size() || m_textureUploadIndex < m_cpuTextures.size()) return;

    m_prepared->meshes.clear();
    m_prepared->materials.clear();
    m_prepared->colliders.clear();
    for (const auto& descriptorMesh : m_prepared->descriptor.meshes)
    {
        const std::string path = LevelDependencyPlan::NormalizePath(descriptorMesh.path);
        const auto ready = m_readyMeshes.find(path);
        if (ready == m_readyMeshes.end() || !ready->second)
        {
            ++m_status.requiredFailures;
            m_status.state = LevelLoadState::Failed;
            m_status.failureReason = "Required cached mesh disappeared: " + path;
            return;
        }
        const auto& mesh = ready->second;
        m_prepared->meshes.push_back(mesh);
        m_prepared->materials.push_back(BuildSubMeshMaterials(assets, *mesh));
        m_prepared->colliders.push_back(descriptorMesh.collision ? assets.FindCollider(path) : nullptr);
    }
    for (const auto& object : m_prepared->descriptor.objects)
        m_prepared->objectMaterials.push_back(ResolveObjectMaterial(assets, object));
    for (const auto& particle : m_prepared->descriptor.particles)
        m_prepared->particleTextures.push_back(FindTexture(assets, particle.texture));
    for (const auto& decal : m_prepared->descriptor.decals)
        m_prepared->decalTextures.emplace_back(FindTexture(assets, decal.decal.albedo),
                                               FindTexture(assets, decal.decal.normal));
    ResolveEnvironmentTextures(assets, *m_prepared);
    m_status.timings.push_back({ "GPU uploads", m_uploadMilliseconds });
    m_prepared->diagnostics.insert(m_prepared->diagnostics.end(),
                                   m_status.warnings.begin(), m_status.warnings.end());
    m_prepared->timings = m_status.timings;
    m_cache = {};
    m_readyMeshes.clear();
    m_readyTextures.clear();
    m_status.progress = 1.0f;
    m_status.state = LevelLoadState::Complete;
}

LevelLoadStatus LevelLoadOperation::GetStatus() const
{
    std::lock_guard lock(m_mutex);
    return m_status;
}

std::unique_ptr<PreparedLevel> LevelLoadOperation::TakePreparedLevel()
{
    std::lock_guard lock(m_mutex);
    if (m_status.state != LevelLoadState::Complete) return {};
    return std::move(m_prepared);
}

} // namespace SE
