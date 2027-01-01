#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "Sector4.h"
#include "AI/AIDriver.h"
#include "AI/TrackNav.h"
#include "AI/Traffic.h"
#include "Dash/LapClock.h"
#include "Dash/VehicleDash.h"
#include "Engine/Scene/SceneExtension.h"
#include "Track/RacingLineAssist.h"
#include "Track/RacingLinePlanner.h"

namespace Sector4 {

// What Module::PrepareLevel reads: settings.game.track, resampled but not probed (null without one).
struct TrackLevelData : GameModule::LevelData
{
    std::shared_ptr<TrackNav> track;
};

// Racing on a scene: the level's track corridor, the racing lines planned on it, AI drivers and their
// traffic, the line assist, lap clocks and the cars' live dash.
class RaceScene : public SceneExtension
{
public:
    struct Car
    {
        uint32_t                       id = 0;
        SceneRuntime::VehicleInstance* vehicle = nullptr;
        std::string                    definition; // vehicle.json, keys its racing lines
        std::unique_ptr<AIDriver>      driver;     // the vehicle's controller, while one drives the car
        bool                           lineAssist = false; // ground arrows along its optimal line
        int                            trackHint = -1;     // last main-loop segment (TrackPath::Project)
        LapClock                       lapClock;
        // The live display: its texture exists once the car has been seen from inside.
        std::unique_ptr<VehicleDash::Definition> dashDefinition; // until `dash` is created
        std::unique_ptr<VehicleDash>   dash;
        const Mesh*                    cockpitShown = nullptr; // the cockpit mesh the readout was put on
    };

    explicit RaceScene(SceneRuntime& scene) : m_scene(scene) {}
    ~RaceScene() override;

    void OnLevelLoaded(std::unique_ptr<GameModule::LevelData> data) override;
    void OnUpdate() override;
    void OnPostPhysics(float dt) override;
    bool OnVehicleRequested(uint32_t id, const std::string& definition, const nlohmann::json& game, std::string& error) override;
    void OnVehicleSpawned(SceneRuntime::VehicleInstance& vehicle) override;
    void OnVehicleRemoved(uint32_t id) override;
    void OnVehicleReset(uint32_t id) override;
    void OnBeforeRender() override;
    void OnDrawBlended(ForwardPipeline& pipeline) override;
    void OnDrawOverlay(ForwardPipeline& pipeline) override;
    std::vector<ViewToggle> ViewToggles() override { return { { "show_track", "AI Track", &m_showTrack } }; }

    // Probed against the level's colliders; null when the level names none.
    const std::shared_ptr<const TrackNav>& GetTrack() const { return m_track; }
    // The spawned car with this id, or null.
    Car* FindCar(uint32_t id);
    // Hands the car to an AI driver, or changes the options of the one it has. Needs a track.
    void SetDriver(Car& car, const DriverProfile& profile);
    void ClearDriver(Car& car);

    RacingLinePlanner::State RequestLines(const std::string& definition) { return m_lines.Request(definition, m_scene.IsDeterministic()); }
    const RacingLinePlanner& GetLines() const { return m_lines; }

private:
    void UpdateLineAssist();
    void UpdateLapClocks(float dt);
    void UpdateDash(Car& car);
    void SyncTraffic(); // its cars from m_cars

    SceneRuntime& m_scene;
    std::shared_ptr<const TrackNav> m_track;
    RacingLinePlanner m_lines;
    std::vector<Car> m_cars; // in spawn order, which traffic depends on
    std::unordered_map<uint32_t, std::unique_ptr<VehicleDash::Definition>> m_pendingDashes; // of requested cars, by id
    std::shared_ptr<Traffic> m_traffic; // every car as the drivers see it, made with the first driver
    RacingLineAssist m_assist;
    bool m_assistReady = false;
    bool m_showTrack = false;
};

} // namespace Sector4
