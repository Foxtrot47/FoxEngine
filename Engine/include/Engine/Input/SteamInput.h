#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "Engine/Input/ControllerActions.h"
#include "Engine/Input/InputAction.h"

namespace SE {

struct ProjectSettings;

// One Steam Input action of a set. A project action becomes one of them, or two when keys or buttons
// push it both ways: Steam has no signed button.
struct SteamControl
{
    enum class Kind { Button, Trigger, Stick };
    std::string name;
    Kind        kind = Kind::Button;
    bool        negative = false; // pushes the project action down
};
std::vector<SteamControl> SteamControls(const InputAction& action);

// Turns a stick control's value into the action's, as its Gamepad bindings do: a stick may be
// inverted, or its vertical axis drive a one-value action.
ControllerAction FromSteamStick(const InputAction& action, float stickX, float stickY);

// What a project action set holds in Steam, where one set is active at a time: its actions and
// those in no set. The first one, with an empty `set`, holds every action.
struct SteamActionSet
{
    std::string set;   // in project.json
    std::string name;  // in Steam
    std::vector<const InputAction*> actions; // into the project
};
std::vector<SteamActionSet> SteamActionSets(const ProjectSettings& project);

// Steam looks actions up by name alone, so each set needs its own.
std::string SteamActionName(const SteamActionSet& set, const SteamControl& control);

// What Steam cannot express, as (project.json location, message).
std::vector<std::pair<std::string, std::string>> CheckSteamInput(const ProjectSettings& project);

inline constexpr const char* k_steamManifestName = "steam_input_manifest.vdf";

struct SteamInputFile
{
    std::string name;
    std::string text;
};
// The action manifest and the default controller layouts it refers to, from project.json's
// "input" and "inputSets". Steam converts the layouts for other controllers; players change
// them in Steam.
std::vector<SteamInputFile> BuildSteamInputFiles(const ProjectSettings& project);

// Null (and a log entry) without Steam or in a build without the Steamworks SDK.
std::unique_ptr<ControllerActions> CreateSteamInput(const ProjectSettings& project);

} // namespace SE
