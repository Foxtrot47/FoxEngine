#include "Engine/Core/Project.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <nlohmann/json.hpp>
#include "Engine/Input/KeyNames.h"
#include "Engine/Input/SteamInput.h"
#include "Engine/Scene/SceneLoader.h"

namespace SE {

namespace {

using json = nlohmann::json;

std::string NormalizePath(std::string path)
{
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

bool EndsWith(const std::string& text, const char* suffix)
{
    const size_t length = std::char_traits<char>::length(suffix);
    return text.size() >= length && text.compare(text.size() - length, length, suffix) == 0;
}

struct Parser
{
    std::string source;
    ProjectLoadResult result;

    void Error(const std::string& where, const std::string& message)
    {
        result.errors.push_back(source + ": " + (where.empty() ? "" : where + ": ") + message);
    }

    bool String(const json& value, const std::string& where, std::string& out)
    {
        if (!value.is_string())
        {
            Error(where, "expected a string");
            return false;
        }
        out = value.get<std::string>();
        return true;
    }

    // A project-relative file that must exist, with the given extension.
    bool File(const json& value, const std::string& where, const char* extension, std::string& out)
    {
        if (!String(value, where, out))
            return false;
        out = NormalizePath(out);
        if (!EndsWith(out, extension))
        {
            Error(where, "'" + out + "' must be a " + extension + " file");
            return false;
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(out, ec))
        {
            Error(where, "'" + out + "' does not exist (paths are relative to the project root)");
            return false;
        }
        return true;
    }

    void FileList(const json& value, const std::string& where, const char* extension,
                  std::vector<std::string>& out)
    {
        if (!value.is_array())
        {
            Error(where, "expected an array of paths");
            return;
        }
        for (size_t i = 0; i < value.size(); ++i)
        {
            std::string path;
            if (File(value[i], where + "[" + std::to_string(i + 1) + "]", extension, path))
                out.push_back(std::move(path));
        }
    }

    // Each entry is a script path or { "script": path, "properties": { name: value } }.
    void Autoloads(const json& value, const std::string& where)
    {
        if (!value.is_array())
        {
            Error(where, "expected an array of script paths or { \"script\", \"properties\" } objects");
            return;
        }
        for (size_t i = 0; i < value.size(); ++i)
        {
            const std::string entryWhere = where + "[" + std::to_string(i + 1) + "]";
            const json& entry = value[i];
            ProjectAutoload autoload;
            if (!entry.is_object())
            {
                if (File(entry, entryWhere, ".lua", autoload.script))
                    result.project.autoloads.push_back(std::move(autoload));
                continue;
            }
            bool valid = true;
            bool hasScript = false;
            for (const auto& [key, field] : entry.items())
            {
                if (key == "script")
                {
                    hasScript = true;
                    valid = File(field, entryWhere + ".script", ".lua", autoload.script) && valid;
                }
                else if (key == "properties")
                {
                    if (field.is_object())
                        autoload.properties = field;
                    else
                    {
                        Error(entryWhere + ".properties", "expected an object of property name -> value");
                        valid = false;
                    }
                }
                else
                {
                    Error(entryWhere + "." + key, "unknown key (allowed: script, properties)");
                    valid = false;
                }
            }
            if (!hasScript)
            {
                Error(entryWhere, "missing \"script\"");
                valid = false;
            }
            if (valid)
                result.project.autoloads.push_back(std::move(autoload));
        }
    }

    // "W" or ["W", "Gamepad.LeftY"].
    void Keys(const json& value, const std::string& where, std::vector<KeyCode>& out)
    {
        const json list = value.is_string() ? json::array({ value }) : value;
        if (!list.is_array() || list.empty())
        {
            Error(where, "expected a key name or a non-empty array of key names");
            return;
        }
        for (size_t i = 0; i < list.size(); ++i)
        {
            const std::string entryWhere = where + "[" + std::to_string(i + 1) + "]";
            std::string name;
            if (!String(list[i], entryWhere, name))
                continue;
            KeyCode code;
            if (ParseKeyName(name, code))
                out.push_back(code);
            else
                Error(entryWhere, "unknown key name '" + name + "' (see fox.Key and fox.InputAxis in "
                                  "Engine/Scripts/types/fox.lua)");
        }
    }

    // Keys for the positive direction, or { "positive": keys, "negative": keys }.
    void Axis(const json& value, const std::string& where, InputAxis& out)
    {
        if (!value.is_object())
        {
            Keys(value, where, out.positive);
            return;
        }
        for (const auto& [key, field] : value.items())
        {
            if (key == "positive")
                Keys(field, where + ".positive", out.positive);
            else if (key == "negative")
                Keys(field, where + ".negative", out.negative);
            else
                Error(where + "." + key, "unknown key (allowed: positive, negative)");
        }
        if (!value.contains("positive"))
            Error(where, "expected \"positive\" (and optionally \"negative\")");
    }

    void Input(const json& value)
    {
        if (!value.is_object())
        {
            Error("input", "expected an object of action -> bindings");
            return;
        }
        for (const auto& [name, binding] : value.items())
        {
            const std::string where = "input." + name;
            if (name.empty())
            {
                Error("input", "action names must not be empty");
                continue;
            }
            InputAction action;
            action.name   = name;
            action.vector = binding.is_object() && (binding.contains("x") || binding.contains("y"));
            if (!action.vector)
                Axis(binding, where, action.x);
            else
                for (const auto& [key, field] : binding.items())
                {
                    if (key == "x" || key == "y")
                        Axis(field, where + "." + key, key == "x" ? action.x : action.y);
                    else
                        Error(where + "." + key, "unknown key (allowed: x, y)");
                }
            if (action.vector && (!binding.contains("x") || !binding.contains("y")))
                Error(where, "a vector action needs both \"x\" and \"y\"");
            result.project.inputActions.push_back(std::move(action));
        }
    }

    // { "driving": ["drive_steer", ...] }; runs after Input.
    void InputSets(const json& value)
    {
        if (!value.is_object())
        {
            Error("inputSets", "expected an object of set name -> action names");
            return;
        }
        for (const auto& [name, actions] : value.items())
        {
            const std::string where = "inputSets." + name;
            if (!actions.is_array())
            {
                Error(where, "expected an array of action names");
                continue;
            }
            InputActionSet set;
            set.name = name;
            for (size_t i = 0; i < actions.size(); ++i)
            {
                const std::string entryWhere = where + "[" + std::to_string(i + 1) + "]";
                std::string action;
                if (!String(actions[i], entryWhere, action))
                    continue;
                const auto& known = result.project.inputActions;
                if (std::none_of(known.begin(), known.end(), [&](const InputAction& a) { return a.name == action; }))
                    Error(entryWhere, "'" + action + "' is not an action in \"input\"");
                set.actions.push_back(std::move(action));
            }
            result.project.inputSets.push_back(std::move(set));
        }
    }

    // { "appId": 480 }; runs after Input and InputSets.
    void Steam(const json& value)
    {
        if (!value.is_object())
        {
            Error("steam", "expected an object");
            return;
        }
        for (const auto& [key, field] : value.items())
        {
            if (key != "appId")
                Error("steam." + key, "unknown key (allowed: appId)");
            else if (!field.is_number_integer() || field.get<int64_t>() < 1 || field.get<int64_t>() > UINT32_MAX)
                Error("steam.appId", "expected a Steam app ID");
            else
                result.project.steamAppId = field.get<uint32_t>();
        }
        for (const auto& [where, message] : CheckSteamInput(result.project))
            Error(where, message);
    }

    // A library name, and in lower case the name of a Lua table.
    void Module(const json& value)
    {
        std::string name;
        if (!String(value, "module", name))
            return;
        const auto isLetter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
        if (name.empty() || !isLetter(name[0]) || !std::all_of(name.begin(), name.end(), [&](char c) {
                return isLetter(c) || (c >= '0' && c <= '9') || c == '_';
            }))
        {
            Error("module", "expected a name of letters, digits and '_' that starts with a letter");
            return;
        }
        result.project.module = name;
    }

    void Window(const json& value)
    {
        if (!value.is_object())
        {
            Error("window", "expected an object");
            return;
        }
        ProjectWindowSettings& window = result.project.window;
        for (const auto& [key, field] : value.items())
        {
            const std::string where = "window." + key;
            if (key == "title")
            {
                String(field, where, window.title);
            }
            else if (key == "width" || key == "height")
            {
                if (!field.is_number_integer() || field.get<int64_t>() < 64 || field.get<int64_t>() > 16384)
                {
                    Error(where, "expected an integer between 64 and 16384");
                    continue;
                }
                (key == "width" ? window.width : window.height) = field.get<uint32_t>();
            }
            else if (key == "fullscreen")
            {
                if (!field.is_boolean())
                    Error(where, "expected true or false");
                else
                    window.fullscreen = field.get<bool>();
            }
            else
            {
                Error(where, "unknown key (allowed: title, width, height, fullscreen)");
            }
        }
    }

    void Graphics(const json& value)
    {
        ParseGraphicsSettings(value, "graphics", result.project.graphics,
            [this](const std::string& where, const std::string& message) { Error(where, message); });
    }

    void Root(const json& root)
    {
        if (!root.is_object())
        {
            Error({}, "the project file must contain a JSON object");
            return;
        }
        ProjectSettings& project = result.project;
        for (const auto& [key, value] : root.items())
        {
            if (key == "name")
            {
                if (String(value, key, project.name) && project.name.empty())
                    Error(key, "must not be empty");
            }
            else if (key == "startupScene")
                File(value, key, ".json", project.startupScene);
            else if (key == "scenes")
                FileList(value, key, ".json", project.scenes);
            else if (key == "autoload")
                Autoloads(value, key);
            else if (key == "input")
                Input(value);
            else if (key == "inputSets" || key == "steam")
                continue; // need every action first
            else if (key == "module")
                Module(value);
            else if (key == "window")
                Window(value);
            else if (key == "graphics")
                Graphics(value);
            else if (key == "published")
            {
                if (!value.is_boolean())
                    Error(key, "expected true or false");
                else
                    project.published = value.get<bool>();
            }
            else
                Error(key, "unknown key (allowed: name, startupScene, scenes, autoload, input, inputSets, steam, module, window, graphics, published)");
        }
        if (root.contains("inputSets"))
            InputSets(root["inputSets"]);
        if (root.contains("steam"))
            Steam(root["steam"]);
        if (project.window.title.empty())
            project.window.title = project.name;
    }
};

// Scanner over JSON text that may hold // and /* */ comments, just enough to find the
// extent of the members of the top-level object.
struct JsonText
{
    const std::string& text;
    size_t pos = 0;

    void SkipTrivia()
    {
        while (pos < text.size())
        {
            if (std::isspace(static_cast<unsigned char>(text[pos])))
                ++pos;
            else if (text.compare(pos, 2, "//") == 0)
                pos = (std::min)(text.find('\n', pos), text.size());
            else if (text.compare(pos, 2, "/*") == 0)
                pos = (std::min)(text.find("*/", pos + 2), text.size() - 2) + 2;
            else
                break;
        }
    }

    // pos is on the opening quote; returns the raw text between the quotes.
    std::string String()
    {
        const size_t begin = ++pos;
        while (pos < text.size() && text[pos] != '"')
            pos += text[pos] == '\\' ? 2 : 1;
        const std::string value = text.substr(begin, pos - begin);
        ++pos;
        return value;
    }

    void Value()
    {
        SkipTrivia();
        if (pos >= text.size())
            return;
        if (text[pos] == '"')
        {
            String();
            return;
        }
        if (text[pos] == '{' || text[pos] == '[')
        {
            int depth = 0;
            while (pos < text.size())
            {
                const char c = text[pos];
                if (c == '"')
                    String();
                else if (text.compare(pos, 2, "//") == 0 || text.compare(pos, 2, "/*") == 0)
                    SkipTrivia();
                else
                {
                    ++pos;
                    if (c == '{' || c == '[')
                        ++depth;
                    else if ((c == '}' || c == ']') && --depth == 0)
                        return;
                }
            }
            return;
        }
        while (pos < text.size() && !std::isspace(static_cast<unsigned char>(text[pos])) &&
               text[pos] != ',' && text[pos] != '}' && text[pos] != ']' && text.compare(pos, 2, "//") != 0 &&
               text.compare(pos, 2, "/*") != 0)
            ++pos;
    }
};

} // namespace

ProjectLoadResult Project::Parse(const json& root, const std::string& sourceName)
{
    Parser parser;
    parser.source = sourceName;
    parser.Root(root);
    return std::move(parser.result);
}

ProjectLoadResult Project::Load(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open())
    {
        ProjectLoadResult result;
        result.errors.push_back(path + ": cannot open the project file (run from the project root)");
        return result;
    }
    std::stringstream text;
    text << file.rdbuf();

    try
    {
        return Parse(json::parse(text.str(), nullptr, /*allow_exceptions*/ true, /*ignore_comments*/ true), path);
    }
    catch (const json::parse_error& error)
    {
        ProjectLoadResult result;
        result.errors.push_back(path + ": invalid JSON: " + error.what());
        return result;
    }
}

bool Project::SaveGraphics(const std::string& path, const GraphicsSettings& graphics, std::string& error)
{
    std::string text;
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            error = path + ": cannot open the project file";
            return false;
        }
        std::stringstream buffer;
        buffer << file.rdbuf();
        text = buffer.str();
    }

    const bool crlf = text.find("\r\n") != std::string::npos;
    std::string block = GraphicsSettingsToJson(graphics).dump(2);
    // Members of the top-level object are indented by two spaces.
    for (size_t at = block.find('\n'); at != std::string::npos; at = block.find('\n', at + 3))
        block.replace(at, 1, "\n  ");
    if (crlf)
        for (size_t at = block.find('\n'); at != std::string::npos; at = block.find('\n', at + 2))
            block.insert(at, "\r");

    JsonText scan{ text };
    scan.SkipTrivia();
    if (scan.pos >= text.size() || text[scan.pos] != '{')
    {
        error = path + ": the project file must contain a JSON object";
        return false;
    }
    ++scan.pos;
    size_t graphicsBegin = std::string::npos, graphicsEnd = 0;
    size_t lastMemberEnd = std::string::npos;
    while (true)
    {
        scan.SkipTrivia();
        if (scan.pos >= text.size() || text[scan.pos] == '}')
            break;
        if (text[scan.pos] == ',')
        {
            ++scan.pos;
            continue;
        }
        if (text[scan.pos] != '"')
        {
            error = path + ": cannot locate the members of the project file";
            return false;
        }
        const std::string key = scan.String();
        scan.SkipTrivia();
        if (scan.pos >= text.size() || text[scan.pos] != ':')
        {
            error = path + ": cannot locate the members of the project file";
            return false;
        }
        ++scan.pos;
        scan.SkipTrivia();
        const size_t valueBegin = scan.pos;
        scan.Value();
        lastMemberEnd = scan.pos;
        if (key == "graphics")
        {
            graphicsBegin = valueBegin;
            graphicsEnd = scan.pos;
        }
    }

    const std::string newline = crlf ? "\r\n" : "\n";
    if (graphicsBegin != std::string::npos)
        text.replace(graphicsBegin, graphicsEnd - graphicsBegin, block);
    else if (lastMemberEnd != std::string::npos)
        text.insert(lastMemberEnd, "," + newline + "  \"graphics\": " + block);
    else
        text.insert(text.find('{') + 1, newline + "  \"graphics\": " + block + newline);

    try
    {
        [[maybe_unused]] const json rewritten = json::parse(text, nullptr, /*allow_exceptions*/ true, /*ignore_comments*/ true);
    }
    catch (const json::parse_error& parseError)
    {
        error = path + ": the rewritten project file would be invalid JSON (" + parseError.what() + "); not saved";
        return false;
    }

    const std::string temp = path + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out)
        {
            error = temp + ": cannot write";
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    if (ec)
    {
        std::filesystem::remove(temp, ec);
        error = path + ": cannot replace the project file";
        return false;
    }
    return true;
}

std::vector<std::string> Project::SceneList(const ProjectSettings& project)
{
    std::vector<std::string> scenes = project.scenes;
    if (scenes.empty())
        for (const std::string& scene : SceneLoader::ScanSceneDirectory("Assets/Scenes"))
            scenes.push_back(NormalizePath(scene));
    if (!project.startupScene.empty() &&
        std::find(scenes.begin(), scenes.end(), project.startupScene) == scenes.end())
        scenes.insert(scenes.begin(), project.startupScene);
    return scenes;
}

} // namespace SE
