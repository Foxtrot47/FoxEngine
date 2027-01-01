#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include "Engine/Game/GameModule.h"

struct SDL_Process;

namespace Editor {

// The project's C++ module while the editor runs: finds new builds of it, loads them, and builds it on
// request. The editor swaps it in; see EditorApp::ReloadModule.
class GameModuleReloader
{
public:
    GameModuleReloader() = default;
    ~GameModuleReloader();
    GameModuleReloader(const GameModuleReloader&) = delete;
    GameModuleReloader& operator=(const GameModuleReloader&) = delete;

    void Start(const std::string& name); // project.json "module"; empty without one
    const std::string& Name() const { return m_name; }

    // Every frame: looks for a new build now and then, and logs the output of a running one.
    void Update();
    bool HasNewBuild() const { return m_newBuild; }

    // Loads the build on disk. Null when that fails; it is logged, unless a later try can work.
    std::unique_ptr<SE::GameModule> Load();

    void Build(); // in the background; Update finds the result
    bool IsBuilding() const { return m_process != nullptr; }

private:
    struct Stamp
    {
        uintmax_t                       size = 0; // 0: no file
        std::filesystem::file_time_type time;
        bool operator==(const Stamp& other) const { return size == other.size && time == other.time; }
        bool operator!=(const Stamp& other) const { return !(*this == other); }
    };
    static Stamp ReadStamp(const std::filesystem::path& file);
    static std::array<Stamp, 2> EngineStamps();
    void ReadBuildOutput();

    std::string           m_name;
    std::filesystem::path m_file; // the build output
    Stamp                 m_tried; // the build that was loaded last, or could not be
    Stamp                 m_seen;  // at the last poll
    bool                  m_newBuild = false;
    int                   m_frame = 0;
    int                   m_nextCopy = 0;
    std::array<Stamp, 2>  m_engine; // FoxCore and FoxEngine, when the editor started

    SDL_Process* m_process = nullptr;
    std::string  m_line; // build output up to the next line break
};

} // namespace Editor
