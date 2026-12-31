#include <string>
#include "Engine/Audio/AudioDevice.h"
#include "Scripting/LuaJson.h"
#include "Scripting/ScriptApi.h"
#include "Scripting/ScriptContext.h"

namespace SE::Scripting {

void BindStorage(ScriptApi& api, ScriptContext& ctx)
{
    api.Module("storage",
        "The player's saved data: settings, records, progress. Values are numbers,\n"
        "booleans, strings and plain tables (lists, or string keys; no NaN or infinity),\n"
        "kept per project in the user's profile\n"
        "(%LOCALAPPDATA%/FoxEngine/<project>/storage.json) and written shortly after a\n"
        "change and when the session ends. Headless sessions (tests) start empty and\n"
        "write nothing.")
        .Function("get", "(key: string, default?: any) -> any", "A copy of the stored value, or default.",
            [&ctx](const std::string& key, const sol::object& fallback, sol::this_state s) -> sol::object {
                const auto found = ctx.storage.find(key);
                return found == ctx.storage.end() || found->is_null() ? fallback : JsonToLua(sol::state_view(s), *found);
            })
        .Function("set", "(key: string, value: any) -> nil", "Stores a value; nil removes the key.",
            [&ctx](const std::string& key, const sol::object& value, sol::this_state s) {
                const bool remove = !value.valid() || value.get_type() == sol::type::lua_nil;
                bool complete = true;
                nlohmann::json next = remove ? nlohmann::json() : LuaToJson(s, value, 0, &complete);
                if (!complete)
                    Raise("fox.storage.set: '%s' must be a finite number, boolean, string or a table of those with "
                          "either the keys 1..n or string keys", key.c_str());
                const auto found = ctx.storage.find(key);
                if (next.is_null() ? found == ctx.storage.end() : found != ctx.storage.end() && *found == next)
                    return;
                if (next.is_null())
                    ctx.storage.erase(found);
                else
                    ctx.storage[key] = std::move(next);
                ctx.storageDirty = true;
            });

    api.Module("audio", "Sound output.")
        .Property("master_volume", "number", "Volume of everything, 0..1 (default 1; reset when the session ends).",
            [&ctx] { return ctx.host.audio ? static_cast<double>(ctx.host.audio->GetMasterVolume()) : 1.0; },
            [&ctx](double value) {
                if (!(value >= 0.0 && value <= 1.0))
                    Raise("fox.audio.master_volume must be 0..1 (got %g)", value);
                if (ctx.host.audio)
                    ctx.host.audio->SetMasterVolume(static_cast<float>(value));
            });
}

} // namespace SE::Scripting
