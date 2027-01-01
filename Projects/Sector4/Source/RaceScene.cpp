#include "RaceScene.h"
#include <algorithm>
#include <filesystem>
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Renderer.h"
#include "Track/TrackOverlay.h"

namespace Sector4 {

namespace {

std::string FileName(const std::string& path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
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

} // namespace

RaceScene::~RaceScene()
{
    for (Car& car : m_cars)
        car.vehicle->vehicle->SetController(nullptr);
}

void RaceScene::OnLevelLoaded(std::unique_ptr<GameModule::LevelData> data)
{
    std::shared_ptr<TrackNav> track = data ? std::move(static_cast<TrackLevelData&>(*data).track) : nullptr;
    // The corridor's edges come from the level's colliders (meshes and actor parts) and its surface table.
    if (track)
    {
        const TrackProbeStats stats = track->Probe(m_scene.physicsWorld, *m_scene.surfaces);
        SE_LOG_INFO("Track '%s': %.0f m, %zu corners, probed %d stations in %.2f s (%d without ground)",
                    track->Name().c_str(), track->Main().Length(), track->Corners().size(), stats.stations,
                    stats.seconds, stats.missingGround);
    }
    m_track = std::move(track);
    m_lines.SetLevel(m_track, m_scene.surfaces);
}

void RaceScene::OnUpdate()
{
    m_lines.Poll(m_scene.IsDeterministic());
    for (Car& car : m_cars)
        if (car.driver && !car.driver->HasLines())
            if (std::shared_ptr<const RacingLineSet> set = m_lines.Get(car.definition))
                car.driver->SetLines(std::move(set));
}

void RaceScene::OnPostPhysics(float dt)
{
    UpdateLineAssist();
    UpdateLapClocks(dt);
}

// --- Cars --------------------------------------------------------------------

bool RaceScene::OnVehicleRequested(uint32_t id, const std::string& definition, const nlohmann::json& game, std::string& error)
{
    if (const auto dash = game.find("dash"); dash != game.end())
    {
        if (!dash->is_string())
        {
            error = definition + ": \"game\"/\"dash\" must be a path";
            return false;
        }
        auto loaded = std::make_unique<VehicleDash::Definition>();
        const std::filesystem::path path = std::filesystem::path(definition).parent_path() / dash->get<std::string>();
        if (!VehicleDash::LoadDefinition(path.generic_string(), *loaded, error))
            return false;
        m_pendingDashes[id] = std::move(loaded);
    }
    // Planned ahead of any driver or line assist; a no-op once requested.
    if (m_track)
        RequestLines(definition);
    return true;
}

void RaceScene::OnVehicleSpawned(SceneRuntime::VehicleInstance& vehicle)
{
    Car& car = m_cars.emplace_back();
    car.id = vehicle.id;
    car.vehicle = &vehicle;
    car.definition = vehicle.definitionPath;
    if (const auto dash = m_pendingDashes.find(vehicle.id); dash != m_pendingDashes.end())
    {
        car.dashDefinition = std::move(dash->second);
        m_pendingDashes.erase(dash);
    }
    if (!m_assistReady)
        m_assistReady = m_assist.Init(m_scene.GetRenderer().GetRhi(), m_scene.GetAssets());
    SyncTraffic();
}

void RaceScene::OnVehicleRemoved(uint32_t id)
{
    m_pendingDashes.erase(id);
    const auto found = std::find_if(m_cars.begin(), m_cars.end(), [id](const Car& car) { return car.id == id; });
    if (found == m_cars.end())
        return;
    found->vehicle->vehicle->SetController(nullptr);
    m_cars.erase(found);
    if (m_cars.empty())
        m_traffic.reset();
    SyncTraffic();
}

void RaceScene::OnVehicleReset(uint32_t id)
{
    if (Car* car = FindCar(id))
    {
        car->lapClock.Teleport();
        car->trackHint = -1;
    }
}

RaceScene::Car* RaceScene::FindCar(uint32_t id)
{
    for (Car& car : m_cars)
        if (car.id == id)
            return &car;
    return nullptr;
}

void RaceScene::SetDriver(Car& car, const DriverProfile& profile)
{
    if (car.driver)
    {
        car.driver->SetProfile(profile);
        return;
    }
    RequestLines(car.definition);
    if (!m_traffic)
    {
        m_traffic = std::make_shared<Traffic>(m_track);
        SyncTraffic();
    }
    car.driver = std::make_unique<AIDriver>(m_track, profile);
    car.driver->SetTraffic(m_traffic);
    car.vehicle->vehicle->SetController(car.driver.get());
}

void RaceScene::ClearDriver(Car& car)
{
    car.vehicle->vehicle->SetController(nullptr);
    car.vehicle->vehicle->SetInput({});
    car.driver.reset();
}

void RaceScene::SyncTraffic()
{
    if (!m_traffic)
        return;
    std::vector<const Vehicle*> vehicles;
    vehicles.reserve(m_cars.size());
    for (const Car& car : m_cars)
        vehicles.push_back(car.vehicle->vehicle.get());
    m_traffic->SetVehicles(vehicles);
}

// --- Line assist and lap times -------------------------------------------------

// Lays the arrows ahead of the first car that has the assist on.
void RaceScene::UpdateLineAssist()
{
    if (!m_assistReady)
        return;
    m_assist.Hide();
    if (m_track)
        for (Car& car : m_cars)
        {
            if (!car.lineAssist)
                continue;
            const std::shared_ptr<const RacingLineSet> set = m_lines.Get(car.definition);
            if (!set)
                break;
            m_assist.Build(m_track->Main(), set, m_scene.physicsWorld);
            const TrackProjection p = m_track->Main().Project(car.vehicle->transform->position, car.trackHint);
            car.trackHint = p.segment;
            m_assist.Show(p.s, car.vehicle->vehicle->GetTelemetry().speed);
            break;
        }
    m_assist.Upload(m_scene.GetRenderer().GetRhi());
}

void RaceScene::UpdateLapClocks(float dt)
{
    if (!m_track)
        return;
    for (Car& car : m_cars)
    {
        if (!car.dash && !car.dashDefinition)
            continue;
        const TrackProjection p = m_track->Main().Project(car.vehicle->transform->position, car.trackHint);
        car.trackHint = p.segment;
        car.lapClock.Update(p.s, m_track->Main().Length(), dt);
    }
}

// --- Rendering -------------------------------------------------------------------

void RaceScene::OnBeforeRender()
{
    for (Car& car : m_cars)
        if (car.vehicle->insideView)
            UpdateDash(car);
}

void RaceScene::UpdateDash(Car& car)
{
    Rhi::Device& device = m_scene.GetRenderer().GetRhi();
    SceneRuntime::VehicleInstance& instance = *car.vehicle;
    bool created = false;
    if (car.dashDefinition)
    {
        auto dash = std::make_unique<VehicleDash>();
        created = dash->Init(device, m_scene.GetAssets(), std::move(*car.dashDefinition));
        if (created)
            car.dash = std::move(dash);
        else
            SE_LOG_ERROR("Vehicle %s: the dash display could not be created", car.definition.c_str());
        car.dashDefinition.reset();
    }
    if (!car.dash)
        return;
    if (created || instance.cockpit.mesh.get() != car.cockpitShown) // the cockpit loads once the car is focused
    {
        ShowReadout(instance.cockpit, *car.dash);
        ShowReadout(instance.steeringWheel, *car.dash);
        car.cockpitShown = instance.cockpit.mesh.get();
    }

    const Vehicle& vehicle = *instance.vehicle;
    const VehicleTelemetry& telemetry = vehicle.GetTelemetry();
    DashState state;
    state.gear                  = telemetry.gear;
    state.speedKmh              = telemetry.speed * 3.6f;
    state.rpm                   = telemetry.engineRpm;
    state.rpmLimit              = vehicle.GetDesc().engine.limiterRpm;
    state.tractionControlLevel  = vehicle.GetTractionControlLevel();
    state.tractionControlActive = telemetry.tractionControlActive;
    state.absActive             = telemetry.absActive;
    state.headlightsOn          = instance.headlightsOn;
    state.clock                 = m_track ? &car.lapClock : nullptr;
    car.dash->Render(device, state);
}

void RaceScene::OnDrawBlended(ForwardPipeline& pipeline)
{
    if (m_assistReady)
        m_assist.Submit(pipeline);
}

void RaceScene::OnDrawOverlay(ForwardPipeline& pipeline)
{
    if (m_showTrack && m_track) // in play too: it is how driving is watched against the plan
        DrawTrackOverlay(pipeline, m_scene.camera->eye, *m_track, m_lines);
}

} // namespace Sector4
