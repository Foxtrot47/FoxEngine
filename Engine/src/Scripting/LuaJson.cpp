#include "Scripting/LuaJson.h"

#include <algorithm>
#include <cmath>
#include <string>
#include "Engine/Scripting/ScriptTypes.h"

namespace SE::Scripting {

using json = nlohmann::json;

sol::object JsonToLua(sol::state_view lua, const json& value)
{
    switch (value.type())
    {
    case json::value_t::boolean:
        return sol::make_object(lua, value.get<bool>());
    case json::value_t::number_integer:
        return sol::make_object(lua, static_cast<lua_Integer>(value.get<int64_t>()));
    case json::value_t::number_unsigned:
        return sol::make_object(lua, static_cast<lua_Integer>(value.get<uint64_t>()));
    case json::value_t::number_float:
        return sol::make_object(lua, value.get<double>());
    case json::value_t::string:
        return sol::make_object(lua, value.get<std::string>());
    case json::value_t::array:
    {
        sol::table table = lua.create_table(static_cast<int>(value.size()), 0);
        for (size_t i = 0; i < value.size(); ++i)
            table[i + 1] = JsonToLua(lua, value[i]);
        return sol::object(table);
    }
    case json::value_t::object:
    {
        sol::table table = lua.create_table(0, static_cast<int>(value.size()));
        for (const auto& item : value.items())
            table[item.key()] = JsonToLua(lua, item.value());
        return sol::object(table);
    }
    default:
        return sol::make_object(lua, sol::lua_nil);
    }
}

json LuaToJson(lua_State* L, const sol::object& value, int depth, bool* complete)
{
    const auto unsupported = [complete]() -> json {
        if (complete)
            *complete = false;
        return nullptr;
    };
    switch (value.get_type())
    {
    case sol::type::boolean:
        return value.as<bool>();
    case sol::type::number:
    {
        value.push(L);
        const bool integer = lua_isinteger(L, -1) != 0;
        const lua_Integer integerValue = integer ? lua_tointeger(L, -1) : 0;
        const double number = lua_tonumber(L, -1);
        lua_pop(L, 1);
        if (integer)
            return static_cast<int64_t>(integerValue);
        return std::isfinite(number) ? json(number) : unsupported(); // JSON has no NaN or infinity
    }
    case sol::type::string:
        return value.as<std::string>();
    case sol::type::userdata:
        if (value.is<ScriptVec3>())
        {
            const ScriptVec3 v = value.as<ScriptVec3>();
            return json::array({ v.x, v.y, v.z });
        }
        return unsupported();
    case sol::type::table:
    {
        if (depth >= 32)
            return unsupported();
        const sol::table table = value.as<sol::table>();
        // `count` distinct integer keys up to `count` are exactly 1..count.
        lua_Integer count = 0, integerKeys = 0, highest = 0;
        bool stringKeys = true, positive = true;
        for (const auto& [key, item] : table)
        {
            ++count;
            stringKeys = stringKeys && key.get_type() == sol::type::string;
            if (key.get_type() != sol::type::number)
                continue;
            key.push(L);
            if (lua_isinteger(L, -1))
            {
                const lua_Integer index = lua_tointeger(L, -1);
                ++integerKeys;
                highest = (std::max)(highest, index);
                positive = positive && index > 0;
            }
            lua_pop(L, 1);
        }
        if (count > 0 && integerKeys == count && positive && highest == count)
        {
            json array = json::array();
            for (lua_Integer i = 1; i <= count; ++i)
                array.push_back(LuaToJson(L, table.raw_get<sol::object>(i), depth + 1, complete));
            return array;
        }
        if (!stringKeys)
            return unsupported();
        json object = json::object();
        for (const auto& [key, item] : table)
            object[key.as<std::string>()] = LuaToJson(L, item, depth + 1, complete);
        return object;
    }
    default:
        return unsupported();
    }
}

} // namespace SE::Scripting
