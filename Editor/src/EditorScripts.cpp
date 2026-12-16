#include "EditorScripts.h"
#include "EditorIcons.h"
#include "EditorPropertyGrid.h"
#include "EditorWidgets.h"

#include "Engine/Core/Logger.h"
#include "Engine/Core/Project.h"
#include "Engine/Scene/SceneRuntime.h"
#include "Engine/Scene/SceneSaver.h"

#include <windows.h>
#include <shellapi.h>
#include <imgui.h>
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <climits>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <system_error>
#include <unordered_set>

namespace Editor {

namespace {

constexpr int    k_describeRefreshFrames = 30;
constexpr ImVec4 k_errorColor = { 1.0f, 0.35f, 0.35f, 1.0f };

bool EndsWith(const std::string& text, const char* suffix)
{
    const size_t n = strlen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}

std::string FileName(const std::string& path)
{
    const size_t pos = path.find_last_of("\\/");
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

void OpenInShell(const std::string& path)
{
    std::error_code ec;
    const std::string absolute = std::filesystem::absolute(path, ec).string();
    const std::string& target = ec ? path : absolute;
    const int length = MultiByteToWideChar(CP_UTF8, 0, target.c_str(), -1, nullptr, 0);
    if (length <= 0)
        return;
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, target.c_str(), -1, wide.data(), length);
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr,
                                           SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32)
        SE_LOG_ERROR("Could not open '%s' (ShellExecute error %d)", path.c_str(),
                     static_cast<int>(reinterpret_cast<INT_PTR>(result)));
}

// --- JSON value helpers ------------------------------------------------------

float ReadFloat(const nlohmann::json& value, float fallback = 0.0f)
{
    return value.is_number() ? static_cast<float>(value.get<double>()) : fallback;
}

int ReadInt(const nlohmann::json& value)
{
    return value.is_number() ? static_cast<int>(value.get<double>()) : 0;
}

uint64_t ReadEntity(const nlohmann::json& value)
{
    if (value.is_number_unsigned()) return value.get<uint64_t>();
    if (value.is_number_integer())
    {
        const int64_t id = value.get<int64_t>();
        return id > 0 ? static_cast<uint64_t>(id) : 0;
    }
    return 0;
}

void ReadVec3(const nlohmann::json& value, float out[3], float fallback)
{
    for (int i = 0; i < 3; ++i)
        out[i] = (value.is_array() && value.size() == 3)
            ? ReadFloat(value[static_cast<size_t>(i)], fallback) : fallback;
}

std::string ReadString(const nlohmann::json& value)
{
    return value.is_string() ? value.get<std::string>() : std::string();
}

bool StartsWithAssetPrefix(const std::string& text, const char* prefix)
{
    const size_t n = strlen(prefix);
    if (text.size() < n)
        return false;
    for (size_t i = 0; i < n; ++i)
    {
        const char a = text[i] == '\\' ? '/'
            : static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
        const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(prefix[i])));
        if (a != b)
            return false;
    }
    return true;
}

bool LooksLikeAssetPath(const nlohmann::json& current, const nlohmann::json& defaultValue)
{
    for (const nlohmann::json* v : { &current, &defaultValue })
    {
        if (!v->is_string())
            continue;
        const std::string s = v->get<std::string>();
        if (StartsWithAssetPrefix(s, "assets/") || StartsWithAssetPrefix(s, "engine/"))
            return true;
    }
    return false;
}

// Widgets edit in float precision, so compare floats the same way; an edit
// that lands on the default then removes the override.
bool SameValue(const SE::ScriptPropertyInfo& prop, const nlohmann::json& a,
               const nlohmann::json& b)
{
    if (prop.type == "number")
        return a.is_number() && b.is_number() && ReadFloat(a) == ReadFloat(b);
    if (prop.type == "integer")
        return a.is_number() && b.is_number() && ReadInt(a) == ReadInt(b);
    if (prop.type == "entity")
        return ReadEntity(a) == ReadEntity(b);
    if (prop.type == "vec3" || prop.type == "color")
    {
        if (!a.is_array() || !b.is_array()) return a == b;
        float va[3], vb[3];
        ReadVec3(a, va, 0.0f);
        ReadVec3(b, vb, 0.0f);
        return va[0] == vb[0] && va[1] == vb[1] && va[2] == vb[2];
    }
    return a == b;
}

void SetOverride(nlohmann::json& overrides, const SE::ScriptPropertyInfo& prop, nlohmann::json value)
{
    if (SameValue(prop, value, prop.defaultValue))
        overrides.erase(prop.name);
    else
        overrides[prop.name] = std::move(value);
}

nlohmann::json Vec3Json(const float v[3])
{
    return nlohmann::json::array({ SE::SceneSaver::FloatToJson(v[0]), SE::SceneSaver::FloatToJson(v[1]),
                                   SE::SceneSaver::FloatToJson(v[2]) });
}

// --- Entity references ---------------------------------------------------------

struct EntityChoice
{
    uint64_t    id = 0;
    std::string label;
};

std::string FormatEntityLabel(uint64_t id, const std::string& name, const char* fallback)
{
    char label[256];
    snprintf(label, sizeof(label), "%s  (#%llu)", name.empty() ? fallback : name.c_str(),
             static_cast<unsigned long long>(id));
    return label;
}

void AddChoice(std::vector<EntityChoice>& out, uint64_t id, const std::string& name,
               const char* fallback)
{
    if (id != 0)
        out.push_back({ id, FormatEntityLabel(id, name, fallback) });
}

// Visits every scene entity that already has a level id (new entities get
// theirs when the scene is saved): fn(id, name, fallbackName).
template <typename Fn>
void ForEachLevelEntity(const SE::SceneRuntime& scene, Fn&& fn)
{
    const auto& desc = scene.currentDesc;
    fn(desc.camera.sourceEntityID, desc.camera.name, "Camera");
    fn(desc.sun.sourceEntityID, desc.sun.name, "Sun");
    for (const auto& light : scene.pointLightDescs)
        fn(light.sourceEntityID, light.name, "Point Light");
    for (const auto& light : scene.spotLightDescs)
        fn(light.sourceEntityID, light.name, "Spot Light");
    for (const auto& mesh : scene.loadedMeshes)
        fn(mesh.def.sourceEntityID, mesh.def.name, "Mesh");
    for (const auto& object : scene.sceneObjects)
        fn(object.def.sourceEntityID, object.def.name, "Object");
    for (const auto& emitter : scene.particleEmitterDescs)
        fn(emitter.sourceEntityID, emitter.name, "Emitter");
    for (const auto& empty : scene.emptyEntities)
        fn(empty.def.sourceEntityID, empty.def.name, "Empty");
    for (const auto& decal : scene.decals)
        fn(decal.def.sourceEntityID, decal.def.name, "Decal");
    for (const auto& actor : scene.actors)
        if (!actor.spawned)
            fn(actor.def.sourceEntityID, actor.def.name, "Actor");
}

std::vector<EntityChoice> CollectEntities(const SE::SceneRuntime& scene)
{
    std::vector<EntityChoice> out;
    ForEachLevelEntity(scene, [&out](uint64_t id, const std::string& name, const char* fallback) {
        AddChoice(out, id, name, fallback);
    });
    return out;
}

// Combo preview of an entity reference (the choice label, or "Missing").
std::string EntityLabel(const SE::SceneRuntime& scene, uint64_t id)
{
    if (id == 0)
        return "None";
    std::string match;
    ForEachLevelEntity(scene, [&](uint64_t entity, const std::string& name, const char* fallback) {
        if (entity == id && match.empty())
            match = FormatEntityLabel(entity, name, fallback);
    });
    if (!match.empty())
        return match;
    char missing[64];
    sprintf_s(missing, "Missing (#%llu)", static_cast<unsigned long long>(id));
    return missing;
}

// --- Property widgets ------------------------------------------------------------

// Draws the value widget for prop's type in the current grid row; on change
// stores the new JSON value in edited.
bool DrawPropertyWidget(const SE::ScriptPropertyInfo& prop, const nlohmann::json& current,
                        nlohmann::json& edited, ScriptCatalog& catalog,
                        const SE::SceneRuntime& scene)
{
    const std::string& type = prop.type;
    const float width = PropertyGrid::ValueWidth();
    if (type == "number")
    {
        float v = ReadFloat(current);
        const float speed = prop.step ? static_cast<float>(*prop.step) : 0.1f;
        bool changed;
        ImGui::SetNextItemWidth(width);
        if (prop.min && prop.max)
            changed = Widgets::SliderFloat("##v", &v, static_cast<float>(*prop.min),
                                           static_cast<float>(*prop.max));
        else
        {
            // A single bound clamps one side; no bounds leaves the drag unclamped.
            const bool bounded = prop.min || prop.max;
            const float lo = prop.min ? static_cast<float>(*prop.min) : (bounded ? -FLT_MAX : 0.0f);
            const float hi = prop.max ? static_cast<float>(*prop.max) : (bounded ? FLT_MAX : 0.0f);
            changed = Widgets::DragFloat("##v", &v, speed, lo, hi);
        }
        if (changed) edited = SE::SceneSaver::FloatToJson(v);
        return changed;
    }
    if (type == "integer")
    {
        int v = ReadInt(current);
        const float speed = prop.step ? static_cast<float>(*prop.step) : 0.2f;
        bool changed;
        ImGui::SetNextItemWidth(width);
        if (prop.min && prop.max)
            changed = Widgets::SliderInt("##v", &v, static_cast<int>(*prop.min),
                                         static_cast<int>(*prop.max));
        else
        {
            const bool bounded = prop.min || prop.max;
            const int lo = prop.min ? static_cast<int>(*prop.min) : (bounded ? INT_MIN : 0);
            const int hi = prop.max ? static_cast<int>(*prop.max) : (bounded ? INT_MAX : 0);
            changed = Widgets::DragInt("##v", &v, speed, lo, hi);
        }
        if (changed) edited = v;
        return changed;
    }
    if (type == "boolean")
    {
        bool v = current.is_boolean() && current.get<bool>();
        const bool changed = ImGui::Checkbox("##v", &v);
        if (changed) edited = v;
        return changed;
    }
    if (type == "file" || (type == "string" && LooksLikeAssetPath(current, prop.defaultValue)))
    {
        std::string value = ReadString(current);
        const char* tip = prop.tooltip.empty() ? nullptr : prop.tooltip.c_str();
        const bool changed = PropertyGrid::FileInput("##v", value, prop.extensions, tip, width);
        if (changed)
            edited = std::move(value);
        return changed;
    }
    if (type == "string")
    {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s", ReadString(current).c_str());
        ImGui::SetNextItemWidth(width);
        const bool changed = ImGui::InputText("##v", buf, sizeof(buf));
        if (changed) edited = std::string(buf);
        return changed;
    }
    if (type == "vec3" || type == "color")
    {
        float v[3];
        ReadVec3(current, v, 0.0f);
        const float speed = prop.step ? static_cast<float>(*prop.step) : 0.1f;
        // Linear colors (light colors especially) go above 1: edit them as floats.
        const bool changed = type == "color"
            ? PropertyGrid::ColorInput("##v", v, 3, true)
            : PropertyGrid::VectorInput("##v", v, 3, speed);
        if (changed)
        {
            for (float& c : v)
            {
                if (prop.min) c = (std::max)(c, static_cast<float>(*prop.min));
                if (prop.max) c = (std::min)(c, static_cast<float>(*prop.max));
            }
            edited = Vec3Json(v);
        }
        return changed;
    }
    if (type == "enum")
    {
        const std::string value = ReadString(current);
        bool changed = false;
        ImGui::SetNextItemWidth(width);
        if (ImGui::BeginCombo("##v", value.c_str()))
        {
            for (const std::string& option : prop.options)
                if (ImGui::Selectable(option.c_str(), option == value))
                {
                    edited = option;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        return changed;
    }
    if (type == "entity")
    {
        const uint64_t id = ReadEntity(current);
        bool changed = false;
        ImGui::SetNextItemWidth(width);
        if (ImGui::BeginCombo("##v", EntityLabel(scene, id).c_str()))
        {
            if (ImGui::Selectable("None", id == 0))
            {
                edited = nullptr;
                changed = true;
            }
            const std::vector<EntityChoice> choices = CollectEntities(scene);
            for (const auto& choice : choices)
            {
                ImGui::PushID(static_cast<int>(choice.id & 0x7fffffff));
                if (ImGui::Selectable(choice.label.c_str(), choice.id == id))
                {
                    edited = choice.id;
                    changed = true;
                }
                ImGui::PopID();
            }
            if (choices.empty())
                ImGui::TextDisabled("Save the scene to give new entities ids.");
            ImGui::EndCombo();
        }
        return changed;
    }
    if (type == "scene")
    {
        const std::string value = ReadString(current);
        bool changed = false;
        ImGui::SetNextItemWidth(width);
        if (ImGui::BeginCombo("##v", value.empty() ? "None" : value.c_str()))
        {
            if (ImGui::IsWindowAppearing())
                catalog.ReloadScenes();
            for (const std::string& path : catalog.Scenes())
                if (ImGui::Selectable(path.c_str(), path == value))
                {
                    edited = path;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        return changed;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("unsupported type '%s'", type.c_str());
    return false;
}

enum class RowResult { None, Edited, Reset };

// One grid row for prop: its widget over current, then the reset arrow when
// overridden. On Edited, edited holds the new value.
RowResult DrawPropertyRow(const SE::ScriptPropertyInfo& prop, const nlohmann::json& current,
                          bool overridden, nlohmann::json& edited, ScriptCatalog& catalog,
                          const SE::SceneRuntime& scene)
{
    if (!PropertyGrid::BeginRow(prop.name.c_str(), prop.tooltip.empty() ? nullptr : prop.tooltip.c_str()))
        return RowResult::None;
    RowResult result = DrawPropertyWidget(prop, current, edited, catalog, scene)
        ? RowResult::Edited : RowResult::None;
    if (PropertyGrid::ResetButton(overridden))
        result = RowResult::Reset;
    PropertyGrid::EndRow();
    return result;
}

// A saved override nothing declares any more: shown read-only with its
// reset arrow so it can be removed. Returns true when reset.
bool DrawStaleRow(const std::string& key, const nlohmann::json& value, const char* why)
{
    if (!PropertyGrid::BeginRow(key.c_str(), why))
        return false;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", value.dump().c_str());
    const bool reset = PropertyGrid::ResetButton(true);
    PropertyGrid::EndRow();
    return reset;
}

bool DrawScriptProperties(SE::LevelScriptDefinition& def, const SE::ScriptDescription& desc,
                          ScriptCatalog& catalog, const SE::SceneRuntime& scene)
{
    if (!def.properties.is_object())
        def.properties = nlohmann::json::object();
    bool changed = false;
    for (const SE::ScriptPropertyInfo& prop : desc.properties)
    {
        const auto it = def.properties.find(prop.name);
        const bool overridden = it != def.properties.end();
        const nlohmann::json& current = overridden ? *it : prop.defaultValue;
        nlohmann::json edited;
        switch (DrawPropertyRow(prop, current, overridden, edited, catalog, scene))
        {
        case RowResult::Edited:
            SetOverride(def.properties, prop, std::move(edited));
            changed = true;
            break;
        case RowResult::Reset:
            def.properties.erase(prop.name);
            changed = true;
            break;
        case RowResult::None:
            break;
        }
    }

    // Overrides the script no longer declares: shown so they can be removed.
    if (!desc.ok)
        return changed;
    std::vector<std::string> stale;
    for (auto it = def.properties.begin(); it != def.properties.end(); ++it)
    {
        const bool declared = std::any_of(desc.properties.begin(), desc.properties.end(),
            [&](const SE::ScriptPropertyInfo& p) { return p.name == it.key(); });
        if (!declared)
            stale.push_back(it.key());
    }
    for (const std::string& key : stale)
        if (DrawStaleRow(key, def.properties[key], "Not declared by the script any more."))
        {
            def.properties.erase(key);
            changed = true;
        }
    return changed;
}

void DrawErrorText(const std::string& error)
{
    if (!PropertyGrid::FullWidth())
        return;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(k_errorColor, "%s", error.c_str());
    ImGui::PopTextWrapPos();
}

void DrawEmptyNote(const char* text)
{
    if (PropertyGrid::FullWidth())
        ImGui::TextDisabled("%s", text);
}

// "Add Script" picker over every describable script in Assets/Scripts.
bool DrawAddScriptPopup(std::vector<SE::LevelScriptDefinition>& scripts,
                        ScriptCatalog& catalog)
{
    static ImGuiTextFilter s_filter;
    if (!PropertyGrid::FullWidth("Add Script"))
        return false;
    if (ImGui::Button(ICON_MD_ADD "  Add Script", { -FLT_MIN, 0.0f }))
    {
        catalog.RescanScriptFiles();
        s_filter.Clear();
        ImGui::OpenPopup("##add_script");
    }
    if (!Widgets::BeginPopup("##add_script"))
        return false;
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::InputTextWithHint("##filter", "Filter scripts...", s_filter.InputBuf,
                                 IM_ARRAYSIZE(s_filter.InputBuf)))
        s_filter.Build();
    bool added = false;
    bool any = false;
    for (const std::string& path : catalog.ScriptFiles())
    {
        // Actor classes are placed (Add > Actor), not attached.
        if (!s_filter.PassFilter(path.c_str()))
            continue;
        const SE::ScriptDescription& desc = catalog.Describe(path);
        if (!desc.ok || desc.actor)
            continue;
        any = true;
        if (ImGui::Selectable(path.c_str()))
        {
            scripts.push_back({ path, nlohmann::json::object() });
            added = true;
            ImGui::CloseCurrentPopup();
            break;
        }
    }
    if (!any)
        ImGui::TextDisabled("No loadable scripts in Assets/Scripts");
    Widgets::EndPopup();
    return added;
}

// --- Actor components ------------------------------------------------------------

SE::ScriptPropertyInfo Field(const char* name, const char* type, const char* tooltip,
                             std::optional<double> min = {}, std::optional<double> max = {})
{
    SE::ScriptPropertyInfo info;
    info.name = name;
    info.type = type;
    info.tooltip = tooltip;
    info.min = min;
    info.max = max;
    return info;
}

// The overridable keys of a component type (ParseActorComponent's keys), as
// property schemas so the script property widgets can edit them.
std::vector<SE::ScriptPropertyInfo> ComponentFields(SE::ActorComponentType type,
                                                    const SE::SceneRuntime& scene)
{
    using Type = SE::ActorComponentType;
    std::vector<SE::ScriptPropertyInfo> fields = {
        Field("position", "vec3", "Relative to the actor."),
        Field("rotation", "vec3", "Euler degrees, relative to the actor."),
        Field("scale", "vec3", "Relative to the actor."),
    };
    auto shape = [&fields] {
        fields.push_back(Field("visible", "boolean", "Render the shape; off = collider only."));
        fields.push_back(Field("collision", "boolean", "Collide; off = rendered only."));
        fields.push_back(Field("color", "color", "Albedo.", 0.0, 1.0));
        fields.push_back(Field("emissive", "vec3", "Linear HDR glow; above 1 blooms.", 0.0, {}));
        fields.push_back(Field("cast_shadows", "boolean", ""));
    };
    auto body = [&fields] {
        SE::ScriptPropertyInfo kind = Field("body", "enum",
            "kinematic follows the actor; dynamic is simulated and moves the actor.");
        kind.options = { "kinematic", "dynamic" };
        fields.push_back(kind);
        fields.push_back(Field("mass", "number", "Dynamic body mass in kg.", 0.001, {}));
        fields.push_back(Field("friction", "number", "", 0.0, {}));
        fields.push_back(Field("restitution", "number", "Bounciness.", 0.0, 1.0));
    };
    switch (type)
    {
    case Type::Mesh:
    {
        SE::ScriptPropertyInfo mesh = Field("mesh", "file", "Model path (FBX, glTF, OBJ).");
        mesh.extensions = { ".gltf", ".glb", ".fbx", ".obj" };
        fields.push_back(std::move(mesh));
        fields.push_back(Field("cast_shadows", "boolean", ""));
        fields.push_back(Field("receive_shadows", "boolean", ""));
        fields.push_back(Field("alpha_cutoff", "number", "Alpha-test threshold for textures with alpha (0 = off).",
                               0.0, 1.0));
        fields.push_back(Field("collision", "boolean", "Kinematic triangle collider that follows the mesh."));
        break;
    }
    case Type::PointLight:
        fields.push_back(Field("color", "color", "Linear RGB."));
        fields.push_back(Field("intensity", "number", "", 0.0, {}));
        fields.push_back(Field("radius", "number", "Range in m.", 0.01, {}));
        break;
    case Type::ParticleEmitter:
    {
        SE::ScriptPropertyInfo preset = Field("preset", "enum", "Assets/Particles/Presets/*.json");
        for (std::string path : scene.particlePresetFiles)
        {
            std::replace(path.begin(), path.end(), '\\', '/');
            preset.options.push_back(std::move(path));
        }
        fields.push_back(std::move(preset));
        break;
    }
    case Type::Box:
        fields.push_back(Field("size", "vec3", "Full extents."));
        shape();
        body();
        break;
    case Type::Sphere:
        fields.push_back(Field("radius", "number", "", 0.001, {}));
        shape();
        body();
        break;
    }
    return fields;
}

nlohmann::json ComponentValue(const SE::ActorComponentDefinition& d, const std::string& key)
{
    auto vec = [](const std::array<float, 3>& v) { return nlohmann::json::array({ v[0], v[1], v[2] }); };
    if (key == "position") return vec(d.transform.position);
    if (key == "rotation") return vec(d.transform.rotationDegrees);
    if (key == "scale") return vec(d.transform.scale);
    if (key == "mesh") return d.mesh;
    if (key == "cast_shadows") return d.castShadows;
    if (key == "receive_shadows") return d.receiveShadows;
    if (key == "alpha_cutoff") return d.alphaCutoff;
    if (key == "collision") return d.collision;
    if (key == "color") return vec(d.color);
    if (key == "emissive") return vec(d.emissive);
    if (key == "intensity") return d.intensity;
    if (key == "radius") return d.radius;
    if (key == "visible") return d.visible;
    if (key == "preset") return d.preset;
    if (key == "size") return vec(d.size);
    if (key == "body") return d.body == SE::ActorBodyType::Dynamic ? "dynamic" : "kinematic";
    if (key == "mass") return d.mass;
    if (key == "friction") return d.friction;
    if (key == "restitution") return d.restitution;
    return nullptr;
}

// Effective value of key: the placement's override, else the class's.
const nlohmann::json& EffectiveValue(const nlohmann::json& overrides, const std::string& key,
                                     const nlohmann::json& classValue)
{
    const auto it = overrides.find(key);
    return it != overrides.end() ? *it : classValue;
}

// Overrides of components the class no longer declares: shown so they can be removed.
bool DrawStaleComponentOverrides(SE::SceneDescriptor::ActorEntry& actor, const nlohmann::json& classComponents)
{
    std::vector<std::string> stale;
    for (auto it = actor.components.begin(); it != actor.components.end(); ++it)
    {
        const bool declared = std::any_of(classComponents.begin(), classComponents.end(),
            [&](const nlohmann::json& c) { return c.is_object() && c.value("name", std::string()) == it.key(); });
        if (!declared)
            stale.push_back(it.key());
    }
    bool changed = false;
    for (const std::string& key : stale)
        if (DrawStaleRow(key, actor.components[key], "The class has no such component any more."))
        {
            actor.components.erase(key);
            changed = true;
        }
    return changed;
}

} // namespace

// --- ScriptCatalog --------------------------------------------------------------

bool ScriptCatalog::Start()
{
    if (!m_session.Start(SE::ScriptHost{}))
    {
        SE_LOG_ERROR("Editor: could not start the script schema session");
        return false;
    }
    RescanScriptFiles();
    ReloadScenes();
    return true;
}

void ScriptCatalog::Stop()
{
    if (m_session.IsRunning())
        m_session.Stop();
    m_descriptions.clear();
}

const SE::ScriptDescription& ScriptCatalog::Describe(const std::string& path)
{
    const int frame = ImGui::GetFrameCount();
    auto it = m_descriptions.find(path);
    if (it != m_descriptions.end() && frame - it->second.frame < k_describeRefreshFrames &&
        frame >= it->second.frame)
        return it->second.description;

    CachedDescription& cached = m_descriptions[path];
    cached.frame = frame;
    if (m_session.IsRunning())
        cached.description = m_session.Describe(path);
    else
    {
        cached.description = {};
        cached.description.error = "Script session is not running";
    }
    return cached.description;
}

SE::ResolvedActorClass ScriptCatalog::ResolveActorClass(const std::string& path)
{
    const SE::ScriptDescription& desc = Describe(path);
    SE::ResolvedActorClass result;
    if (!desc.ok)
        result.error = desc.error;
    else if (!desc.actor)
        result.error = path + " is not an actor class: declare it with fox.actor { components = { ... } }";
    else
        result.components = desc.components;
    return result;
}

std::vector<std::string> ScriptCatalog::ActorClasses()
{
    std::vector<std::string> classes;
    for (const std::string& path : m_files)
    {
        const SE::ScriptDescription& desc = Describe(path);
        if (desc.ok && desc.actor)
            classes.push_back(path);
    }
    return classes;
}

void ScriptCatalog::RefreshActorPreviews(SE::SceneRuntime& scene)
{
    // A class is compared once per frame; a broken save keeps the last preview.
    std::unordered_set<std::string> changed;
    std::unordered_set<std::string> seen;
    for (const auto& actor : scene.actors)
    {
        const std::string& path = actor.def.actorClass;
        if (!seen.insert(path).second)
            continue;
        const SE::ScriptDescription& desc = Describe(path);
        if (!desc.ok || !desc.actor)
            continue;
        const auto [it, first] = m_previewedComponents.try_emplace(path, desc.components);
        if (first)
        {
            // The class failed when the level loaded and loads now.
            if (!actor.def.resolveError.empty())
                changed.insert(path);
        }
        else if (it->second != desc.components)
        {
            it->second = desc.components;
            changed.insert(path);
        }
    }
    if (changed.empty())
        return;
    for (int i = 0; i < static_cast<int>(scene.actors.size()); ++i)
        if (!scene.actors[i].spawned && changed.count(scene.actors[i].def.actorClass))
            scene.RebuildActor(i);
}

void ScriptCatalog::RescanScriptFiles()
{
    m_files.clear();
    std::error_code ec;
    const std::filesystem::path root = "Assets/Scripts";
    if (!std::filesystem::is_directory(root, ec))
        return;
    for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
    {
        if (!it->is_regular_file(ec))
            continue;
        const std::string path = it->path().generic_string();
        if (EndsWith(path, ".lua") && !EndsWith(path, "_test.lua"))
            m_files.push_back(path);
    }
    std::sort(m_files.begin(), m_files.end());
}

void ScriptCatalog::ReloadScenes()
{
    const SE::ProjectLoadResult loaded = SE::Project::Load();
    m_scenes = SE::Project::SceneList(loaded.project);
}

// --- Details section -------------------------------------------------------------

bool DrawScriptComponents(std::vector<SE::LevelScriptDefinition>& scripts,
                          ScriptCatalog& catalog, const SE::SceneRuntime& scene)
{
    static const char* const k_headerIcons[]    = { ICON_MD_OPEN_IN_NEW, ICON_MD_CLOSE };
    static const char* const k_headerTooltips[] = { "Open in the default editor", "Remove script" };
    bool changed = false;
    if (PropertyGrid::BeginCategory("Scripts", { ICON_MD_CODE, "Lua Components" }))
    {
        int removeIndex = -1;
        for (int i = 0; i < static_cast<int>(scripts.size()); ++i)
        {
            SE::LevelScriptDefinition& def = scripts[static_cast<size_t>(i)];
            PropertyGrid::CategoryOptions options;
            options.icon           = ICON_MD_DESCRIPTION;
            options.tooltip        = def.script.c_str();
            options.idSuffix       = i;
            options.buttonIcons    = k_headerIcons;
            options.buttonTooltips = k_headerTooltips;
            options.buttonCount    = 2;
            if (PropertyGrid::BeginCategory(FileName(def.script).c_str(), options))
            {
                const SE::ScriptDescription& desc = catalog.Describe(def.script);
                if (!desc.ok)
                    DrawErrorText(desc.error);
                changed |= DrawScriptProperties(def, desc, catalog, scene);
                if (desc.ok && desc.properties.empty())
                    DrawEmptyNote("No properties");
            }
            const int pressed = PropertyGrid::EndCategory();
            if (pressed == 0)
                OpenInShell(def.script);
            else if (pressed == 1)
                removeIndex = i;
        }
        if (removeIndex >= 0)
        {
            scripts.erase(scripts.begin() + removeIndex);
            changed = true;
        }
        changed |= DrawAddScriptPopup(scripts, catalog);
    }
    PropertyGrid::EndCategory();
    return changed;
}

bool DrawActorClassProperties(SE::SceneDescriptor::ActorEntry& actor, ScriptCatalog& catalog,
                              const SE::SceneRuntime& scene)
{
    bool changed = false;
    if (PropertyGrid::BeginCategory("Properties", { ICON_MD_TUNE, "Class Defaults Overrides" }))
    {
        const SE::ScriptDescription& desc = catalog.Describe(actor.actorClass);
        if (!desc.ok)
            DrawErrorText(desc.error);
        SE::LevelScriptDefinition def{ actor.actorClass, actor.properties };
        changed = DrawScriptProperties(def, desc, catalog, scene);
        if (changed)
            actor.properties = std::move(def.properties);
        if (desc.ok && desc.properties.empty())
            DrawEmptyNote("No properties");
    }
    PropertyGrid::EndCategory();
    return changed;
}

namespace {

const char* ComponentIcon(SE::ActorComponentType type)
{
    using Type = SE::ActorComponentType;
    switch (type)
    {
    case Type::Mesh:            return ICON_MD_CATEGORY;
    case Type::PointLight:      return ICON_MD_LIGHTBULB_OUTLINE;
    case Type::ParticleEmitter: return ICON_MD_GRAIN;
    case Type::Box:             return ICON_MD_CROP_SQUARE;
    case Type::Sphere:          return ICON_MD_PANORAMA_FISH_EYE;
    }
    return ICON_MD_VIEW_IN_AR;
}

bool IsTransformField(const std::string& name)
{
    return name == "position" || name == "rotation" || name == "scale";
}

const char* ComponentCategoryTitle(SE::ActorComponentType type)
{
    using Type = SE::ActorComponentType;
    switch (type)
    {
    case Type::Mesh:            return "Static Mesh";
    case Type::PointLight:      return "Point Light";
    case Type::ParticleEmitter: return "Particle Emitter";
    case Type::Box:             return "Box";
    case Type::Sphere:          return "Sphere";
    }
    return "Component";
}

void ApplyComponentTransformEdit(int partIndex, const SE::ActorComponentDefinition& classDef,
                                 const nlohmann::json& overrides,
                                 ComponentTransformEdit& transformEdit)
{
    float v[3];
    transformEdit.part = partIndex;
    ReadVec3(EffectiveValue(overrides, "position", ComponentValue(classDef, "position")), v, 0.0f);
    transformEdit.position = { v[0], v[1], v[2] };
    ReadVec3(EffectiveValue(overrides, "rotation", ComponentValue(classDef, "rotation")), v, 0.0f);
    transformEdit.rotation = { v[0], v[1], v[2] };
    ReadVec3(EffectiveValue(overrides, "scale", ComponentValue(classDef, "scale")), v, 1.0f);
    transformEdit.scale = { v[0], v[1], v[2] };
}

bool DrawComponentField(SE::ScriptPropertyInfo& field, const SE::ActorComponentDefinition& classDef,
                        nlohmann::json& overrides, ScriptCatalog& catalog,
                        const SE::SceneRuntime& scene)
{
    field.defaultValue = ComponentValue(classDef, field.name);
    const bool overridden = overrides.contains(field.name);
    nlohmann::json value;
    const RowResult result = DrawPropertyRow(
        field, EffectiveValue(overrides, field.name, field.defaultValue), overridden,
        value, catalog, scene);
    if (result == RowResult::None)
        return false;
    if (result == RowResult::Edited)
        SetOverride(overrides, field, std::move(value));
    else
        overrides.erase(field.name);
    return true;
}

} // namespace

bool DrawActorComponents(SE::SceneDescriptor::ActorEntry& actor, ScriptCatalog& catalog,
                         const SE::SceneRuntime& scene, ComponentTransformEdit& transformEdit)
{
    bool changed = false;
    if (!PropertyGrid::BeginCategory("Components", { ICON_MD_ACCOUNT_TREE, "Parts Overrides" }))
    {
        PropertyGrid::EndCategory();
        return false;
    }
    const SE::ResolvedActorClass cls = catalog.ResolveActorClass(actor.actorClass);
    if (!cls.error.empty())
    {
        DrawErrorText(cls.error);
        PropertyGrid::EndCategory();
        return false;
    }
    if (!actor.components.is_object())
        actor.components = nlohmann::json::object();

    for (size_t i = 0; i < cls.components.size(); ++i)
    {
        // The class was validated when it loaded (fox.actor checks every component).
        SE::ActorComponentDefinition classDef;
        std::string error;
        if (!SE::ParseActorComponent(cls.components[i], classDef, error))
            continue;
        const std::string title = classDef.name + "  (" + SE::ActorComponentTypeName(classDef.type) + ")";
        PropertyGrid::CategoryOptions options;
        options.icon     = ComponentIcon(classDef.type);
        options.idSuffix = static_cast<int>(i);
        options.tooltip  = "Class values until overridden; the reset arrow restores them.";
        if (PropertyGrid::BeginCategory(title.c_str(), options))
        {
            const auto existing = actor.components.find(classDef.name);
            nlohmann::json overrides = existing != actor.components.end() && existing->is_object()
                ? *existing : nlohmann::json::object();
            bool edited = false;
            bool transformChanged = false;
            for (SE::ScriptPropertyInfo& field : ComponentFields(classDef.type, scene))
            {
                if (!DrawComponentField(field, classDef, overrides, catalog, scene))
                    continue;
                edited = true;
                transformChanged |= IsTransformField(field.name);
            }
            if (edited)
            {
                if (overrides.empty())
                    actor.components.erase(classDef.name);
                else
                    actor.components[classDef.name] = overrides;
                changed = true;
            }
            if (transformChanged)
                ApplyComponentTransformEdit(static_cast<int>(i), classDef, overrides, transformEdit);
        }
        PropertyGrid::EndCategory();
    }
    changed |= DrawStaleComponentOverrides(actor, cls.components);
    if (cls.components.empty())
        DrawEmptyNote("No components");
    PropertyGrid::EndCategory();
    return changed;
}

bool DrawActorPartComponent(SE::SceneDescriptor::ActorEntry& actor, int partIndex,
                            ScriptCatalog& catalog, const SE::SceneRuntime& scene,
                            ComponentTransformEdit& transformEdit)
{
    const SE::ResolvedActorClass cls = catalog.ResolveActorClass(actor.actorClass);
    if (!cls.error.empty())
    {
        if (PropertyGrid::BeginCategory("Component", { ICON_MD_VIEW_IN_AR }))
            DrawErrorText(cls.error);
        PropertyGrid::EndCategory();
        return false;
    }
    if (partIndex < 0 || partIndex >= static_cast<int>(cls.components.size()))
        return false;

    SE::ActorComponentDefinition classDef;
    std::string error;
    if (!SE::ParseActorComponent(cls.components[partIndex], classDef, error))
        return false;

    if (!actor.components.is_object())
        actor.components = nlohmann::json::object();
    const auto existing = actor.components.find(classDef.name);
    nlohmann::json overrides = existing != actor.components.end() && existing->is_object()
        ? *existing : nlohmann::json::object();

    bool edited = false;
    bool transformChanged = false;

    if (PropertyGrid::BeginCategory("Transform", { ICON_MD_OPEN_WITH, "Location Move Rotate Scale" }))
    {
        auto editVec3 = [&](const char* label, const char* key, const std::array<float, 3>& defArr,
                            float speed, bool isScale, bool isRot, const char* tip) {
            float v[3] = { defArr[0], defArr[1], defArr[2] };
            if (const auto it = overrides.find(key); it != overrides.end())
                ReadVec3(*it, v, isScale ? 1.0f : 0.0f);
            const bool c = isScale
                ? PropertyGrid::Scale(label, v, defArr.data(), speed, 0.0f, tip)
                : PropertyGrid::Vector(label, v, 3, defArr.data(), speed, 0.0f, 0.0f,
                                       isRot ? "%.1f" : "%.3f", tip);
            if (!c)
                return;
            if (v[0] == defArr[0] && v[1] == defArr[1] && v[2] == defArr[2])
                overrides.erase(key);
            else
                overrides[key] = Vec3Json(v);
            edited = true;
            transformChanged = true;
        };
        editVec3("Position", "position", classDef.transform.position, 0.05f, false, false,
                 "Local position relative to the actor root.");
        editVec3("Rotation", "rotation", classDef.transform.rotationDegrees, 0.5f, false, true,
                 "Local Euler rotation (pitch, yaw, roll in degrees) relative to the actor root.");
        editVec3("Scale", "scale", classDef.transform.scale, 0.01f, true, false,
                 "Local scale relative to the actor root.");
    }
    PropertyGrid::EndCategory();

    PropertyGrid::CategoryOptions opts;
    opts.icon    = ComponentIcon(classDef.type);
    opts.tooltip = "Class values until overridden; the reset arrow restores them.";
    if (PropertyGrid::BeginCategory(ComponentCategoryTitle(classDef.type), opts))
    {
        for (SE::ScriptPropertyInfo& field : ComponentFields(classDef.type, scene))
        {
            if (IsTransformField(field.name))
                continue;
            edited |= DrawComponentField(field, classDef, overrides, catalog, scene);
        }
    }
    PropertyGrid::EndCategory();

    if (edited)
    {
        if (overrides.empty())
            actor.components.erase(classDef.name);
        else
            actor.components[classDef.name] = overrides;
    }
    if (transformChanged)
        ApplyComponentTransformEdit(partIndex, classDef, overrides, transformEdit);
    return edited;
}

} // namespace Editor
