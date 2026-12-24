#include "Engine/Input/SteamInput.h"
#include "Engine/Core/Project.h"
#include "Engine/Input/GamepadState.h"
#include <algorithm>
#include <cctype>
#include <map>
#include <utility>

namespace SE {

namespace {

using Kind = SteamControl::Kind;

bool IsTrigger(const KeyCode& code)
{
    return code.device == KeyCode::Device::GamepadAxis &&
           (code.code == static_cast<uint16_t>(GamepadAxis::LeftTrigger) ||
            code.code == static_cast<uint16_t>(GamepadAxis::RightTrigger));
}

bool IsStick(const KeyCode& code) { return code.device == KeyCode::Device::GamepadAxis && !IsTrigger(code); }

bool IsRightStick(const KeyCode& code) { return code.code >= static_cast<uint16_t>(GamepadAxis::RightX); }

bool IsVertical(const KeyCode& code)
{
    return code.code == static_cast<uint16_t>(GamepadAxis::LeftY) || code.code == static_cast<uint16_t>(GamepadAxis::RightY);
}

const KeyCode* FindStick(const std::vector<KeyCode>& codes)
{
    const auto it = std::find_if(codes.begin(), codes.end(), IsStick);
    return it != codes.end() ? &*it : nullptr;
}

const KeyCode* FindStick(const InputAxis& axis)
{
    const KeyCode* stick = FindStick(axis.positive);
    return stick ? stick : FindStick(axis.negative);
}

const KeyCode* FindStick(const InputAction& action)
{
    const KeyCode* stick = FindStick(action.x);
    return stick ? stick : FindStick(action.y);
}

// Only triggers: analog. With a button beside the trigger the action is a press.
Kind ButtonOrTrigger(const std::vector<KeyCode>& codes)
{
    const bool button = std::any_of(codes.begin(), codes.end(),
                                    [](const KeyCode& code) { return code.device == KeyCode::Device::Gamepad; });
    return !button && std::any_of(codes.begin(), codes.end(), IsTrigger) ? Kind::Trigger : Kind::Button;
}

// Valve's text format: "key" "value" and "key" { ... }.
class Vdf
{
public:
    void Value(const std::string& key, const std::string& value)
    {
        Indent();
        m_text += Quoted(key) + "\t\t" + Quoted(value) + "\n";
    }
    template <typename Body>
    void Block(const std::string& key, Body&& body)
    {
        Indent();
        m_text += Quoted(key) + "\n";
        Indent();
        m_text += "{\n";
        ++m_depth;
        body();
        --m_depth;
        Indent();
        m_text += "}\n";
    }
    std::string Take() { return std::move(m_text); }

private:
    void Indent() { m_text.append(m_depth, '\t'); }
    static std::string Quoted(const std::string& text)
    {
        std::string out = "\"";
        for (const char c : text)
        {
            if (c == '"' || c == '\\')
                out += '\\';
            out += c;
        }
        return out + "\"";
    }
    std::string m_text;
    size_t      m_depth = 0;
};

// "drive_shift_up" -> "Drive Shift Up"
std::string Title(std::string name)
{
    bool start = true;
    for (char& c : name)
    {
        if (c == '_')
            c = ' ';
        else if (start)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        start = c == ' ';
    }
    return name;
}

std::string SetTitle(const SteamActionSet& set) { return set.set.empty() ? "All Controls" : Title(set.set); }

void WriteActions(Vdf& vdf, const std::vector<SteamActionSet>& sets)
{
    vdf.Block("actions", [&] {
        for (const SteamActionSet& set : sets)
            vdf.Block(set.name, [&] {
                vdf.Value("title", SetTitle(set));
                vdf.Value("legacy_set", "0");
                const auto section = [&](const char* name, Kind kind) {
                    vdf.Block(name, [&] {
                        for (const InputAction* action : set.actions)
                            for (const SteamControl& control : SteamControls(*action))
                                if (control.kind != kind)
                                    continue;
                                else if (kind == Kind::Stick)
                                    vdf.Block(SteamActionName(set, control), [&] {
                                        vdf.Value("title", Title(control.name));
                                        vdf.Value("input_mode", "joystick_move");
                                    });
                                else
                                    vdf.Value(SteamActionName(set, control), Title(control.name));
                    });
                };
                section("StickPadGyro", Kind::Stick);
                section("AnalogTrigger", Kind::Trigger);
                section("Button", Kind::Button);
            });
    });
}

// Where a gamepad button or trigger sits in a layout: a group per source, and an input in it.
struct Place
{
    const char* source;
    const char* mode;
    const char* input;
};

Place PlaceOf(const KeyCode& code)
{
    if (code.device == KeyCode::Device::GamepadAxis)
        return { code.code == static_cast<uint16_t>(GamepadAxis::LeftTrigger) ? "left_trigger" : "right_trigger",
                 "trigger", "edge" };
    switch (code.code)
    {
    case GamepadButton::DpadUp:        return { "dpad", "dpad", "dpad_north" };
    case GamepadButton::DpadDown:      return { "dpad", "dpad", "dpad_south" };
    case GamepadButton::DpadLeft:      return { "dpad", "dpad", "dpad_west" };
    case GamepadButton::DpadRight:     return { "dpad", "dpad", "dpad_east" };
    case GamepadButton::Start:         return { "switch", "switches", "button_escape" };
    case GamepadButton::Back:          return { "switch", "switches", "button_menu" };
    case GamepadButton::LeftShoulder:  return { "switch", "switches", "left_bumper" };
    case GamepadButton::RightShoulder: return { "switch", "switches", "right_bumper" };
    case GamepadButton::LeftThumb:     return { "joystick", "joystick_move", "click" };
    case GamepadButton::RightThumb:    return { "right_joystick", "joystick_move", "click" };
    case GamepadButton::A:             return { "button_diamond", "four_buttons", "button_a" };
    case GamepadButton::B:             return { "button_diamond", "four_buttons", "button_b" };
    case GamepadButton::X:             return { "button_diamond", "four_buttons", "button_x" };
    default:                           return { "button_diamond", "four_buttons", "button_y" };
    }
}

struct Group
{
    std::string mode;
    std::map<std::string, std::vector<SteamControl>> inputs; // by button
    std::string analog; // Steam action that reads the whole source
};

std::map<std::string, Group> Groups(const SteamActionSet& set)
{
    std::map<std::string, Group> groups;
    const auto group = [&](const char* source, const char* mode) -> Group& {
        Group& out = groups[source];
        out.mode = mode;
        return out;
    };
    for (const InputAction* action : set.actions)
        for (const SteamControl& control : SteamControls(*action))
        {
            if (control.kind == Kind::Stick)
            {
                if (const KeyCode* stick = FindStick(*action))
                {
                    Group& out = group(IsRightStick(*stick) ? "right_joystick" : "joystick", "joystick_move");
                    if (out.analog.empty()) // a source feeds one analog action
                        out.analog = SteamActionName(set, control);
                }
                continue;
            }
            for (const KeyCode& code : control.negative ? action->x.negative : action->x.positive)
            {
                if (code.device == KeyCode::Device::Keyboard)
                    continue;
                const Place place = PlaceOf(code);
                Group& out = group(place.source, place.mode);
                if (control.kind == Kind::Button)
                    out.inputs[place.input].push_back(control);
                else if (out.analog.empty())
                    out.analog = SteamActionName(set, control);
            }
        }
    return groups;
}

std::string Layout(const ProjectSettings& project, const std::vector<SteamActionSet>& sets, const char* controllerType)
{
    Vdf vdf;
    vdf.Block("controller_mappings", [&] {
        vdf.Value("version", "3");
        vdf.Value("revision", "1");
        vdf.Value("title", project.name);
        vdf.Value("description", "The game's own bindings");
        vdf.Value("controller_type", controllerType);
        WriteActions(vdf, sets);

        size_t nextGroup = 0;
        std::vector<std::vector<std::pair<size_t, std::string>>> presets;
        for (const SteamActionSet& set : sets)
        {
            auto& sources = presets.emplace_back();
            for (const auto& entry : Groups(set))
            {
                const Group& group = entry.second;
                sources.emplace_back(nextGroup, entry.first);
                vdf.Block("group", [&] {
                    vdf.Value("id", std::to_string(nextGroup++));
                    vdf.Value("mode", group.mode);
                    vdf.Block("inputs", [&] {
                        for (const auto& input : group.inputs)
                            vdf.Block(input.first, [&] { vdf.Block("activators", [&] { vdf.Block("Full_Press", [&] {
                                vdf.Block("bindings", [&] {
                                    for (const SteamControl& control : input.second)
                                        vdf.Value("binding", "game_action " + set.name + " " + SteamActionName(set, control) +
                                                                 ", " + Title(control.name));
                                });
                            }); }); });
                    });
                    if (!group.analog.empty())
                        vdf.Block("gameactions", [&] { vdf.Value(set.name, group.analog); });
                });
            }
        }
        for (size_t i = 0; i < sets.size(); ++i)
            vdf.Block("preset", [&] {
                vdf.Value("id", std::to_string(i));
                vdf.Value("name", sets[i].name);
                vdf.Block("group_source_bindings", [&] {
                    for (const auto& [id, source] : presets[i])
                        vdf.Value(std::to_string(id), source + " active");
                });
            });
    });
    return vdf.Take();
}

} // namespace

std::vector<SteamControl> SteamControls(const InputAction& action)
{
    if (action.vector || FindStick(action))
        return { { action.name, Kind::Stick, false } };
    std::vector<SteamControl> controls;
    controls.push_back({ action.name, ButtonOrTrigger(action.x.positive), false });
    if (!action.x.negative.empty())
        controls.push_back({ action.name + "_negative", ButtonOrTrigger(action.x.negative), true });
    return controls;
}

ControllerAction FromSteamStick(const InputAction& action, float stickX, float stickY)
{
    const auto component = [&](const InputAxis& axis, float unbound) {
        const KeyCode* stick = FindStick(axis);
        if (!stick)
            return unbound;
        const float value = IsVertical(*stick) ? stickY : stickX;
        return FindStick(axis.positive) ? value : -value;
    };
    ControllerAction out;
    out.analog = true;
    out.x = component(action.x, stickX);
    if (action.vector)
        out.y = component(action.y, stickY);
    return out;
}

std::vector<SteamActionSet> SteamActionSets(const ProjectSettings& project)
{
    const auto isIn = [](const InputActionSet& set, const InputAction& action) {
        return std::find(set.actions.begin(), set.actions.end(), action.name) != set.actions.end();
    };
    std::vector<SteamActionSet> sets(1);
    sets[0].name = "all";
    for (const InputAction& action : project.inputActions)
        sets[0].actions.push_back(&action);
    for (const InputActionSet& set : project.inputSets)
    {
        SteamActionSet& out = sets.emplace_back();
        out.set  = set.name;
        out.name = "set_" + set.name;
        for (const InputAction& action : project.inputActions)
            if (isIn(set, action) || std::none_of(project.inputSets.begin(), project.inputSets.end(),
                                                  [&](const InputActionSet& other) { return isIn(other, action); }))
                out.actions.push_back(&action);
    }
    return sets;
}

std::string SteamActionName(const SteamActionSet& set, const SteamControl& control) { return set.name + "_" + control.name; }

std::vector<std::pair<std::string, std::string>> CheckSteamInput(const ProjectSettings& project)
{
    std::vector<std::pair<std::string, std::string>> errors;
    const auto check = [&](const std::string& where, const std::string& name) {
        if (!std::all_of(name.begin(), name.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }))
            errors.emplace_back(where + "." + name, "a Steam game's names may only hold letters, digits and _");
    };
    for (const InputAction& action : project.inputActions)
        check("input", action.name);
    for (const InputActionSet& set : project.inputSets)
        check("inputSets", set.name);

    std::map<std::string, std::string> owners;
    for (const SteamActionSet& set : SteamActionSets(project))
        for (const InputAction* action : set.actions)
            for (const SteamControl& control : SteamControls(*action))
            {
                const std::string name = SteamActionName(set, control);
                std::string key = name; // Steam may ignore case
                std::transform(key.begin(), key.end(), key.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const auto [it, added] = owners.emplace(std::move(key), action->name);
                if (!added)
                    errors.emplace_back("input." + action->name, "is '" + name + "' in Steam, like '" + it->second + "': rename one");
            }
    return errors;
}

std::vector<SteamInputFile> BuildSteamInputFiles(const ProjectSettings& project)
{
    static constexpr const char* k_types[] = { "controller_xbox360", "controller_xboxone", "controller_xboxelite" };
    const std::vector<SteamActionSet> sets = SteamActionSets(project);
    std::vector<SteamInputFile> files;
    Vdf manifest;
    manifest.Block("Action Manifest", [&] {
        manifest.Block("configurations", [&] {
            for (const char* type : k_types)
                manifest.Block(type, [&] { manifest.Block("0", [&] { manifest.Value("path", std::string(type) + ".vdf"); }); });
        });
        WriteActions(manifest, sets);
    });
    files.push_back({ k_steamManifestName, manifest.Take() });
    for (const char* type : k_types)
        files.push_back({ std::string(type) + ".vdf", Layout(project, sets, type) });
    return files;
}

} // namespace SE
