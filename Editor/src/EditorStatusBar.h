#pragma once
#include <memory>
#include <string>
#include <imgui.h>

struct ID3D11Device;

namespace Editor {

class Console;
class SystemMonitor;

// What the status bar shows this frame.
struct StatusBarInfo
{
    const char*         sceneFile = "";      // file name of the open scene
    bool                dirty = false;       // unsaved changes
    const char*         playState = "Edit";  // Edit / Starting / Playing / Stopping
    ImU32               playColor = 0;       // 0 = default text colour
    const Console*      console = nullptr;
    ID3D11Device*       device = nullptr;    // D3D11 device for GPU / VRAM queries
    bool                loading = false;
    const char*         loadPhase = "";
    float               loadProgress = 0.0f; // 0..1
    float               fps = 0.0f;
    float               frameMs = 0.0f;
    float               gpuFrameMs = 0.0f;
};

// UE-style status bar docked to the bottom of the main viewport (submit
// before the dock space): scene, play state, the newest log message coloured
// by severity, load progress, system telemetry and frame rate.
class StatusBar
{
public:
    StatusBar();
    ~StatusBar();
    StatusBar(const StatusBar&) = delete;
    StatusBar& operator=(const StatusBar&) = delete;

    void Draw(const StatusBarInfo& info);

private:
    std::string                    m_lastLog; // reused every frame
    std::unique_ptr<SystemMonitor> m_monitor;
};

} // namespace Editor
