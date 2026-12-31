#pragma once
#include <cstdint>
#include <string>
#include "Engine/Core/GraphicsSettings.h"

namespace SE {
class SceneRuntime;
}

namespace Editor {

// Edit > Project Settings: the project-wide rendering settings of
// project.json (`graphics`). Edits go to the level's SceneRuntime::graphics
// and apply to the running renderer at once (or with the next scene load);
// Save writes them to project.json, Revert restores the saved state.
class ProjectSettingsWindow
{
public:
    // The settings as saved in project.json; the edited settings must equal
    // them when this is called (project load).
    void SetSaved(const SE::GraphicsSettings& saved);
    // The edited settings differ from project.json.
    bool IsDirty() const { return m_dirty; }

    // outWidth/outHeight: the viewport size (FSR resolution readout).
    // Returns true when scene.graphics changed this frame.
    bool DrawWindow(bool& open, SE::SceneRuntime& scene, uint32_t outWidth, uint32_t outHeight);

private:
    enum class Section { Shadows, AmbientOcclusion, Reflections, GlobalIllumination, RayTracing, PostProcessing, AntiAliasing };

    // Save / Revert / Reset bar; true when it changed graphics.
    bool DrawHeader(SE::GraphicsSettings& graphics, bool sceneActive);
    void DrawSectionList();
    void ResetSection(SE::GraphicsSettings& graphics) const;

    SE::GraphicsSettings m_saved;
    std::string          m_saveError;
    Section              m_section = Section::Shadows;
    bool                 m_dirty = false;
};

} // namespace Editor
