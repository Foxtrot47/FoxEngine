#include "Engine/Scene/SceneRuntime.h"
#include "Engine/AI/Traffic.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>
#include <nlohmann/json.hpp>
#include "Engine/Audio/AudioDevice.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Scene/Entity.h"
#include "Engine/Scene/LevelDependencyPlan.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneExtension.h"

namespace SE {

namespace {

// Render meshes, sound definition and camera mounts of a vehicle definition
// ("visual", "audio" and "cameras"), resolved relative to the definition file.
// The physics side is read by LoadVehicleDesc.
struct VehicleVisual
{
    std::string                                      bodyMesh;
    std::string                                      steeringWheelMesh; // optional, modelled around pivot
    std::string                                      driverMesh;        // optional
    std::unique_ptr<DriverRig>                       driverRig;         // optional, with driverMesh
    std::string                                      cockpitMesh;       // optional
    std::string                                      cockpitOutsideMesh; // optional, with cockpitMesh
    bool                                             cockpitAlways = false;
    CabinOcclusion::Desc                             cabin;             // optional, with cockpitMesh
    std::unique_ptr<VehicleDash::Definition>         dash;              // optional
    std::array<std::string, VehicleDesc::WheelCount> wheelMeshes;   // modelled around the wheel center
    std::array<std::string, VehicleDesc::WheelCount> spindleMeshes; // same origin; empty when absent
    VehicleSoundDesc                                 sound;         // optional "audio" block
    std::unordered_map<std::string, SceneRuntime::VehicleCameraMount> cameraMounts; // optional "cameras" block
    std::vector<SceneRuntime::VehicleMirrorDesc> mirrors; // optional "mirrors" list
    std::vector<SceneRuntime::VehicleLightDesc> headlights; // optional "headlights" list
    std::vector<SceneRuntime::VehicleLightDesc> taillights; // optional "taillights" list
    std::vector<SceneRuntime::VehicleLampDesc>  lamps;      // optional "lamps" list
    nlohmann::json                              game = nlohmann::json::object(); // optional "game", for the project's module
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

// Emission of the cockpit's screens (materials whose emissive texture is
// textures/dash_*): white text just below clipping at a daylight exposure, so the
// labels keep their colours and the panels' dark grey background stays dark.
constexpr float k_screenEmission = 0.3f;
constexpr float k_insideDistance = 0.4f;  // m from the driver's eye: the camera is the driver's
constexpr float k_armsDistance   = 25.0f; // m: farther drivers keep their last pose

std::string FileName(const std::string& path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void MarkCabin(SceneRuntime::VehiclePart& part)
{
    for (auto& material : part.materials)
        material.cabin = true;
}

// Puts the live readout on the part's display materials.
void ShowReadout(SceneRuntime::VehiclePart& part, const VehicleDash& dash)
{
    if (!part.mesh)
        return;
    for (uint32_t i = 0; i < part.materials.size() && i < part.mesh->GetSubMeshCount(); ++i)
        if (FileName(part.mesh->GetSubMeshInfo(i).emissive.path) == VehicleDash::k_readoutTexture)
            part.materials[i].albedo = part.materials[i].emissive = dash.GetTexture();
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
        if (visual.contains("driver"))
        {
            const nlohmann::json& driver = visual.at("driver");
            out.driverMesh = resolve(driver.at("mesh"));
            if (driver.contains("rig"))
            {
                out.driverRig = std::make_unique<DriverRig>();
                if (!out.driverRig->Load(resolve(driver.at("rig")), error))
                    return false;
            }
        }
        if (visual.contains("cockpit"))
        {
            const nlohmann::json& cockpit = visual.at("cockpit");
            out.cockpitMesh   = resolve(cockpit.at("mesh"));
            out.cockpitAlways = cockpit.value("always", false);
            if (cockpit.contains("outside"))
                out.cockpitOutsideMesh = resolve(cockpit.at("outside"));
            if (cockpit.contains("occlusion"))
            {
                const nlohmann::json& occlusion = cockpit.at("occlusion");
                const nlohmann::json& center = occlusion.at("center");
                const nlohmann::json& size   = occlusion.at("size");
                out.cabin.volume = resolve(occlusion.at("volume"));
                out.cabin.center = { center.at(0).get<float>(), center.at(1).get<float>(), center.at(2).get<float>() };
                out.cabin.size   = { size.at(0).get<float>(), size.at(1).get<float>(), size.at(2).get<float>() };
                out.cabin.range  = occlusion.at("range").get<float>();
            }
        }
        if (visual.contains("dash"))
        {
            out.dash = std::make_unique<VehicleDash::Definition>();
            if (!VehicleDash::LoadDefinition(resolve(visual.at("dash")), *out.dash, error))
                return false;
        }
        if (j.contains("game"))
        {
            out.game = j.at("game");
            if (!out.game.is_object())
            {
                error = path + ": \"game\" must be an object";
                return false;
            }
        }
        std::string soundError;
        if (j.contains("audio") && !ParseVehicleSoundDesc(j.at("audio"), dir.generic_string(), out.sound, &soundError))
        {
            error = path + ": " + soundError;
            return false;
        }
        if (j.contains("cameras"))
            for (const auto& [name, entry] : j.at("cameras").items())
            {
                if (name != "driver" && name != "bumper")
                {
                    error = path + ": \"cameras\" has unknown mount \"" + name + "\" (expected \"driver\" or \"bumper\")";
                    return false;
                }
                const nlohmann::json& point = entry.is_object() ? entry.at("position") : entry;
                if (!point.is_array() || point.size() != 3)
                {
                    error = path + ": \"cameras\"/\"" + name + "\" must be [x, y, z] in vehicle space, or an object "
                            "with that \"position\" and optional \"pitch\" and \"fov\" in degrees";
                    return false;
                }
                SceneRuntime::VehicleCameraMount mount;
                mount.position = { point[0].get<float>(), point[1].get<float>(), point[2].get<float>() };
                if (entry.is_object())
                {
                    mount.pitch = entry.value("pitch", 0.0f);
                    mount.fov   = entry.value("fov", 0.0f);
                }
                out.cameraMounts[name] = mount;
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
                mirror.hideCar = entry.value("hideCar", false);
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
                    lamp.offLevel = 0.15f; // LED modules keep glowing with the headlights off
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

// The sound is optional: recordings are not in the repository, so a definition
// naming a missing sound spawns silent.
std::unique_ptr<VehicleSound> CreateVehicleSound(AudioDevice& audio, const VehicleSoundDesc& sound,
                                                 const VehicleDesc& vehicle)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(sound.sound, ec))
    {
        SE_LOG_WARN("Vehicle %s has no sound: %s is missing (pull or import its content)",
                    vehicle.name.c_str(), sound.sound.c_str());
        return nullptr;
    }
    std::string error;
    auto instance = VehicleSound::Create(audio, sound, vehicle, &error);
    if (!instance)
        SE_LOG_ERROR("Vehicle %s has no sound: %s", vehicle.name.c_str(), error.c_str());
    return instance;
}

constexpr float k_listenerVelocitySeconds = 0.1f; // camera velocity smoothing
constexpr float k_cameraCutSpeed          = 200.0f; // m/s; faster camera moves are cuts
constexpr const char* k_tireSmokeTexture         = "Engine/Textures/Vehicle/tire_smoke.dds";
constexpr const char* k_tireSkidTexture          = "Engine/Textures/Vehicle/tire_skid.dds";

// path: relative to the engine.
AssetHandle<Texture2D> LoadTextureByPath(AssetManager& assets, Rhi::Device& device, const char* path)
{
    const std::string normalized = LevelDependencyPlan::NormalizePath(EnginePath(path).generic_string());
    if (auto cached = assets.FindTexture(normalized))
        return cached;
    TextureSourceData source;
    if (!Texture2D::Decode(normalized, source))
        return {};
    auto texture = std::make_shared<Texture2D>();
    if (!texture->Upload(device, source))
        return {};
    assets.CacheTexture(normalized, texture);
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
    if (m_extension && !m_extension->OnVehicleRequested(pending->id, vehiclePath, visual.game, m_vehicleSpawnError))
    {
        SE_LOG_ERROR("Vehicle spawn failed: %s", m_vehicleSpawnError.c_str());
        return 0;
    }
    pending->definitionPath = vehiclePath;
    pending->groundPosition = groundPosition;
    pending->yawDeg = yawDeg;
    pending->cameraMounts = std::move(visual.cameraMounts);
    pending->mirrors = std::move(visual.mirrors);
    pending->headlights = std::move(visual.headlights);
    pending->taillights = std::move(visual.taillights);
    pending->lampDescs = std::move(visual.lamps);
    pending->sound = std::move(visual.sound);

    pending->driverRig = std::move(visual.driverRig);
    pending->dash = std::move(visual.dash);
    pending->cockpitAlways = visual.cockpitAlways;
    pending->cabin = std::move(visual.cabin);

    pending->meshPaths[PendingVehicle::Body] = visual.bodyMesh;
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        pending->meshPaths[PendingVehicle::Wheels + w] = visual.wheelMeshes[w];
        pending->meshPaths[PendingVehicle::Spindles + w] = visual.spindleMeshes[w];
    }
    pending->meshPaths[PendingVehicle::SteeringWheel] = visual.steeringWheelMesh;
    pending->meshPaths[PendingVehicle::Driver] = visual.driverMesh;
    pending->meshPaths[PendingVehicle::CockpitOutside] = visual.cockpitOutsideMesh;
    // An interior only the driver's camera sees waits until the car is driven: a grid
    // of opponents never needs theirs.
    if (visual.cockpitAlways)
        pending->meshPaths[PendingVehicle::Cockpit] = visual.cockpitMesh;
    else
        pending->cockpitPath = visual.cockpitMesh;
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
    if (m_extension)
    {
        for (const auto& instance : vehicles)
            m_extension->OnVehicleRemoved(instance->id);
        for (const auto& pending : m_pendingVehicles)
            m_extension->OnVehicleRemoved(pending->id);
        for (const auto& [id, reason] : m_failedVehicleSpawns)
            m_extension->OnVehicleRemoved(id);
    }
    for (const auto& instance : vehicles)
    {
        instance->vehicle->Shutdown();
        world.GetScene().DestroyEntity(instance->entity);
    }
    vehicles.clear();
    focusedVehicle = 0;
    m_cabinVehicle = 0;
    m_traffic.reset();
    tireMarks.Clear();
    m_pendingVehicles.clear();
    m_failedVehicleSpawns.clear();
    m_vehicleSpawnError.clear();
}

void SceneRuntime::RemoveVehicle(uint32_t id)
{
    if (m_extension)
        m_extension->OnVehicleRemoved(id);
    const auto matches = [id](const auto& entry) { return entry->id == id; };
    const auto pending = std::find_if(m_pendingVehicles.begin(), m_pendingVehicles.end(), matches);
    if (pending != m_pendingVehicles.end())
        m_pendingVehicles.erase(pending);
    const auto found = std::find_if(vehicles.begin(), vehicles.end(), matches);
    if (found == vehicles.end())
        return;
    const std::unique_ptr<VehicleInstance> removed = std::move(*found);
    vehicles.erase(found);
    if (focusedVehicle == id)
        focusedVehicle = 0;
    SyncTraffic();
    removed->vehicle->Shutdown();
    world.GetScene().DestroyEntity(removed->entity);
}

void SceneRuntime::ResetVehicle(VehicleInstance& vehicle, const DirectX::XMFLOAT3& groundPosition, float yawDeg)
{
    vehicle.vehicle->Reset(groundPosition, yawDeg);
    vehicle.lapClock.Teleport();
    vehicle.trackHint = -1;
    if (m_extension)
        m_extension->OnVehicleReset(vehicle.id);
}

void SceneRuntime::TakeVehiclePart(MeshAddOperation& operation, VehiclePart& part)
{
    if (operation.GetState() != MeshAddState::Complete)
        return;
    std::unique_ptr<MeshAddOperation::Result> result = operation.TakeResult();
    part.mesh      = std::move(result->mesh);
    part.materials = std::move(result->materials);
    for (uint32_t i = 0; i < part.materials.size() && i < part.mesh->GetSubMeshCount(); ++i)
        if (FileName(part.mesh->GetSubMeshInfo(i).emissive.path).rfind("dash_", 0) == 0)
            part.materials[i].emissiveIntensity = k_screenEmission;
    // Alpha-tested/transparent glass must be filtered out of the shadow passes
    // exactly like level meshes; vehicle parts are otherwise opaque casters.
    part.shadowSubMeshes = BuildShadowSubMeshes(part.materials);
}

void SceneRuntime::PumpVehicleMesh(MeshAddOperation& operation)
{
    const auto busy = [&] {
        const MeshAddState state = operation.GetState();
        return state != MeshAddState::Idle && state != MeshAddState::Complete && state != MeshAddState::Failed;
    };
    if (busy())
        operation.PumpUploads(m_renderer->GetRhi(), *m_assets);
    while (m_deterministic && busy())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        operation.PumpUploads(m_renderer->GetRhi(), *m_assets);
    }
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
        PumpVehicleMesh(op);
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
        if (!mirror.image.Init(m_renderer->GetRhi(), width, height, Rhi::Format::RGBA16_Float,
                               /*withDepth=*/true, /*generateMips=*/true))
            SE_LOG_WARN("Vehicle %s: mirror '%s' has no image target; it stays a plain surface",
                        pending.desc.name.c_str(), mirror.desc.name.c_str());
    }
    TakeVehiclePart(pending.meshes[PendingVehicle::Body], instance->body);
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        TakeVehiclePart(pending.meshes[PendingVehicle::Wheels + w], instance->wheels[w]);
        TakeVehiclePart(pending.meshes[PendingVehicle::Spindles + w], instance->spindles[w]);
    }
    TakeVehiclePart(pending.meshes[PendingVehicle::SteeringWheel], instance->steeringWheel);
    TakeVehiclePart(pending.meshes[PendingVehicle::Driver], instance->driverFigure);
    TakeVehiclePart(pending.meshes[PendingVehicle::Cockpit], instance->cockpit);
    TakeVehiclePart(pending.meshes[PendingVehicle::CockpitOutside], instance->cockpitOutside);
    instance->cockpitPath    = std::move(pending.cockpitPath);
    instance->cockpitAlways  = pending.cockpitAlways;
    instance->cabin          = std::move(pending.cabin);
    if (!instance->cabin.volume.empty())
        for (VehiclePart* part : { &instance->steeringWheel, &instance->driverFigure, &instance->cockpit,
                                   &instance->cockpitOutside })
            MarkCabin(*part);
    instance->dashDefinition = std::move(pending.dash);
    if (pending.driverRig && instance->driverFigure.mesh)
    {
        if (auto posable = pending.driverRig->CreateMesh(m_renderer->GetRhi(), *instance->driverFigure.mesh))
        {
            instance->driverFigure.mesh = std::move(posable);
            instance->driverRig   = std::move(pending.driverRig);
        }
        else
            SE_LOG_WARN("Vehicle %s: driver.rig does not match the driver mesh; the arms stay still",
                        pending.desc.name.c_str());
    }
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
    if (m_audio && m_audio->IsAvailable() && !pending.sound.sound.empty())
        instance->sound = CreateVehicleSound(*m_audio, pending.sound, pending.desc);
    if (m_renderer && m_assets)
    {
        const AssetHandle<Texture2D> smokeTex = LoadTextureByPath(*m_assets, m_renderer->GetRhi(), k_tireSmokeTexture);
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        {
            auto ps = std::make_unique<ParticleSystem>();
            ConfigureTireSmokeEmitter(*ps, smokeTex);
            if (ps->Init(m_renderer->GetRhi()))
                instance->tireSmoke[w] = std::move(ps);
        }
        if (tireMarks.GetSegmentCount() == 0 && vehicles.empty())
            tireMarks.Init(m_renderer->GetRhi(),
                           LoadTextureByPath(*m_assets, m_renderer->GetRhi(), k_tireSkidTexture));
        if (!m_lineAssistReady)
            m_lineAssistReady = lineAssist.Init(m_renderer->GetRhi(), *m_assets);
    }
    SE_LOG_INFO("Vehicle spawned: %s", pending.desc.name.c_str());
    vehicles.push_back(std::move(instance));
    if (m_extension)
        m_extension->OnVehicleSpawned(*vehicles.back());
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

void SceneRuntime::UpdateLapClocks(float dt)
{
    if (!track)
        return;
    for (const auto& instance : vehicles)
    {
        if (!instance->dash && !instance->dashDefinition)
            continue;
        const TrackProjection p = track->Main().Project(instance->transform->position, instance->trackHint);
        instance->trackHint = p.segment;
        instance->lapClock.Update(p.s, track->Main().Length(), dt);
    }
}

void SceneRuntime::UpdateVehicleCockpits()
{
    using namespace DirectX;
    Rhi::Device& device = m_renderer->GetRhi();
    const XMVECTOR eye = XMLoadFloat3(&camera->eye);
    const VehicleInstance* inView = nullptr; // the car whose cabin the camera sees best
    for (const auto& instance : vehicles)
    {
        const XMMATRIX chassis = instance->transform->GetWorldMatrix();
        const float distance = XMVectorGetX(XMVector3Length(XMVectorSubtract(chassis.r[3], eye)));
        const auto mount = instance->cameraMounts.find("driver");
        instance->insideView = mount != instance->cameraMounts.end() &&
            XMVectorGetX(XMVector3Length(XMVectorSubtract(
                XMVector3Transform(XMLoadFloat3(&mount->second.position), chassis), eye))) < k_insideDistance;
        if (instance->insideView || (!inView && instance->id == focusedVehicle))
            inView = instance.get();

        if (!instance->cockpitPath.empty() && !instance->cockpitLoad &&
            (instance->id == focusedVehicle || instance->insideView))
        {
            instance->cockpitLoad = std::make_unique<MeshAddOperation>();
            instance->cockpitLoad->Start(instance->cockpitPath, m_assets->CaptureSnapshot());
        }
        if (instance->cockpitLoad)
        {
            MeshAddOperation& load = *instance->cockpitLoad;
            PumpVehicleMesh(load);
            const MeshAddState state = load.GetState();
            if (state == MeshAddState::Complete || state == MeshAddState::Failed)
            {
                if (state == MeshAddState::Failed)
                    SE_LOG_ERROR("Vehicle cockpit: %s: %s", load.GetPath().c_str(), load.GetError().c_str());
                TakeVehiclePart(load, instance->cockpit);
                if (!instance->cabin.volume.empty())
                    MarkCabin(instance->cockpit);
                if (instance->dash)
                    ShowReadout(instance->cockpit, *instance->dash);
                instance->cockpitLoad.reset();
                instance->cockpitPath.clear();
            }
        }

        if (instance->driverRig && distance < k_armsDistance)
            instance->driverRig->SetAngle(device, instance->vehicle->GetSteeringWheel() *
                                                      instance->vehicle->GetDesc().steeringWheel.maxAngleDeg);

        if (!instance->insideView)
            continue;
        if (instance->dashDefinition)
        {
            auto dash = std::make_unique<VehicleDash>();
            if (dash->Init(device, *m_assets, std::move(*instance->dashDefinition)))
            {
                for (VehiclePart* part : { &instance->cockpit, &instance->steeringWheel })
                    ShowReadout(*part, *dash);
                instance->dash = std::move(dash);
            }
            else
                SE_LOG_ERROR("Vehicle %s: the dash display could not be created", instance->definitionPath.c_str());
            instance->dashDefinition.reset();
        }
        if (instance->dash)
        {
            const Vehicle& vehicle = *instance->vehicle;
            const VehicleTelemetry& telemetry = vehicle.GetTelemetry();
            DashState state;
            state.gear                  = telemetry.gear;
            state.speedKmh              = telemetry.speed * 3.6f;
            state.rpm                   = telemetry.engineRpm;
            state.rpmLimit              = vehicle.GetDesc().engine.limiterRpm;
            state.tractionControlLevel  = vehicle.GetTractionControlLevel();
            state.tractionControlActive = telemetry.tractionControlActive;
            state.absActive             = telemetry.absActive;
            state.headlightsOn          = instance->headlightsOn;
            state.clock                 = track ? &instance->lapClock : nullptr;
            instance->dash->Render(device, state);
        }
    }

    if (!inView || inView->cabin.volume.empty())
    {
        m_cabin.ClearVehicle();
        return;
    }
    if (m_cabinVehicle != inView->id)
    {
        m_cabinVehicle = inView->id;
        m_cabin.Load(device, inView->cabin);
    }
    m_cabin.SetVehicle(inView->transform->GetWorldMatrix());
}

void SceneRuntime::UpdateVehicleSmoke(float dt)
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
            ps->Update(m_renderer->GetRhi(), dt);
        }
    }
}

void SceneRuntime::UpdateVehicleTireMarks()
{
    for (const auto& instance : vehicles)
    {
        const VehicleTelemetry& tm = instance->vehicle->GetTelemetry();
        const VehicleDesc& desc    = instance->vehicle->GetDesc();
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
            tireMarks.UpdateWheel(instance->tireMarkTrails[w], tm.wheels[w], desc.wheels[w].radius * 0.95f);
    }
    tireMarks.Flush(m_renderer->GetRhi());
}

void SceneRuntime::UpdateDrivers()
{
    for (auto& instance : vehicles)
        if (instance->driver && !instance->driver->HasLines())
            if (std::shared_ptr<const RacingLineSet> set = GetRacingLines(instance->definitionPath))
                instance->driver->SetLines(std::move(set));
}

void SceneRuntime::UpdateLineAssist()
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
    lineAssist.Upload(m_renderer->GetRhi());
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

    const VehicleInstance* focused = nullptr;
    for (const auto& instance : vehicles)
        if (instance->id == focusedVehicle)
            focused = instance.get();

    const VehicleListenerView view = focused ? focused->listenerView : VehicleListenerView::Free;
    const bool external = view == VehicleListenerView::Trackside || view == VehicleListenerView::Free;
    // A camera carried by the car moves with it, without the smoothing lag.
    if (focused && !external)
        listener.velocity = physicsWorld.GetBodyState(focused->vehicle->GetBody()).linearVelocity;
    m_audio->SetListener(listener);

    for (const auto& instance : vehicles)
    {
        VehicleInstance& car = *instance;
        if (!car.sound)
            continue;
        VehicleSoundFrame frame;
        frame.telemetry = &car.vehicle->GetTelemetry();
        frame.surfaces  = surfaces.get();
        XMStoreFloat4x4(&frame.world, car.transform->GetWorldMatrix());
        frame.velocity    = physicsWorld.GetBodyState(car.vehicle->GetBody()).linearVelocity;
        frame.dt          = frameDt;
        frame.paused      = paused;
        frame.view        = view;
        frame.focused     = &car == focused;
        car.sound->Update(frame);
    }
    m_audio->Update();
}

} // namespace SE
