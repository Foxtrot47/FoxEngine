#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include "Engine/Game/GameModule.h"

namespace SE {

// The library of a module: <executable directory>/Modules/<name>.dll (.so on Linux).
std::filesystem::path GameModulePath(const std::string& name);

// Loads the library and creates its module; null with an error otherwise. Libraries stay loaded until the
// program ends: code of an old one may still be referenced.
std::unique_ptr<GameModule> LoadGameModule(const std::filesystem::path& file, std::string& error);

} // namespace SE
