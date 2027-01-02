#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/Logger.h"

namespace SE {

namespace {

// file_time_type::min() for a missing source, so a mesh loaded from its cooked
// entry stays cached until the source appears.
std::filesystem::file_time_type SourceWriteTime(const std::string& path)
{
    std::error_code ec;
    const auto writeTime = std::filesystem::last_write_time(path, ec);
    return ec ? (std::filesystem::file_time_type::min)() : writeTime;
}

} // namespace

void AssetManager::Init(Rhi::Device& device)
{
    m_device  = &device;
    SE_LOG_INFO("AssetManager initialised");
}

AssetHandle<Mesh> AssetManager::FindMesh(const std::string& path)
{
    auto meshIt = m_meshes.find(path);
    if (meshIt == m_meshes.end())
        return {};

    auto mesh = meshIt->second;

    auto timeIt = m_meshWriteTimes.find(path);
    if (timeIt == m_meshWriteTimes.end() || timeIt->second != SourceWriteTime(path))
    {
        SE_LOG_INFO("AssetManager: source mesh changed; invalidating '%s'", path.c_str());
        m_meshes.erase(meshIt);
        m_meshWriteTimes.erase(path);
        m_colliders.erase(path);
        return {};
    }

    return mesh;
}

void AssetManager::CacheMesh(const std::string& path, const AssetHandle<Mesh>& mesh)
{
    if (!mesh)
        return;

    m_meshes[path] = mesh;
    m_meshWriteTimes[path] = SourceWriteTime(path);
}

AssetHandle<Texture2D> AssetManager::FindTexture(const std::string& path)
{
    auto it = m_textures.find(path);
    return it != m_textures.end() ? it->second : AssetHandle<Texture2D>{};
}

void AssetManager::CacheTexture(const std::string& path, const AssetHandle<Texture2D>& texture)
{
    if (texture) m_textures[path] = texture;
}

AssetHandle<Texture2D> AssetManager::UploadTexture(const std::string& path, const TextureSourceData& source)
{
    if (auto cached = FindTexture(path))
        return cached;
    std::weak_ptr<Texture2D>& shared = m_texturesByContent[source.contentHash];
    AssetHandle<Texture2D> texture = shared.lock();
    if (!texture)
    {
        texture = std::make_shared<Texture2D>();
        if (!texture->Upload(*m_device, source))
            return {};
        shared = texture;
    }
    m_textures[path] = texture;
    return texture;
}

std::shared_ptr<const StaticMeshCollider> AssetManager::FindCollider(const std::string& path)
{
    if (!FindMesh(path)) // shares the mesh's staleness check
        return {};
    const auto it = m_colliders.find(path);
    return it != m_colliders.end() ? it->second : nullptr;
}

void AssetManager::CacheCollider(const std::string& path,
                                 std::shared_ptr<const StaticMeshCollider> collider)
{
    if (collider) m_colliders[path] = std::move(collider);
}

AssetCacheSnapshot AssetManager::CaptureSnapshot()
{
    AssetCacheSnapshot snapshot;
    std::vector<std::string> meshPaths;
    meshPaths.reserve(m_meshes.size());
    for (const auto& entry : m_meshes) meshPaths.push_back(entry.first);
    for (const auto& path : meshPaths)
        if (auto mesh = FindMesh(path))
        {
            snapshot.meshes.emplace(path, std::move(mesh));
            if (auto collider = m_colliders.find(path); collider != m_colliders.end())
                snapshot.colliders.emplace(path, collider->second);
        }

    snapshot.textures = m_textures;
    return snapshot;
}

void AssetManager::ReleaseUnused()
{
    const size_t before = m_meshes.size() + m_textures.size();
    for (auto it = m_meshes.begin(); it != m_meshes.end();)
    {
        if (it->second.use_count() > 1)
        {
            ++it;
            continue;
        }
        m_meshWriteTimes.erase(it->first);
        m_colliders.erase(it->first);
        it = m_meshes.erase(it);
    }
    std::unordered_map<const Texture2D*, long> paths; // files with the same content share a texture
    for (const auto& [path, texture] : m_textures)
        ++paths[texture.get()];
    for (auto it = m_textures.begin(); it != m_textures.end();)
        it = it->second.use_count() > paths[it->second.get()] ? std::next(it) : m_textures.erase(it);
    for (auto it = m_texturesByContent.begin(); it != m_texturesByContent.end();)
        it = it->second.expired() ? m_texturesByContent.erase(it) : std::next(it);
    if (const size_t released = before - m_meshes.size() - m_textures.size())
        SE_LOG_INFO("AssetManager: released %zu unused assets", released);
}

AssetHandle<Texture2D> AssetManager::GetDefaultWhite()
{
    if (auto h = m_defaultWhite.lock()) return h;
    auto tex = std::make_shared<Texture2D>();
    uint8_t px[4] = { 255, 255, 255, 255 };
    tex->CreateFromMemory(*m_device, px, 1, 1);
    m_defaultWhite = tex;
    return tex;
}

AssetHandle<Texture2D> AssetManager::GetDefaultBlack()
{
    if (auto h = m_defaultBlack.lock()) return h;
    auto tex = std::make_shared<Texture2D>();
    uint8_t px[4] = { 0, 0, 0, 255 };
    tex->CreateFromMemory(*m_device, px, 1, 1);
    m_defaultBlack = tex;
    return tex;
}

AssetHandle<Texture2D> AssetManager::GetDefaultNormal()
{
    if (auto h = m_defaultNormal.lock()) return h;
    auto tex = std::make_shared<Texture2D>();
    uint8_t px[4] = { 128, 128, 255, 255 };
    tex->CreateFromMemory(*m_device, px, 1, 1);
    m_defaultNormal = tex;
    return tex;
}

uint32_t AssetManager::CachedMeshCount() const
{
    return static_cast<uint32_t>(m_meshes.size());
}

uint32_t AssetManager::CachedTextureCount() const
{
    return static_cast<uint32_t>(m_textures.size());
}

} // namespace SE
