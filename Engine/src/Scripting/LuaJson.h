#pragma once
#include <nlohmann/json.hpp>
#include "Engine/Scripting/Sol.h"

namespace SE::Scripting {

sol::object JsonToLua(sol::state_view lua, const nlohmann::json& value);

// Sequences become arrays, string-keyed tables objects (an empty table is an
// empty object). Functions, cycles, NaN, infinity, tables with other keys and
// other values become null and clear `complete`, at any depth.
nlohmann::json LuaToJson(lua_State* L, const sol::object& value, int depth = 0, bool* complete = nullptr);

} // namespace SE::Scripting
