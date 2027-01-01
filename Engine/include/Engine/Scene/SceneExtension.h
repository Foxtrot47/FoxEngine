#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "Engine/Game/GameModule.h"
#include "Engine/Scene/SceneRuntime.h"

namespace SE {

// A debug view of the module, in the editor's Show menu and MCP set_view_options.
struct ViewToggle
{
    const char* key;   // "show_track"
    const char* label; // "AI Track"
    bool*       value;
};

// A game module's part of a SceneRuntime, which owns it. Every function runs on the main thread.
class SceneExtension
{
public:
    virtual ~SceneExtension() = default;

    // The level is in place: its physics world, surfaces and actors. Vehicles of the last one are gone.
    virtual void OnLevelLoaded(std::unique_ptr<GameModule::LevelData> /*data*/) {}
    virtual void OnUpdate() {} // before actors and physics
    virtual void OnPostPhysics(float /*dt*/) {} // dt 0 while physics is off

    // A vehicle is asked for. `game` is its definition's "game" object, {} when absent. False rejects the
    // spawn and needs an `error`.
    virtual bool OnVehicleRequested(uint32_t /*id*/, const std::string& /*definition*/, const nlohmann::json& /*game*/,
                                    std::string& /*error*/) { return true; }
    virtual void OnVehicleSpawned(SceneRuntime::VehicleInstance& /*vehicle*/) {}
    // Spawned (and still alive), pending or failed. Ignore unknown ids: scripts may remove a car twice.
    virtual void OnVehicleRemoved(uint32_t /*id*/) {}
    virtual void OnVehicleReset(uint32_t /*id*/) {}

    virtual void OnBeforeRender() {} // outside render passes, vehicle cockpits up to date
    virtual void OnDrawBlended(ForwardPipeline& /*pipeline*/) {} // in every lit view, after the opaque surfaces
    virtual void OnDrawOverlay(ForwardPipeline& /*pipeline*/) {} // in the main view only, last

    virtual std::vector<ViewToggle> ViewToggles() { return {}; }
};

} // namespace SE
