#include "Engine/Scene/SceneRuntime.h"
#include "Engine/AI/Traffic.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Scene/Entity.h"
#include "Engine/Scene/LevelDependencyPlan.h"
#include "Engine/Scene/Scene.h"

namespace SE {

namespace {

// Render meshes, sound definition and camera mounts of a vehicle definition
// ("visual", "audio" and "cameras"), resolved relative to the definition file.
// The physics side is read by LoadVehicleDesc.
struct VehicleVisual
{
    std::string                                      bodyMesh;
    std::string                                      steeringWheelMesh; // optional, modelled around pivot
    std::array<std::string, VehicleDesc::WheelCount> wheelMeshes;   // modelled around the wheel center
    std::array<std::string, VehicleDesc::WheelCount> spindleMeshes; // same origin; empty when absent
    std::string                                      sound;         // FoxVehicleSound file; empty when absent
    std::unordered_map<std::string, DirectX::XMFLOAT3> cameraMounts; // optional "cameras" block, vehicle space
    std::vector<SceneRuntime::VehicleMirrorDesc> mirrors; // optional "mirrors" list
    std::vector<SceneRuntime::VehicleLightDesc> headlights; // optional "headlights" list
    std::vector<SceneRuntime::VehicleLightDesc> taillights; // optional "taillights" list
    std::vector<SceneRuntime::VehicleLampDesc>  lamps;      // optional "lamps" list
};

// Reads one list of spot lights ("headlights" or "taillights") from the definition: each entry
// needs vehicle-space "position" and "direction"; the rest overrides `defaults`.
bool ParseVehicleLights(const nlohmann::json& j, const char* key, const SceneRuntime::VehicleLightDesc& defaults,
                        const std::string& path, std::vector<SceneRuntime::VehicleLightDesc>& out,
                        std::string& error)
{
    if (!j.contains(key))
        return true;
    const std::string where = path + ": \"" + key + "\" ";
    const auto& list = j.at(key);
    if (!list.is_array())
    {
        error = where + "must be an array";
        return false;
    }
    for (const auto& entry : list)
    {
        SceneRuntime::VehicleLightDesc light = defaults;
        const auto& position  = entry.at("position");
        const auto& direction = entry.at("direction");
        if (!position.is_array() || position.size() != 3 ||
            !direction.is_array() || direction.size() != 3)
        {
            error = where + "needs \"position\" [x, y, z] and \"direction\" [x, y, z] in vehicle space";
            return false;
        }
        light.position = { position[0].get<float>(), position[1].get<float>(), position[2].get<float>() };
        const DirectX::XMVECTOR dirV = DirectX::XMVectorSet(
            direction[0].get<float>(), direction[1].get<float>(), direction[2].get<float>(), 0.0f);
        if (DirectX::XMVectorGetX(DirectX::XMVector3Length(dirV)) < 1e-4f)
        {
            error = where + "needs a non-zero \"direction\"";
            return false;
        }
        DirectX::XMStoreFloat3(&light.direction, DirectX::XMVector3Normalize(dirV));
        if (entry.contains("color"))
        {
            const auto& c = entry.at("color");
            if (!c.is_array() || c.size() != 3)
            {
                error = where + "\"color\" must be [r, g, b]";
                return false;
            }
            light.color = { c[0].get<float>(), c[1].get<float>(), c[2].get<float>() };
        }
        light.intensity = entry.value("intensity", light.intensity);
        light.range     = entry.value("range", light.range);
        if (!(light.intensity >= 0.0f) || !(light.range > 0.0f))
        {
            error = where + "\"intensity\" must be >= 0 and \"range\" must be > 0";
            return false;
        }
        light.innerAngle = entry.value("innerAngle", light.innerAngle);
        light.outerAngle = entry.value("outerAngle", light.outerAngle);
        // Half-angles from the beam axis; 90 or more is not a cone.
        for (const float angle : { light.innerAngle, light.outerAngle })
            if (!(angle >= 0.0f && angle < 90.0f))
            {
                error = where + "angles are measured from the beam axis and must be in [0, 90) degrees";
                return false;
            }
        light.shadowBias = entry.value("shadowBias", light.shadowBias);
        light.volumetricIntensity = entry.value("volumetricIntensity", light.volumetricIntensity);
        if (!(light.volumetricIntensity >= 0.0f))
        {
            error = where + "\"volumetricIntensity\" must be >= 0";
            return false;
        }
        out.push_back(light);
    }
    return true;
}

bool LoadVehicleVisual(const std::string& path, VehicleVisual& out, std::string& error)
{
    namespace fs = std::filesystem;
    std::ifstream file(path);
    const nlohmann::json j = nlohmann::json::parse(file, nullptr, false);
    if (!file || j.is_discarded())
    {
        error = "Cannot read " + path;
        return false;
    }
    const fs::path dir = fs::path(path).parent_path();
    auto resolve = [&dir](const nlohmann::json& rel) {
        return (dir / rel.get<std::string>()).generic_string();
    };
    static const char* k_wheelKeys[VehicleDesc::WheelCount] = { "fl", "fr", "rl", "rr" };
    try
    {
        const nlohmann::json& visual = j.at("visual");
        out.bodyMesh = resolve(visual.at("body"));
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
            out.wheelMeshes[w] = resolve(visual.at("wheels").at(k_wheelKeys[w]));
        if (visual.contains("spindles"))
            for (int w = 0; w < VehicleDesc::WheelCount; ++w)
                out.spindleMeshes[w] = resolve(visual.at("spindles").at(k_wheelKeys[w]));
        if (visual.contains("steeringWheel"))
            out.steeringWheelMesh = resolve(visual.at("steeringWheel").at("mesh"));
        if (j.contains("audio"))
            out.sound = resolve(j.at("audio"));
        if (j.contains("cameras"))
            for (const auto& [name, point] : j.at("cameras").items())
            {
                if (name != "driver" && name != "bumper")
                {
                    error = path + ": \"cameras\" has unknown mount \"" + name + "\" (expected \"driver\" or \"bumper\")";
                    return false;
                }
                if (!point.is_array() || point.size() != 3)
                {
                    error = path + ": \"cameras\"/\"" + name + "\" must be [x, y, z] in vehicle space";
                    return false;
                }
                out.cameraMounts[name] = { point[0].get<float>(), point[1].get<float>(), point[2].get<float>() };
            }
        if (j.contains("mirrors"))
            for (const auto& entry : j.at("mirrors"))
            {
                SceneRuntime::VehicleMirrorDesc mirror;
                mirror.name = entry.at("name").get<std::string>();
                const auto& position = entry.at("position");
                const auto& normal   = entry.at("normal");
                const auto& size     = entry.at("size");
                const std::string where = path + ": \"mirrors\"/\"" + mirror.name + "\" ";
                if (!position.is_array() || position.size() != 3 || !normal.is_array() || normal.size() != 3 ||
                    !size.is_array() || size.size() != 2)
                {
                    error = where + "needs \"position\" [x, y, z], \"normal\" [x, y, z] and \"size\" [width, height]";
                    return false;
                }
                mirror.position = { position[0].get<float>(), position[1].get<float>(), position[2].get<float>() };
                mirror.size = { size[0].get<float>(), size[1].get<float>() };
                const DirectX::XMVECTOR facing = DirectX::XMVectorSet(
                    normal[0].get<float>(), normal[1].get<float>(), normal[2].get<float>(), 0.0f);
                if (DirectX::XMVectorGetX(DirectX::XMVector3Length(facing)) < 1e-4f ||
                    !(mirror.size.x > 0.0f) || !(mirror.size.y > 0.0f))
                {
                    error = where + "needs a non-zero \"normal\" and a positive \"size\"";
                    return false;
                }
                DirectX::XMStoreFloat3(&mirror.normal, DirectX::XMVector3Normalize(facing));
                mirror.aim = mirror.normal;
                if (entry.contains("aim"))
                {
                    const auto& aim = entry.at("aim");
                    if (!aim.is_array() || aim.size() != 3)
                    {
                        error = where + "\"aim\" must be [x, y, z] in vehicle space";
                        return false;
                    }
                    const DirectX::XMVECTOR tilted = DirectX::XMVectorSet(
                        aim[0].get<float>(), aim[1].get<float>(), aim[2].get<float>(), 0.0f);
                    // The reflection plane must face the same way as the glass.
                    if (DirectX::XMVectorGetX(DirectX::XMVector3Length(tilted)) < 1e-4f ||
                        DirectX::XMVectorGetX(DirectX::XMVector3Dot(DirectX::XMVector3Normalize(tilted), facing)) <= 0.0f)
                    {
                        error = where + "needs a non-zero \"aim\" facing the same way as \"normal\"";
                        return false;
                    }
                    DirectX::XMStoreFloat3(&mirror.aim, DirectX::XMVector3Normalize(tilted));
                }
                if (entry.contains("outline"))
                {
                    const auto& outline = entry.at("outline");
                    if (!outline.is_array() || outline.size() < 3 || outline.size() > k_maxMirrorOutline)
                    {
                        error = where + "\"outline\" must list 3 to " + std::to_string(k_maxMirrorOutline) +
                                " [right, up] corners";
                        return false;
                    }
                    // The rectangle is the quad that gets drawn: a corner beyond it would be cut off.
                    const float slack = 1e-3f;
                    for (const auto& corner : outline)
                    {
                        if (!corner.is_array() || corner.size() != 2)
                        {
                            error = where + "\"outline\" corners must be [right, up] in metres from \"position\"";
                            return false;
                        }
                        const DirectX::XMFLOAT2 point = { corner[0].get<float>(), corner[1].get<float>() };
                        if (std::fabs(point.x) > 0.5f * mirror.size.x + slack ||
                            std::fabs(point.y) > 0.5f * mirror.size.y + slack)
                        {
                            error = where + "\"outline\" has a corner outside the \"size\" rectangle";
                            return false;
                        }
                        mirror.outline.push_back(point);
                    }
                }
                mirror.reflectivity = entry.value("reflectivity", mirror.reflectivity);
                mirror.resolution = (std::min)(2048u, (std::max)(64u, entry.value("resolution", mirror.resolution)));
                out.mirrors.push_back(std::move(mirror));
            }
        SceneRuntime::VehicleLightDesc tailDefaults;
        tailDefaults.direction  = { 0.0f, -0.35f, -1.0f };
        tailDefaults.color      = { 1.0f, 0.02f, 0.02f };
        tailDefaults.intensity  = 0.01f;
        tailDefaults.range      = 8.0f;
        tailDefaults.innerAngle = 35.0f;
        tailDefaults.outerAngle = 70.0f;
        if (!ParseVehicleLights(j, "headlights", SceneRuntime::VehicleLightDesc{}, path, out.headlights, error) ||
            !ParseVehicleLights(j, "taillights", tailDefaults, path, out.taillights, error))
            return false;
        if (j.contains("lamps"))
        {
            const auto& lamps = j.at("lamps");
            const std::string where = path + ": \"lamps\" ";
            if (!lamps.is_array() || lamps.size() > SceneRuntime::k_maxVehicleLamps)
            {
                error = where + "must be an array of at most " + std::to_string(SceneRuntime::k_maxVehicleLamps) + " entries";
                return false;
            }
            for (const auto& entry : lamps)
            {
                SceneRuntime::VehicleLampDesc lamp;
                const std::string role = entry.at("role").get<std::string>();
                if (role == "head")
                {
                    lamp.role = SceneRuntime::VehicleLampRole::Head;
                    lamp.offLevel = 0.15f; // LMU keeps the LED modules glowing with the headlights off
                }
                else if (role == "tail")
                {
                    lamp.role = SceneRuntime::VehicleLampRole::Tail;
                    lamp.intensity = 9.0f;
                }
                else if (role == "brake")
                {
                    lamp.role = SceneRuntime::VehicleLampRole::Brake;
                    lamp.intensity = 8.0f;
                }
                else
                {
                    error = where + "\"role\" must be \"head\", \"tail\" or \"brake\"";
                    return false;
                }
                lamp.mesh = resolve(entry.at("mesh"));
                lamp.intensity = entry.value("intensity", lamp.intensity);
                lamp.offLevel  = entry.value("offLevel", lamp.offLevel);
                if (entry.contains("color"))
                {
                    const auto& c = entry.at("color");
                    if (!c.is_array() || c.size() != 3)
                    {
                        error = where + "\"color\" must be [r, g, b]";
                        return false;
                    }
                    lamp.color = { c[0].get<float>(), c[1].get<float>(), c[2].get<float>() };
                }
                if (!(lamp.intensity >= 0.0f) || !(lamp.offLevel >= 0.0f && lamp.offLevel <= 1.0f))
                {
                    error = where + "\"intensity\" must be >= 0 and \"offLevel\" in [0, 1]";
                    return false;
                }
                out.lamps.push_back(std::move(lamp));
            }
        }
    }
    catch (const nlohmann::json::exception& e)
    {
        error = path + ": " + e.what();
        return false;
    }
    return true;
}

// The sound is optional: the generated samples are not in the repository, so
// a definition naming a missing sound spawns silent.
bool LoadVehicleSound(const std::string& vehiclePath, const std::string& path, VehicleSoundDesc& out)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
    {
        SE_LOG_WARN("Vehicle %s has no sound: %s is missing (run Tools/External/LMU/export_lmu_audio.py)",
                    vehiclePath.c_str(), path.c_str());
        return false;
    }
    std::string error;
    if (!LoadVehicleSoundDesc(path, out, &error))
    {
        SE_LOG_ERROR("Vehicle %s has no sound: %s", vehiclePath.c_str(), error.c_str());
        return false;
    }
    return true;
}

constexpr float k_listenerVelocitySeconds = 0.1f; // camera velocity smoothing
constexpr float k_cameraCutSpeed          = 200.0f; // m/s; faster camera moves are cuts
constexpr const char* k_tireSmokeTexture         = "Assets/Particles/tire_smoke.dds";
constexpr const char* k_tireSkidTexture          = "Assets/Particles/tire_skid.dds";

AssetHandle<Texture2D> LoadTextureByPath(AssetManager& assets, ID3D11Device* device, const char* path)
{
    const std::string normalized = LevelDependencyPlan::NormalizePath(path);
    const std::wstring wide(normalized.begin(), normalized.end());
    if (auto cached = assets.FindTexture(wide))
        return cached;
    TextureSourceData source;
    if (!Texture2D::Decode(wide.c_str(), source))
        return {};
    auto texture = std::make_shared<Texture2D>();
    if (!texture->Upload(device, source))
        return {};
    assets.CacheTexture(wide, texture);
    return texture;
}

void ConfigureTireSmokeEmitter(ParticleSystem& ps, const AssetHandle<Texture2D>& texture)
{
    auto& cfg = ps.config;
    cfg.emitRate        = 0.0f;
    cfg.maxParticles    = 512; // a 200 km/h lockup's trail plus the cloud it leaves
    cfg.lifetimeMin     = 1.6f;
    cfg.lifetimeMax     = 2.8f;
    cfg.sizeStart       = 0.42f;
    cfg.sizeEnd         = 2.8f;
    cfg.colorStart      = { 0.62f, 0.64f, 0.68f, 0.36f };
    cfg.colorEnd        = { 0.58f, 0.61f, 0.66f, 0.0f };
    cfg.gravity         = { 0.0f, 0.30f, 0.0f };
    cfg.spawnRadius     = 0.18f;
    cfg.spawnShape      = 0;
    cfg.softDistance    = 0.75f;
    cfg.blendMode       = 1;
    cfg.drag            = 1.8f;
    cfg.shaderMode      = 2;
    cfg.emitMode        = 0;
    cfg.randomRotation  = true;
    cfg.lightingInfluence = 1.0f;
    if (texture)
        ps.SetTexture(texture);
}

} // namespace

uint32_t SceneRuntime::RequestVehicleSpawn(const std::string& vehiclePath,
                                           const DirectX::XMFLOAT3& groundPosition, float yawDeg)
{
    m_vehicleSpawnError.clear();
    if (!m_assets)
    {
        m_vehicleSpawnError = "no scene runtime is available";
        return 0;
    }
    auto pending = std::make_unique<PendingVehicle>();
    VehicleVisual visual;
    if (!LoadVehicleDesc(vehiclePath, pending->desc, &m_vehicleSpawnError) ||
        !LoadVehicleVisual(vehiclePath, visual, m_vehicleSpawnError))
    {
        SE_LOG_ERROR("Vehicle spawn failed: %s", m_vehicleSpawnError.c_str());
        return 0;
    }
    pending->id = m_nextVehicleId++;
    pending->definitionPath = vehiclePath;
    pending->groundPosition = groundPosition;
    pending->yawDeg = yawDeg;
    pending->cameraMounts = std::move(visual.cameraMounts);
    pending->mirrors = std::move(visual.mirrors);
    pending->headlights = std::move(visual.headlights);
    pending->taillights = std::move(visual.taillights);
    pending->lampDescs = std::move(visual.lamps);
    if (m_audio && m_audio->IsAvailable() && !visual.sound.empty())
        pending->hasSound = LoadVehicleSound(vehiclePath, visual.sound, pending->sound);

    pending->meshPaths[0] = visual.bodyMesh;
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        pending->meshPaths[1 + w] = visual.wheelMeshes[w];
        pending->meshPaths[1 + VehicleDesc::WheelCount + w] = visual.spindleMeshes[w];
    }
    pending->meshPaths[1 + 2 * VehicleDesc::WheelCount] = visual.steeringWheelMesh;
    const uint32_t id = pending->id;
    m_pendingVehicles.push_back(std::move(pending));
    // Plan this car's racing lines on the level's track (cached in Cache/AI; a no-op once requested).
    if (track)
        RequestRacingLines(vehiclePath);
    return id;
}

bool SceneRuntime::StartVehicleMeshes(PendingVehicle& pending)
{
    pending.started = true;
    const AssetCacheSnapshot cache = m_assets->CaptureSnapshot();
    bool started = true;
    for (size_t i = 0; i < pending.meshPaths.size(); ++i)
        if (!pending.meshPaths[i].empty())
            started &= pending.meshes[i].Start(pending.meshPaths[i], cache);
    for (size_t i = 0; i < pending.lampDescs.size(); ++i)
        started &= pending.lampMeshes[i].Start(pending.lampDescs[i].mesh, cache);
    return started;
}

void SceneRuntime::FailPendingVehicle(const std::string& error)
{
    SE_LOG_ERROR("Vehicle spawn failed: %s", error.c_str());
    m_failedVehicleSpawns[m_pendingVehicles.front()->id] = error;
    m_pendingVehicles.pop_front();
}

SceneRuntime::VehicleSpawnState SceneRuntime::GetVehicleSpawnState(uint32_t id) const
{
    for (const auto& pending : m_pendingVehicles)
        if (pending->id == id)
            return VehicleSpawnState::Loading;
    return m_failedVehicleSpawns.count(id) != 0 ? VehicleSpawnState::Failed : VehicleSpawnState::Idle;
}

std::string SceneRuntime::GetVehicleSpawnError(uint32_t id) const
{
    const auto found = m_failedVehicleSpawns.find(id);
    return found != m_failedVehicleSpawns.end() ? found->second : std::string();
}

SceneRuntime::VehicleInstance* SceneRuntime::FindVehicle(uint32_t id)
{
    for (const auto& vehicle : vehicles)
        if (vehicle->id == id)
            return vehicle.get();
    return nullptr;
}

const SceneRuntime::VehicleInstance* SceneRuntime::FindVehicle(uint32_t id) const
{
    for (const auto& vehicle : vehicles)
        if (vehicle->id == id)
            return vehicle.get();
    return nullptr;
}

void SceneRuntime::RemoveVehicles()
{
    for (const auto& instance : vehicles)
    {
        instance->vehicle->Shutdown();
        world.GetScene().DestroyEntity(instance->entity);
    }
    vehicles.clear();
    m_traffic.reset();
    tireMarks.Clear();
    m_pendingVehicles.clear();
    m_failedVehicleSpawns.clear();
    m_vehicleSpawnError.clear();
}

void SceneRuntime::PumpVehicleSpawn()
{
    if (m_pendingVehicles.empty())
        return;
    PendingVehicle& pending = *m_pendingVehicles.front();
    if (!pending.started && !StartVehicleMeshes(pending))
    {
        FailPendingVehicle("could not start importing the meshes of " + pending.desc.name);
        return;
    }
    bool complete = true;
    const auto pumpMesh = [&](MeshAddOperation& op) {
        if (op.GetState() == MeshAddState::Idle)
            return true;
        op.PumpUploads(m_renderer->GetDevice(), *m_assets);
        const MeshAddState state = op.GetState();
        if (state == MeshAddState::Failed)
        {
            FailPendingVehicle(op.GetPath() + ": " + op.GetError());
            return false;
        }
        complete &= state == MeshAddState::Complete;
        return true;
    };
    for (auto& op : pending.meshes)
        if (!pumpMesh(op))
            return;
    for (auto& op : pending.lampMeshes)
        if (!pumpMesh(op))
            return;
    if (!complete)
        return;

    auto instance = std::make_unique<VehicleInstance>();
    instance->id = pending.id;
    instance->cameraMounts = std::move(pending.cameraMounts);
    instance->headlights = std::move(pending.headlights);
    instance->taillights = std::move(pending.taillights);
    instance->headlightsOn = !instance->headlights.empty() || !pending.lampDescs.empty();
    instance->mirrors.resize(pending.mirrors.size());
    for (size_t i = 0; i < pending.mirrors.size(); ++i)
    {
        SceneRuntime::VehicleMirror& mirror = instance->mirrors[i];
        mirror.desc = std::move(pending.mirrors[i]);
        const uint32_t width  = mirror.desc.resolution;
        const uint32_t height = (std::max)(16u, static_cast<uint32_t>(
            std::lround(width * mirror.desc.size.y / mirror.desc.size.x)));
        // Mipmapped: the image is usually larger than the mirror on screen, and plain
        // bilinear sampling of a minified image makes its edges crawl as the car moves.
        if (!mirror.image.Init(m_renderer->GetDevice(), width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
                               /*withDepth=*/true, /*depthReadable=*/false, /*generateMips=*/true))
            SE_LOG_WARN("Vehicle %s: mirror '%s' has no image target; it stays a plain surface",
                        pending.desc.name.c_str(), mirror.desc.name.c_str());
    }
    auto takePart = [&pending](size_t index, VehiclePart& part) {
        if (pending.meshes[index].GetState() != MeshAddState::Complete)
            return;
        std::unique_ptr<MeshAddOperation::Result> result = pending.meshes[index].TakeResult();
        part.mesh      = std::move(result->mesh);
        part.materials = std::move(result->materials);
        // Alpha-tested/transparent glass must be filtered out of the shadow passes
        // exactly like level meshes; vehicle parts are otherwise opaque casters.
        part.shadowSubMeshes = BuildShadowSubMeshes(part.materials);
    };
    takePart(0, instance->body);
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        takePart(1 + w, instance->wheels[w]);
        takePart(1 + VehicleDesc::WheelCount + w, instance->spindles[w]);
    }
    takePart(1 + 2 * VehicleDesc::WheelCount, instance->steeringWheel);
    instance->lamps.resize(pending.lampDescs.size());
    for (size_t i = 0; i < pending.lampDescs.size(); ++i)
    {
        std::unique_ptr<MeshAddOperation::Result> result = pending.lampMeshes[i].TakeResult();
        instance->lamps[i].desc = std::move(pending.lampDescs[i]);
        instance->lamps[i].part.mesh      = std::move(result->mesh);
        instance->lamps[i].part.materials = std::move(result->materials);
        for (ForwardPipeline::SubMat& material : instance->lamps[i].part.materials)
            material.emissiveColor = instance->lamps[i].desc.color;
    }

    Entity* entity = world.GetScene().CreateEntity(pending.desc.name);
    instance->entity = entity->GetID();
    instance->definitionPath = pending.definitionPath;
    instance->transform = entity->AddComponent<TransformComponent>();
    auto* body3d = entity->AddComponent<RigidBodyComponent>();
    instance->transform->position = pending.groundPosition;
    instance->transform->eulerDeg = { 0.0f, pending.yawDeg, 0.0f };
    instance->vehicle = std::make_unique<Vehicle>();
    std::string initError;
    if (!instance->vehicle->Init(physicsWorld, pending.desc, instance->transform, body3d, &initError))
    {
        world.GetScene().DestroyEntity(instance->entity);
        FailPendingVehicle(initError);
        return;
    }
    instance->vehicle->SetSurfaces(surfaces);
    if (pending.hasSound)
    {
        std::string soundError;
        auto sound = std::make_unique<VehicleSound>();
        if (sound->Init(*m_audio, pending.sound, &soundError))
            instance->sound = std::move(sound);
        else
            SE_LOG_ERROR("Vehicle %s has no sound: %s", pending.desc.name.c_str(), soundError.c_str());
    }
    if (m_renderer && m_shaders && m_assets)
    {
        const AssetHandle<Texture2D> smokeTex = LoadTextureByPath(*m_assets, m_renderer->GetDevice(), k_tireSmokeTexture);
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        {
            auto ps = std::make_unique<ParticleSystem>();
            ConfigureTireSmokeEmitter(*ps, smokeTex);
            if (ps->Init(m_renderer->GetDevice(), *m_shaders))
                instance->tireSmoke[w] = std::move(ps);
        }
        if (tireMarks.GetSegmentCount() == 0 && vehicles.empty())
            tireMarks.Init(m_renderer->GetDevice(),
                           LoadTextureByPath(*m_assets, m_renderer->GetDevice(), k_tireSkidTexture));
        if (!m_lineAssistReady)
            m_lineAssistReady = lineAssist.Init(m_renderer->GetDevice(), *m_assets);
    }
    SE_LOG_INFO("Vehicle spawned: %s", pending.desc.name.c_str());
    vehicles.push_back(std::move(instance));
    m_pendingVehicles.pop_front();
    SyncTraffic();
}

std::shared_ptr<Traffic> SceneRuntime::GetTraffic()
{
    if (!m_traffic && track)
    {
        m_traffic = std::make_shared<Traffic>(track);
        SyncTraffic();
    }
    return m_traffic;
}

void SceneRuntime::SyncTraffic()
{
    if (!m_traffic)
        return;
    std::vector<const Vehicle*> cars;
    cars.reserve(vehicles.size());
    for (const auto& instance : vehicles)
        cars.push_back(instance->vehicle.get());
    m_traffic->SetVehicles(cars);
}

void SceneRuntime::UpdateVehicleLamps()
{
    for (const auto& instance : vehicles)
    {
        instance->braking = instance->vehicle->GetInput().brake > 0.05f;
        for (VehicleInstance::Lamp& lamp : instance->lamps)
        {
            float level = 0.0f;
            switch (lamp.desc.role)
            {
            case VehicleLampRole::Head:  level = instance->headlightsOn ? 1.0f : lamp.desc.offLevel; break;
            case VehicleLampRole::Tail:
                level = (instance->headlightsOn || instance->braking) ? 1.0f : lamp.desc.offLevel;
                break;
            case VehicleLampRole::Brake: level = (std::max)(instance->braking ? 1.0f : 0.0f, lamp.desc.offLevel); break;
            }
            lamp.lit = level > 0.0f;
            for (ForwardPipeline::SubMat& material : lamp.part.materials)
                material.emissiveIntensity = lamp.desc.intensity * level;
        }
    }
}

void SceneRuntime::UpdateVehicleSmoke(ID3D11DeviceContext* ctx, float dt)
{
    using namespace DirectX;
    for (const auto& instance : vehicles)
    {
        const VehicleTelemetry& tm = instance->vehicle->GetTelemetry();
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        {
            ParticleSystem* ps = instance->tireSmoke[w].get();
            if (!ps)
                continue;
            const WheelTelemetry& wt = tm.wheels[w];
            const float intensity = wt.smokeIntensity;
            if (intensity > 0.01f)
            {
                const XMVECTOR point  = XMLoadFloat3(&wt.contactPoint);
                const XMVECTOR normal = XMLoadFloat3(&wt.contactNormal);
                XMStoreFloat3(&ps->config.position, XMVectorAdd(point, XMVectorScale(normal, 0.10f)));

                XMVECTOR kick = XMVectorScale(XMLoadFloat3(&wt.slipVelocity), 0.20f);
                const float kickLen = XMVectorGetX(XMVector3Length(kick));
                constexpr float k_maxKickSpeed = 5.5f;
                if (kickLen > k_maxKickSpeed)
                    kick = XMVectorScale(kick, k_maxKickSpeed / kickLen);
                XMFLOAT3 k;
                XMStoreFloat3(&k, kick);

                const float spread = 0.45f + 0.85f * intensity;
                const float baseUp = (std::max)(k.y, 0.0f);
                ps->config.velocityMin = { k.x - spread, baseUp + 0.20f, k.z - spread };
                ps->config.velocityMax = { k.x + spread, baseUp + 0.85f + 0.75f * intensity, k.z + spread };
                ps->config.emitRate    = 3.0f + 57.0f * intensity;
                // Puffs ~0.4 m apart along the path, so a fast slide leaves a trail, not beads.
                ps->config.emitPerMeter = 2.5f;
                // Thick smoke from a sustained slide hangs around as a cloud.
                ps->config.lifetimeMin = 1.2f + 2.0f * intensity;
                ps->config.lifetimeMax = 1.8f + 3.2f * intensity;
                ps->config.sizeStart   = 0.28f + 0.30f * intensity;
                ps->config.sizeEnd     = 1.2f + 2.7f * intensity;
                ps->config.colorStart  = { 0.72f, 0.74f, 0.78f, 0.05f + 0.57f * intensity };
                ps->config.colorEnd    = { 0.68f, 0.71f, 0.76f, 0.0f };
            }
            else
            {
                ps->config.emitRate     = 0.0f;
                ps->config.emitPerMeter = 0.0f;
            }
            ps->Update(ctx, dt);
        }
    }
}

void SceneRuntime::UpdateVehicleTireMarks(ID3D11DeviceContext* ctx)
{
    for (const auto& instance : vehicles)
    {
        const VehicleTelemetry& tm = instance->vehicle->GetTelemetry();
        const VehicleDesc& desc    = instance->vehicle->GetDesc();
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
            tireMarks.UpdateWheel(instance->tireMarkTrails[w], tm.wheels[w], desc.wheels[w].radius * 0.95f);
    }
    tireMarks.Flush(ctx);
}

void SceneRuntime::UpdateDrivers()
{
    for (auto& instance : vehicles)
        if (instance->driver && !instance->driver->HasLines())
            if (std::shared_ptr<const RacingLineSet> set = GetRacingLines(instance->definitionPath))
                instance->driver->SetLines(std::move(set));
}

void SceneRuntime::UpdateLineAssist(ID3D11DeviceContext* ctx)
{
    if (!m_lineAssistReady)
        return;
    lineAssist.Hide();
    if (track)
    {
        for (auto& instance : vehicles)
        {
            if (!instance->lineAssist)
                continue;
            const std::shared_ptr<const RacingLineSet> set = GetRacingLines(instance->definitionPath);
            if (!set)
                break;
            lineAssist.Build(track->Main(), set, physicsWorld);
            const TrackProjection p = track->Main().Project(instance->transform->position, instance->trackHint);
            instance->trackHint = p.segment;
            lineAssist.Show(p.s, instance->vehicle->GetTelemetry().speed);
            break;
        }
    }
    lineAssist.Upload(ctx);
}

void SceneRuntime::UpdateAudio(float frameDt)
{
    using namespace DirectX;
    if (!m_audio || !m_audio->IsAvailable() || !camera)
        return;
    const bool paused = m_lastUpdateDt <= 0.0f;
    const XMVECTOR eye = XMLoadFloat3(&camera->eye);
    if (!paused && frameDt > 0.0f)
    {
        if (m_listenerValid)
        {
            const XMVECTOR velocity = XMVectorScale(XMVectorSubtract(eye, XMLoadFloat3(&m_listenerPosition)),
                                                    1.0f / frameDt);
            if (XMVectorGetX(XMVector3Length(velocity)) < k_cameraCutSpeed)
            {
                const float blend = 1.0f - expf(-frameDt / k_listenerVelocitySeconds);
                const XMVECTOR smoothed = XMLoadFloat3(&m_listenerVelocity);
                XMStoreFloat3(&m_listenerVelocity,
                              XMVectorAdd(smoothed, XMVectorScale(XMVectorSubtract(velocity, smoothed), blend)));
            }
        }
        XMStoreFloat3(&m_listenerPosition, eye);
        m_listenerValid = true;
    }

    AudioListener listener;
    listener.position = camera->eye;
    XMStoreFloat3(&listener.forward, XMVectorSubtract(XMLoadFloat3(&camera->target), eye));
    listener.up       = camera->up;
    listener.velocity = m_listenerVelocity;
    m_audio->SetListener(listener);

    for (const auto& instance : vehicles)
    {
        if (!instance->sound)
            continue;
        VehicleSound::Frame frame;
        frame.telemetry = &instance->vehicle->GetTelemetry();
        XMStoreFloat4x4(&frame.world, instance->transform->GetWorldMatrix());
        frame.velocity = physicsWorld.GetBodyState(instance->vehicle->GetBody()).linearVelocity;
        frame.dt       = frameDt;
        frame.paused   = paused;
        frame.onboard  = instance->onboardListener;
        instance->sound->Update(frame);
    }
    m_audio->CommitChanges();
}

} // namespace SE
