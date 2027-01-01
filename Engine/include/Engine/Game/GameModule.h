#pragma once
#include <memory>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "Engine/Scene/LevelAsset.h"

namespace SE {

class SceneExtension;
class SceneRuntime;
namespace Scripting {
class ScriptApi;
struct ScriptContext;
}

// A file of the project that a level or vehicle needs. where: JSON pointer to its name, for diagnostics.
struct GameFile
{
    std::string path;
    std::string where;
    bool        required = true;
};

// A game's C++, in a shared library that project.json names as "module" (docs/Scripting.md). The editor,
// the player and FoxProject load it. One object lives as long as the library is in use.
class GameModule
{
public:
    // What PrepareLevel read, until the level is active.
    struct LevelData
    {
        virtual ~LevelData() = default;
    };

    virtual ~GameModule() = default;

    // The module's part of a scene runtime; lives as long as the runtime keeps this module.
    virtual std::unique_ptr<SceneExtension> CreateSceneExtension(SceneRuntime& scene);
    // Lua functions and classes under the module's own root, its lower-case name.
    virtual void BindScripts(Scripting::ScriptApi& /*api*/, Scripting::ScriptContext& /*ctx*/) {}

    // `game` is settings.game of a level, {} when absent. Runs on the load worker and must not touch the
    // scene. Setting `error` fails the load.
    virtual std::unique_ptr<LevelData> PrepareLevel(const nlohmann::json& /*game*/, std::string& /*error*/) const { return nullptr; }

    // FoxProject check and publish.
    virtual void CheckLevel(const nlohmann::json& /*game*/, std::vector<LevelDiagnostic>& /*out*/) const {}
    virtual void LevelFiles(const nlohmann::json& /*game*/, std::vector<GameFile>& /*out*/) const {}
    // definition: path of a vehicle.json; game: its "game" object, {} when absent.
    virtual void VehicleFiles(const std::string& /*definition*/, const nlohmann::json& /*game*/, std::vector<GameFile>& /*out*/,
                              std::vector<LevelDiagnostic>& /*problems*/) const {}
    // Directories below Cache/ whose files ship with the game.
    virtual std::vector<std::string> CacheDirectories() const { return {}; }
};

} // namespace SE

#ifdef _WIN32
#define FOX_GAME_MODULE_EXPORT __declspec(dllexport)
#else
#define FOX_GAME_MODULE_EXPORT __attribute__((visibility("default")))
#endif

// Once per module, in its own .cpp: FOX_GAME_MODULE(MyGame::Module)
#define FOX_GAME_MODULE(Type) \
    extern "C" FOX_GAME_MODULE_EXPORT SE::GameModule* FoxCreateGameModule() { return new Type(); }
