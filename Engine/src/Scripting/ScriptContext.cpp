#include "Engine/Scripting/ScriptContext.h"
#include "Engine/Scripting/ScriptApi.h"

namespace SE::Scripting {

SceneRuntime& RequireRuntime(ScriptContext& ctx, const char* api)
{
    if (!ctx.host.scene)
        Raise("%s is not available in this context (no scene runtime)", api);
    return *ctx.host.scene;
}

SceneRuntime::VehicleInstance& RequireVehicle(ScriptContext& ctx, const ScriptVehicle& handle,
                                              const char* api)
{
    SceneRuntime& scene = RequireRuntime(ctx, api);
    if (handle.generation != ctx.sceneGeneration)
        Raise("%s: this vehicle belongs to a scene that is no longer loaded", api);
    SceneRuntime::VehicleInstance* vehicle = scene.FindVehicle(handle.id);
    if (!vehicle)
    {
        const SceneRuntime::VehicleSpawnState state = scene.GetVehicleSpawnState(handle.id);
        if (state == SceneRuntime::VehicleSpawnState::Loading)
            Raise("%s: vehicle %u is still loading", api, handle.id);
        if (state == SceneRuntime::VehicleSpawnState::Failed)
            Raise("%s: vehicle %u is not available (%s)", api, handle.id,
                  scene.GetVehicleSpawnError(handle.id).c_str());
        Raise("%s: vehicle %u is not available", api, handle.id);
    }
    return *vehicle;
}

} // namespace SE::Scripting
