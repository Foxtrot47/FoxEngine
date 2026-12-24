#include "EditorPreferences.h"
#include "EditorCamera.h"
#include "EditorGizmo.h"
#include "EditorViewportToolbar.h"
#include <cstdlib>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace Editor {

void AddRecentScene(std::vector<std::string>& recent, const std::string& path)
{
    if (path.empty())
        return;
    recent.erase(std::remove(recent.begin(), recent.end(), path), recent.end());
    recent.insert(recent.begin(), path);
    if (recent.size() > k_maxRecentScenes)
        recent.resize(k_maxRecentScenes);
}

namespace {
constexpr const char* k_typeName = "FoxEditor";
constexpr const char* k_entryName = "Preferences";
constexpr const char* k_recentKey = "Recent";
}

struct PreferencesIni
{
    static void* ReadOpen(ImGuiContext*, ImGuiSettingsHandler* handler, const char* name)
    {
        if (std::strcmp(name, k_entryName) != 0)
            return nullptr;
        auto* prefs = static_cast<Preferences*>(handler->UserData);
        prefs->m_recent->clear();
        return prefs;
    }
    static void ReadLine(ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line)
    {
        static_cast<Preferences*>(entry)->ReadLine(line);
    }
    static void ApplyAll(ImGuiContext*, ImGuiSettingsHandler* handler)
    {
        // Loaded values are the saved state: no immediate re-save.
        static_cast<Preferences*>(handler->UserData)->TakeSnapshot();
    }
    static void WriteAll(ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* out)
    {
        static_cast<const Preferences*>(handler->UserData)->Write(*out);
    }
};

void Preferences::Register(EditorCamera& camera, GizmoSettings& gizmo, ViewportOptions& view,
                           PanelVisibility& panels, std::vector<std::string>& recentScenes)
{
    m_camera = &camera;
    m_gizmo  = &gizmo;
    m_recent = &recentScenes;
    ShowFlags& show = view.show;
    m_bools = {
        { "Gizmo.LocalSpace", &gizmo.localSpace },
        { "Gizmo.TranslationSnap", &gizmo.translationSnap },
        { "Gizmo.RotationSnap", &gizmo.rotationSnap },
        { "Gizmo.ScaleSnap", &gizmo.scaleSnap },
        { "View.Statistics", &view.showStats },
        { "View.OrientationAxes", &view.showAxes },
        { "View.Realtime", &view.realtime },
        { "Show.Grid", &show.grid },
        { "Show.Icons", &show.icons },
        { "Show.SelectionOutline", &show.selectionOutline },
        { "Show.LightRadius", &show.lightRadius },
        { "Show.LightCones", &show.lightCones },
        { "Show.ReflectionProbes", &show.reflectionProbes },
        { "Show.ParticleShapes", &show.particleShapes },
        { "Show.ActorComponents", &show.actorComponents },
        { "Show.Empties", &show.empties },
        { "Show.CharacterSpawn", &show.characterSpawn },
        { "Show.PhysicsFloor", &show.physicsFloor },
        { "Show.Bounds", &show.bounds },
        { "Show.Pivot", &show.pivot },
        { "Panel.Outliner", &panels.outliner },
        { "Panel.Details", &panels.details },
        { "Panel.ContentBrowser", &panels.contentBrowser },
        { "Panel.Console", &panels.console },
    };
    m_floats = {
        { "Camera.MoveSpeed", &camera.moveSpeed, 0.2f, 400.0f },
        { "Camera.Sensitivity", &camera.sensitivity, 0.05f, 0.5f },
        { "Gizmo.TranslationStep", &gizmo.translationStep, 0.001f, 1000.0f },
        { "Gizmo.RotationStep", &gizmo.rotationStep, 0.1f, 180.0f },
        { "Gizmo.ScaleStep", &gizmo.scaleStep, 0.001f, 10.0f },
        { "UI.FontScale", &ImGui::GetStyle().FontScaleMain, 0.5f, 3.0f },
    };
    m_savedBools.resize(m_bools.size());
    m_savedFloats.resize(m_floats.size());
    TakeSnapshot();

    ImGuiSettingsHandler handler;
    handler.TypeName   = k_typeName;
    handler.TypeHash   = ImHashStr(k_typeName);
    handler.ReadOpenFn = &PreferencesIni::ReadOpen;
    handler.ReadLineFn = &PreferencesIni::ReadLine;
    handler.ApplyAllFn = &PreferencesIni::ApplyAll;
    handler.WriteAllFn = &PreferencesIni::WriteAll;
    handler.UserData   = this;
    ImGui::AddSettingsHandler(&handler);
}

void Preferences::ReadLine(const char* line)
{
    const char* equals = std::strchr(line, '=');
    if (!equals)
        return;
    const size_t keyLength = static_cast<size_t>(equals - line);
    const char* value = equals + 1;
    auto keyIs = [&](const char* key) {
        return std::strlen(key) == keyLength && std::strncmp(line, key, keyLength) == 0;
    };
    if (keyIs(k_recentKey))
    {
        const std::string path = value;
        if (!path.empty() && m_recent->size() < k_maxRecentScenes &&
            std::find(m_recent->begin(), m_recent->end(), path) == m_recent->end())
            m_recent->push_back(path);
        return;
    }
    for (const BoolField& field : m_bools)
    {
        char* end = nullptr;
        const long parsed = std::strtol(value, &end, 10);
        if (keyIs(field.key) && end != value)
        {
            *field.value = parsed != 0;
            return;
        }
    }
    for (const FloatField& field : m_floats)
    {
        char* end = nullptr;
        const float parsed = std::strtof(value, &end);
        if (keyIs(field.key) && end != value)
        {
            *field.value = std::clamp(parsed, field.min, field.max);
            return;
        }
    }
}

void Preferences::Write(ImGuiTextBuffer& out) const
{
    out.appendf("[%s][%s]\n", k_typeName, k_entryName);
    for (const BoolField& field : m_bools)
        out.appendf("%s=%d\n", field.key, *field.value ? 1 : 0);
    for (const FloatField& field : m_floats)
        out.appendf("%s=%g\n", field.key, *field.value);
    for (const std::string& path : *m_recent)
        out.appendf("%s=%s\n", k_recentKey, path.c_str());
    out.append("\n");
}

void Preferences::TakeSnapshot()
{
    for (size_t i = 0; i < m_bools.size(); ++i)
        m_savedBools[i] = *m_bools[i].value;
    for (size_t i = 0; i < m_floats.size(); ++i)
        m_savedFloats[i] = *m_floats[i].value;
    m_savedRecent = *m_recent;
}

void Preferences::Update()
{
    bool changed = *m_recent != m_savedRecent;
    for (size_t i = 0; i < m_bools.size() && !changed; ++i)
        changed = *m_bools[i].value != m_savedBools[i];
    for (size_t i = 0; i < m_floats.size() && !changed; ++i)
        changed = *m_floats[i].value != m_savedFloats[i];
    if (!changed)
        return;
    TakeSnapshot();
    ImGui::MarkIniSettingsDirty();
}

void Preferences::ResetToDefaults()
{
    const EditorCamera camera{};
    m_camera->moveSpeed   = camera.moveSpeed;
    m_camera->sensitivity = camera.sensitivity;
    const GizmoSettings gizmo{};
    m_gizmo->translationSnap = gizmo.translationSnap;
    m_gizmo->rotationSnap    = gizmo.rotationSnap;
    m_gizmo->scaleSnap       = gizmo.scaleSnap;
    m_gizmo->translationStep = gizmo.translationStep;
    m_gizmo->rotationStep    = gizmo.rotationStep;
    m_gizmo->scaleStep       = gizmo.scaleStep;
    ImGui::GetStyle().FontScaleMain = 1.0f;
}

void Preferences::DrawWindow(bool& open)
{
    if (!open)
        return;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            { 0.5f, 0.5f });
    if (!ImGui::Begin("Editor Preferences", &open,
                      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse |
                      ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::End();
        return;
    }
    const float width = 220.0f;
    ImGui::SeparatorText("Viewport Camera");
    ImGui::SetNextItemWidth(width);
    ImGui::SliderFloat("Move speed", &m_camera->moveSpeed, 0.2f, 400.0f, "%.1f units/s",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SetNextItemWidth(width);
    ImGui::SliderFloat("Look sensitivity", &m_camera->sensitivity, 0.05f, 0.5f, "%.2f");

    ImGui::SeparatorText("Snapping");
    ImGui::SetNextItemWidth(width);
    ImGui::DragFloat("Move grid", &m_gizmo->translationStep, 0.01f, 0.001f, 1000.0f, "%g units",
                     ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(width);
    ImGui::DragFloat("Rotation step", &m_gizmo->rotationStep, 0.1f, 0.1f, 180.0f, "%g\xC2\xB0",
                     ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(width);
    ImGui::DragFloat("Scale step", &m_gizmo->scaleStep, 0.001f, 0.001f, 10.0f, "%g",
                     ImGuiSliderFlags_AlwaysClamp);

    ImGui::SeparatorText("Interface");
    ImGui::SetNextItemWidth(width);
    ImGui::SliderFloat("UI scale", &ImGui::GetStyle().FontScaleMain, 0.75f, 2.0f, "%.2f",
                       ImGuiSliderFlags_AlwaysClamp);

    ImGui::Spacing();
    ImGui::Separator();
    if (ImGui::Button("Reset to Defaults"))
        ResetToDefaults();
    ImGui::SameLine();
    ImGui::TextDisabled("Saved to editor.ini automatically.");
    ImGui::End();
}

} // namespace Editor
