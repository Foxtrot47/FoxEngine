#include "Engine/Scene/SceneRuntime.h"
#include "Engine/RHI/D3D11Interop.h"

#include <algorithm>
#include "Engine/Renderer/Renderer.h"
#include "Engine/Scene/LevelRuntimeComponents.h"
#include "Engine/Scene/MeshMaterialUtil.h"

using namespace DirectX;

namespace SE {

namespace {

DecalInstance MakeDecalInstance(const LevelDecalDefinition& def, FXMMATRIX world,
                                const Texture2D* albedo, const Texture2D* normal, float opacityScale)
{
    DecalInstance out;
    XMStoreFloat4x4(&out.world, world);
    out.albedo = albedo;
    out.normal = normal;
    out.color = { def.color[0], def.color[1], def.color[2] };
    out.opacity = def.opacity * opacityScale;
    out.roughness = def.roughness;
    out.metallic = def.metallic;
    out.normalStrength = def.normalStrength;
    out.angleFadeStart = def.angleFadeStart;
    out.angleFadeEnd = def.angleFadeEnd;
    out.sortOrder = def.sortOrder;
    out.affectAlbedo = def.affectAlbedo;
    out.affectMaterial = def.affectMaterial;
    return out;
}

} // namespace

// --- Level decals ---------------------------------------------------------------

bool SceneRuntime::AddDecal(const XMFLOAT3& position)
{
    if (!HasScene())
        return false;
    LoadedDecal entry;
    entry.def.position = { position.x, position.y, position.z };
    entry.def.scale = { 2.0f, 1.0f, 2.0f };
    Entity* entity = world.GetScene().CreateEntity(entry.def.name);
    entity->AddComponent<LevelIdentityComponent>(0);
    entity->AddComponent<DecalComponent>(entry.def.decal);
    auto* transform = entity->AddComponent<TransformComponent>();
    transform->position = position;
    transform->scale = { entry.def.scale[0], entry.def.scale[1], entry.def.scale[2] };
    entry.transform = transform;
    decals.push_back(std::move(entry));
    return true;
}

SceneRuntime::LoadedDecal SceneRuntime::RemoveDecal(int index)
{
    if (index < 0 || index >= static_cast<int>(decals.size()))
        return {};
    LoadedDecal out = std::move(decals[index]);
    decals.erase(decals.begin() + index);
    return out;
}

void SceneRuntime::InsertDecal(int index, LoadedDecal decal)
{
    index = std::clamp(index, 0, static_cast<int>(decals.size()));
    decals.insert(decals.begin() + index, std::move(decal));
}

int SceneRuntime::DuplicateDecal(int index)
{
    if (index < 0 || index >= static_cast<int>(decals.size()))
        return -1;
    const LoadedDecal& source = decals[index];
    LoadedDecal copy;
    copy.def = source.def;
    copy.def.sourceEntityID = 0; // a fresh id is assigned on save
    copy.albedo = source.albedo;
    copy.normal = source.normal;

    Entity* entity = world.GetScene().CreateEntity(copy.def.name);
    entity->AddComponent<LevelIdentityComponent>(0);
    entity->AddComponent<DecalComponent>(copy.def.decal);
    auto* transform = entity->AddComponent<TransformComponent>();
    if (source.transform)
    {
        transform->position = source.transform->position;
        transform->eulerDeg = source.transform->eulerDeg;
        transform->scale    = source.transform->scale;
    }
    copy.transform = transform;
    decals.push_back(std::move(copy));
    return static_cast<int>(decals.size()) - 1;
}

void SceneRuntime::ReloadDecalTextures(int index)
{
    if (index < 0 || index >= static_cast<int>(decals.size()))
        return;
    LoadedDecal& decal = decals[index];
    Rhi::Device& device = m_renderer->GetRhi();
    decal.albedo = LoadTextureNow(*m_assets, device, decal.def.decal.albedo);
    decal.normal = LoadTextureNow(*m_assets, device, decal.def.decal.normal);
}

// --- Runtime decals --------------------------------------------------------------

uint32_t SceneRuntime::SpawnDecal(const RuntimeDecalDesc& desc)
{
    if (m_runtimeDecals.size() >= k_maxRuntimeDecals)
        m_runtimeDecals.erase(m_runtimeDecals.begin());
    RuntimeDecal decal;
    decal.id = m_nextDecalId++;
    if (m_nextDecalId == 0)
        m_nextDecalId = 1;
    decal.desc = desc;
    Rhi::Device& device = m_renderer->GetRhi();
    decal.albedo = LoadTextureNow(*m_assets, device, desc.decal.albedo);
    decal.normal = LoadTextureNow(*m_assets, device, desc.decal.normal);
    m_runtimeDecals.push_back(std::move(decal));
    return m_runtimeDecals.back().id;
}

bool SceneRuntime::DestroyDecal(uint32_t id)
{
    const auto it = std::find_if(m_runtimeDecals.begin(), m_runtimeDecals.end(),
                                 [id](const RuntimeDecal& decal) { return decal.id == id; });
    if (it == m_runtimeDecals.end())
        return false;
    m_runtimeDecals.erase(it);
    return true;
}

void SceneRuntime::ClearRuntimeDecals()
{
    m_runtimeDecals.clear();
}

void SceneRuntime::UpdateRuntimeDecals(float dt)
{
    for (RuntimeDecal& decal : m_runtimeDecals)
        decal.age += dt;
    m_runtimeDecals.erase(
        std::remove_if(m_runtimeDecals.begin(), m_runtimeDecals.end(), [](const RuntimeDecal& decal) {
            return decal.desc.lifetime > 0.0f && decal.age >= decal.desc.lifetime;
        }),
        m_runtimeDecals.end());
}

void SceneRuntime::PrepareDecals(ID3D11DeviceContext* ctx, XMFLOAT3 eye)
{
    m_frameDecals.clear();
    for (const LoadedDecal& decal : decals)
    {
        if (!decal.visible || !decal.transform || !decal.transform->GetOwner() ||
            !decal.transform->GetOwner()->active)
            continue;
        m_frameDecals.push_back(MakeDecalInstance(decal.def.decal, decal.transform->GetWorldMatrix(),
                                                  decal.albedo.get(), decal.normal.get(), 1.0f));
    }
    for (const RuntimeDecal& decal : m_runtimeDecals)
    {
        float fade = 1.0f;
        if (decal.desc.lifetime > 0.0f && decal.desc.fadeTime > 0.0f)
            fade = std::clamp((decal.desc.lifetime - decal.age) / decal.desc.fadeTime, 0.0f, 1.0f);
        m_frameDecals.push_back(MakeDecalInstance(decal.desc.decal, XMLoadFloat4x4(&decal.desc.world),
                                                  decal.albedo.get(), decal.normal.get(), fade));
    }
    decalRenderer.Prepare(ctx, m_frameDecals, eye);
}

} // namespace SE
