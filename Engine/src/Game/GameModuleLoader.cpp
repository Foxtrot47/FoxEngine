#include "Engine/Game/GameModuleLoader.h"
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_loadso.h>
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Scene/SceneExtension.h"

namespace SE {

std::unique_ptr<SceneExtension> GameModule::CreateSceneExtension(SceneRuntime&)
{
    return nullptr;
}

std::filesystem::path GameModulePath(const std::string& name)
{
#ifdef _WIN32
    constexpr const char* k_extension = ".dll";
#else
    constexpr const char* k_extension = ".so";
#endif
    return ExecutableDirectory() / "Modules" / (name + k_extension);
}

std::unique_ptr<GameModule> LoadGameModule(const std::filesystem::path& file, std::string& error)
{
    const std::string path = file.string();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec))
    {
        error = "'" + file.generic_string() + "' not found; build it for this configuration";
        return nullptr;
    }
    SDL_SharedObject* library = SDL_LoadObject(path.c_str());
    if (!library)
    {
        error = "cannot load '" + file.generic_string() + "': " + SDL_GetError();
        return nullptr;
    }
    const auto create = reinterpret_cast<GameModule* (*)()>(SDL_LoadFunction(library, "FoxCreateGameModule"));
    if (!create)
    {
        error = "'" + file.generic_string() + "' is no game module: it does not use FOX_GAME_MODULE";
        return nullptr;
    }
    return std::unique_ptr<GameModule>(create());
}

} // namespace SE
