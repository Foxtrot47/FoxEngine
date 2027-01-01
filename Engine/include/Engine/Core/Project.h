#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>
#include "Engine/Core/GraphicsSettings.h"
#include "Engine/Input/InputAction.h"

namespace SE {

struct ProjectWindowSettings
{
    std::string title;           // empty: the project name
    uint32_t    width      = 1280;
    uint32_t    height     = 720;
    bool        fullscreen = false;
};

// A script instantiated once for the whole session; `properties` override the
// defaults its fox.script declares.
struct ProjectAutoload
{
    std::string script;                                    // project-relative .lua path
    nlohmann::json properties = nlohmann::json::object();
};

// project.json at the project root: what the player runs and publishes.
struct ProjectSettings
{
    std::string name = "Untitled";
    std::string startupScene;                 // project-relative scene path
    std::vector<std::string> scenes;          // published scenes; empty: every scene in Assets/Scenes
    std::vector<ProjectAutoload> autoloads;   // instantiated in order at startup
    std::vector<InputAction> inputActions;    // for fox.input.action_*
    std::vector<InputActionSet> inputSets;    // for fox.input.set_action_set
    uint32_t steamAppId = 0;                  // 0: not a Steam game
    std::string module;                       // the game's C++ (Engine/Game/GameModule.h); empty: none
    ProjectWindowSettings window;
    GraphicsSettings graphics;                // project-wide rendering settings (shadows, post-processing, anti-aliasing)
    bool published = false;                   // set by `FoxProject publish`
};

struct ProjectLoadResult
{
    ProjectSettings project;
    // "project.json: input.jump[1]: unknown key name 'Spcae'"
    std::vector<std::string> errors;

    bool Succeeded() const { return errors.empty(); }
};

class Project
{
public:
    static constexpr const char* k_fileName = "project.json";

    // Reads and validates project.json (paths relative to the project root,
    // which is the working directory). Unknown keys, bad key names and
    // missing scene/script files are errors.
    static ProjectLoadResult Load(const std::string& path = k_fileName);
    static ProjectLoadResult Parse(const nlohmann::json& root, const std::string& sourceName = k_fileName);

    // Writes `graphics` as the `graphics` key of the project file at `path`, leaving
    // the rest of the file (comments, formatting, key order) untouched.
    static bool SaveGraphics(const std::string& path, const GraphicsSettings& graphics, std::string& error);

    // The scenes a published build contains: project.scenes, or every scene
    // in Assets/Scenes when the list is empty. Includes startupScene.
    static std::vector<std::string> SceneList(const ProjectSettings& project);
};

} // namespace SE
