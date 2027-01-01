#pragma once
#include "Sector4.h"
#include "Engine/Scripting/ScriptApi.h"
#include "Engine/Scripting/ScriptContext.h"

namespace Sector4 {

class RaceScene;

// sector4.track, and sector4.ai with sector4.line_assist. Only the files that define them include this.
void BindTrack(Scripting::ScriptApi& api, Scripting::ScriptContext& ctx);
void BindDrivers(Scripting::ScriptApi& api, Scripting::ScriptContext& ctx);

// The race of the session's scene, or null without a scene.
RaceScene* FindRace(Scripting::ScriptContext& ctx);

} // namespace Sector4
