#pragma once
#include "Engine/RHI/Rhi.h"
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include "Engine/Renderer/Mesh.h"
#include "Engine/Renderer/Texture2D.h"

namespace SE {

struct StaticMeshCollider; // Engine/Physics/PhysicsWorld.h

template<typename T>
using AssetHandle = std::shared_ptr<T>;

struct AssetCacheSnapshot
{
    std::unordered_map<std::string, AssetHandle<Mesh>> meshes;
    std::unordered_map<std::string, AssetHandle<Texture2D>> textures;
    std::unordered_map<std::string, std::shared_ptr<const StaticMeshCollider>> colliders;
};

class AssetManager
{
public:
    void Init(Rhi::Device& device);

    AssetHandle<Mesh>      FindMesh  (const std::string&  path);
    AssetHandle<Texture2D> FindTexture(const std::string& path);
    void CacheMesh(const std::string& path, const AssetHandle<Mesh>& mesh);
    void CacheTexture(const std::string& path, const AssetHandle<Texture2D>& texture);
    // The cached texture of the path, else a new one. Files with the same content share one texture. Null when
    // the upload fails.
    AssetHandle<Texture2D> UploadTexture(const std::string& path, const TextureSourceData& source);
    // Level collision built from a cached mesh; invalidated with that mesh.
    std::shared_ptr<const StaticMeshCollider> FindCollider(const std::string& path);
    void CacheCollider(const std::string& path, std::shared_ptr<const StaticMeshCollider> collider);
    AssetCacheSnapshot CaptureSnapshot();
    // Drops the meshes and textures that only the cache still holds.
    void ReleaseUnused();

    // Fallback 1×1 textures for submeshes missing a particular map.
    AssetHandle<Texture2D> GetDefaultWhite();    // flat white albedo / roughness (all channels = 1.0)
    AssetHandle<Texture2D> GetDefaultBlack();    // flat black metallic  (all channels = 0.0)
    AssetHandle<Texture2D> GetDefaultNormal();   // flat tangent-space normal (128,128,255)

    uint32_t CachedMeshCount()    const;
    uint32_t CachedTextureCount() const;

private:
    Rhi::Device*         m_device  = nullptr;
    std::unordered_map<std::string, AssetHandle<Mesh>> m_meshes;
    std::unordered_map<std::string, std::filesystem::file_time_type> m_meshWriteTimes;
    std::unordered_map<std::string, AssetHandle<Texture2D>> m_textures;
    std::unordered_map<uint64_t, std::weak_ptr<Texture2D>> m_texturesByContent;
    std::unordered_map<std::string, std::shared_ptr<const StaticMeshCollider>> m_colliders;
    std::weak_ptr<Texture2D> m_defaultWhite;
    std::weak_ptr<Texture2D> m_defaultBlack;
    std::weak_ptr<Texture2D> m_defaultNormal;
};

} // namespace SE
