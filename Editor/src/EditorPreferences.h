#pragma once
#include <string>
#include <vector>

struct ImGuiTextBuffer;

namespace Editor {

class EditorCamera;
struct GizmoSettings;
struct ViewportOptions;

// Dockable panels the Window menu can close (a closed panel is not drawn).
struct PanelVisibility
{
    bool outliner       = true;
    bool details        = true;
    bool contentBrowser = true;
    bool console        = true;
};

// File > Open Recent: newest first, at most k_maxRecentScenes.
inline constexpr size_t k_maxRecentScenes = 10;
void AddRecentScene(std::vector<std::string>& recent, const std::string& path);

// Editor preferences persisted in editor.ini under [FoxEditor][Preferences]
// through an ImGui settings handler: gizmo/snap settings, show flags, view
// options, camera speed/sensitivity, UI font scale, open panels and recent
// scenes. The values live in the bound objects; this class only reads,
// writes and edits them.
class Preferences
{
public:
    // Binds the persisted objects and registers the ini handler. Call once
    // before the first ImGui frame: the ini is read by the first NewFrame.
    // Every bound object must outlive the ImGui context.
    void Register(EditorCamera& camera, GizmoSettings& gizmo, ViewportOptions& view,
                  PanelVisibility& panels, std::vector<std::string>& recentScenes);

    // Once per frame: schedules an ini save when a persisted value changed.
    void Update();

    // Edit > Editor Preferences window (camera, snapping, interface).
    void DrawWindow(bool& open);

private:
    friend struct PreferencesIni; // ImGui settings handler callbacks
    struct BoolField  { const char* key; bool* value; };
    struct FloatField { const char* key; float* value; float min; float max; };

    void ReadLine(const char* line);
    void Write(ImGuiTextBuffer& out) const;
    void ResetToDefaults();
    void TakeSnapshot();

    EditorCamera*             m_camera = nullptr;
    GizmoSettings*            m_gizmo = nullptr;
    std::vector<std::string>* m_recent = nullptr;
    std::vector<BoolField>    m_bools;
    std::vector<FloatField>   m_floats;
    // Last seen values, to detect edits without per-widget change wiring.
    std::vector<bool>         m_savedBools;
    std::vector<float>        m_savedFloats;
    std::vector<std::string>  m_savedRecent;
};

} // namespace Editor
