// The generic game player. Everything game-specific lives in the project:
// project.json (window, startup scene, input actions, autoload scripts) and
// the scenes and Lua scripts it references. `FoxProject publish` ships this
// executable as <ProjectName>.exe next to the published content.
//
// Usage: FoxPlayer.exe [--project <dir-or-project.json>] [--scene <path>]
//        FoxPlayer.exe [--project <...>] --capture <spec.json> [--capture-out <dir>]

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "Engine/Core/Engine.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/Project.h"
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Game/GameModuleLoader.h"
#include "Engine/Input/SteamInput.h"
#include "Engine/Scene/SceneRuntime.h"
#include "Engine/Scripting/ScriptSystem.h"
#include "CaptureSession.h"

namespace {

std::string FileName(const std::string& path)
{
    const size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void ShowFatalError(const std::string& message)
{
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FoxPlayer", message.c_str(), nullptr);
}

struct LaunchOptions
{
    std::filesystem::path project;
    std::string error;
    std::string scene;                 // overrides project.json startupScene
    std::filesystem::path capture;     // absolute; empty = play normally (see CaptureSession)
    std::filesystem::path captureOut;  // absolute; empty = Cache/Captures/<spec name>
    uint32_t gpuMemoryMb = 0;          // run as on a card with this much; 0 = all of it
    std::vector<std::string> warnings; // logged once the log file is open
};

// Unknown arguments are warnings: launchers may pass their own.
LaunchOptions ParseCommandLine(int argc, char** argv)
{
    LaunchOptions options;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--project" || arg == "--scene" || arg == "--capture" || arg == "--capture-out")
        {
            if (i + 1 >= argc || argv[i + 1][0] == '\0' ||
                std::string(argv[i + 1]).rfind("--", 0) == 0)
            {
                options.error = "Expected a path after " + arg + ".";
                break;
            }
            if (arg == "--project") options.project = argv[++i];
            // The project becomes the working directory later: resolve against the shell's now.
            else if (arg == "--capture") options.capture = std::filesystem::absolute(argv[++i]);
            else if (arg == "--capture-out") options.captureOut = std::filesystem::absolute(argv[++i]);
            else options.scene = argv[++i];
        }
        else if (arg == "--gpu-memory")
        {
            if (i + 1 < argc)
                options.gpuMemoryMb = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            if (options.gpuMemoryMb == 0)
                options.error = "Expected a number of megabytes after --gpu-memory.";
        }
        else if (arg.rfind("--project=", 0) == 0)
        {
            options.project = arg.substr(10);
            if (options.project.empty()) options.error = "Expected a path after --project=.";
        }
        else if (arg.rfind("--scene=", 0) == 0)
        {
            options.scene = arg.substr(8);
            if (options.scene.empty()) options.error = "Expected a path after --scene=.";
        }
        else
            options.warnings.push_back("ignoring command-line argument '" + arg +
                                       "' (usage: --project <dir-or-project.json> --scene <path>)");
    }
    if (!options.scene.empty() && options.scene.find_first_of("\\/") == std::string::npos)
        options.scene = "Assets/Scenes/" + options.scene;
    return options;
}

} // namespace

class Player : public SE::Engine
{
public:
    ~Player()
    {
        m_scene.Shutdown();
    }

    void Shutdown()
    {
        if (m_scripts.IsRunning())
            m_scripts.Stop();
        GetInput().SetCursorCaptured(false);
        // The load worker may still be creating D3D resources. Join it before
        // the renderer and device are released by the base engine shutdown.
        m_scene.Shutdown();
        SE::Engine::Shutdown();
    }

    // capture (optional) must outlive the player.
    bool Setup(const SE::ProjectSettings& project, const std::string& startupScene, CaptureSession* capture)
    {
        m_capture = capture;
        m_title = project.window.title.empty() ? project.name : project.window.title;
        // Development runs show frame timings in the title; published games do not.
        SetTitleStats(!project.published && !capture);
        SetShaderHotReload(!project.published && !capture);
        SetTitleBase(m_title);
        if (project.window.fullscreen && !capture)
            GetWindow().ToggleFullscreen();

        if (!m_scene.Init(GetRenderer(), GetAssets(), GetInput(), GetAudio(),
                          GetWindow().GetWidth(), GetWindow().GetHeight()))
            return false;
        if (!project.module.empty())
        {
            m_module = SE::LoadGameModule(SE::GameModulePath(project.module), m_setupError);
            if (!m_module)
            {
                SE_LOG_ERROR("module: %s", m_setupError.c_str());
                return false;
            }
            m_scene.SetGameModule(m_module.get());
        }

        SE::ScriptHost host;
        host.module       = m_module.get();
        host.moduleName   = project.module;
        host.input        = &GetInput();
        if (project.steamAppId && !capture)
            m_steam = SE::CreateSteamInput(project);
        host.controllers  = m_steam.get();
        host.window       = &GetWindow();
        host.scene        = &m_scene;
        host.projectName  = project.name;
        host.published    = project.published;
        // Development runs pick up saved scripts while playing.
        host.hotReload    = !project.published && !capture;
        host.inputActions = project.inputActions;
        host.inputSets = project.inputSets;
        host.scenes       = SE::Project::SceneList(project);
        host.ui           = &GetUi();
        host.audio        = &GetAudio();
        if (!capture) // the player's saved graphics settings would change the images
            host.storagePath = SE::ScriptSystem::DefaultStoragePath(project.name);
        // Posted, so it is safe inside a script callback.
        host.requestQuit  = [this]() { GetWindow().RequestClose(); };
        host.setTitle     = [this](const std::string& title) {
            SetTitleBase(title.empty() ? m_title : title);
        };
        if (!m_scripts.Start(host, project.autoloads))
            return false;
        m_startupScene = startupScene;
        m_scene.graphics = project.graphics;
        if (capture)
        {
            GetClock().SetFixedDelta(CaptureSession::k_fixedDelta);
            m_scene.SetDeterministic(true);
            m_scene.graphics.rayTracing = {}; // the spec chooses what is ray-traced
        }
        m_scene.RequestSceneLoad(startupScene);
        SE_LOG_INFO("Player: running '%s' from %s", project.name.c_str(), startupScene.c_str());
        return true;
    }

    // Why Setup failed, when the player can fix it.
    const std::string& GetSetupError() const { return m_setupError; }

protected:
    void OnUpdate() override
    {
        // A ready signal while another load is already in flight belongs to
        // a superseded request (a script loaded another scene meanwhile).
        if (m_scene.TickSceneLoad([this]() { return GetWindow().PumpMessages(); }) &&
            !m_scene.IsLoading())
        {
            if (m_capture)
            {
                m_scripts.Execute("math.randomseed(1)");
                m_capture->OnSceneReady();
            }
            m_scripts.OnSceneReady();
        }

        if (m_capture && !m_scene.sceneLoadError.empty())
        {
            m_capture->Fail(m_scene.lastRequestedScenePath + ": " + m_scene.sceneLoadError);
            m_scene.sceneLoadError.clear();
        }

        m_scripts.SetViewRect({ 0.0f, 0.0f, static_cast<float>(GetWindow().GetWidth()),
                                static_cast<float>(GetWindow().GetHeight()) });
        m_scripts.SetInputFocus(!m_capture && GetWindow().HasFocus());
        if (!m_scene.HasScene() || m_scene.IsLoading())
        {
            // The game's loading screen. Captures never update the UI: a game told that the
            // screen is up would wait for it to close in every scene but the first.
            if (m_scene.HasScene() && !m_capture)
                m_scripts.UpdateUi(GetClock().GetDeltaTime());
            else if (!m_scene.sceneLoadError.empty())
                UpdateStartupFailure();
            return;
        }
        if (!m_scene.sceneLoadError.empty())
        {
            // A failed fox.scene.load leaves the current scene running.
            SE_LOG_ERROR("Could not load scene %s: %s", m_scene.lastRequestedScenePath.c_str(),
                         m_scene.sceneLoadError.c_str());
            m_scene.sceneLoadError.clear();
        }

        if (m_capture)
        {
            const std::string setup = m_capture->DueSetupScript();
            if (!setup.empty())
            {
                const SE::ScriptEvalResult result = m_scripts.Execute(setup);
                if (!result.ok)
                    m_capture->Fail("lua: " + result.text);
            }
        }
        m_scripts.Simulate(m_capture ? m_capture->SimulationDelta() : GetClock().GetDeltaTime());
        if (m_capture)
        {
            m_capture->BeforeRender(m_scene);
        }
        else
        {
            m_scripts.UpdateUi(GetClock().GetDeltaTime());
            m_scene.UpdateAudio(GetClock().GetDeltaTime());
        }

        const SE::Rhi::TextureDesc& output = GetRenderer().GetRhi().BackBuffer()->Desc();
        m_scene.Render(output.width, output.height);
    }

    void OnPostProcess() override
    {
        if (m_scene.HasScene() && !m_scene.IsLoading()) // else the loading UI draws over the cleared back buffer
        {
            m_scene.PostProcess(GetRenderer().GetRhi().BackBuffer(), GetClock().GetDeltaTime());
            m_scene.GenerateFrame(); // before the UI, which generated frames must not smear
            if (!m_capture)
                m_scripts.DrawUi(*GetRenderer().GetRhi().BackBuffer());
        }
        // The loading screen draws directly over the cleared back buffer.
        else if (!m_scene.HasScene() || !m_scripts.DrawUi(*GetRenderer().GetRhi().BackBuffer()))
            DrawLoadingScreen();
    }

    void OnPrePresent() override
    {
        if (m_capture && !m_capture->AfterFrame(GetRenderer(), m_scene))
            GetWindow().RequestClose();
    }

private:
    // The startup scene failed to load, so there is nothing to play.
    void UpdateStartupFailure()
    {
        if (GetInput().IsKeyPressed('R'))
        {
            m_scene.sceneLoadError.clear();
            m_scene.RequestSceneLoad(m_startupScene);
        }
        if (GetInput().IsKeyPressed(SE::Key::Escape))
            GetWindow().RequestClose();
    }

    // For the startup level, whose scripts have not started yet, and for games
    // without a loading screen of their own (a during_loading tree).
    void DrawLoadingScreen()
    {
        const SE::LevelLoadStatus status = m_scene.GetLoadStatus();
        const char* phase = "Reading level data";
        switch (status.state)
        {
        case SE::LevelLoadState::Preparing: phase = "Preparing level dependencies"; break;
        case SE::LevelLoadState::Uploading: phase = "Uploading level resources"; break;
        case SE::LevelLoadState::Complete:  phase = "Ready"; break;
        case SE::LevelLoadState::Failed:    phase = "Load failed"; break;
        case SE::LevelLoadState::Cancelled: phase = "Load cancelled"; break;
        default: break;
        }
        const bool failed = !m_scene.sceneLoadError.empty();
        const std::string& path = m_scene.IsLoading() ? m_scene.GetLoadingScenePath()
                                                      : m_scene.lastRequestedScenePath;

        const float width = static_cast<float>(GetWindow().GetWidth());
        const float height = static_cast<float>(GetWindow().GetHeight());
        const float s = (std::max)(height / 1080.0f, 0.6f);
        const SE::UiRect view = { 0.0f, 0.0f, width, height };
        constexpr SE::UiColor k_text = SE::UiRgba(240, 241, 243), k_dim = SE::UiRgba(146, 150, 157);
        constexpr SE::UiColor k_error = SE::UiRgba(255, 92, 80);

        SE::UiFontLibrary& fonts = GetUi().Fonts();
        fonts.BeginFrame();
        m_loadingList.Clear();
        SE::UiRectStyle fill;
        fill.fill = fill.fillEnd = SE::UiRgba(12, 13, 15);
        m_loadingList.Rect(view, fill, view);

        const auto text = [&](const char* font, float size, const std::string& value, float x, float y,
                              SE::UiColor color) {
            SE::UiTextStyle style;
            style.font = (std::max)(fonts.Find(font), 0);
            style.pixelSize = static_cast<int>(size * s);
            m_loadingList.Text(fonts, style, value, x, y, color, view);
        };
        const float left = 72.0f * s, bottom = height - 72.0f * s;
        text("semibold", 40.0f, LevelTitle(path), left, bottom - 96.0f * s, k_text);
        text("default", 20.0f, failed ? m_scene.sceneLoadError + "   [R] Retry   [Esc] Quit" : phase, left,
             bottom - 38.0f * s, failed ? k_error : k_dim);

        const float barWidth = width - 2.0f * left, barHeight = (std::max)(3.0f * s, 2.0f);
        SE::UiRectStyle bar;
        bar.fill = bar.fillEnd = SE::UiRgba(255, 255, 255, 28);
        m_loadingList.Rect({ left, bottom, barWidth, barHeight }, bar, view);
        bar.fill = bar.fillEnd = failed ? k_error : k_text;
        m_loadingList.Rect({ left, bottom, barWidth * std::clamp(status.progress, 0.0f, 1.0f), barHeight }, bar, view);
        GetUi().Draw(m_loadingList, *GetRenderer().GetRhi().BackBuffer());
    }

    // "Assets/Scenes/shooting_range.json" -> "Shooting Range"
    static std::string LevelTitle(const std::string& path)
    {
        std::string title = FileName(path);
        title.erase((std::min)(title.find_last_of('.'), title.size()));
        bool first = true;
        for (char& c : title)
        {
            c = c == '_' ? ' ' : first ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
            first = c == ' ';
        }
        return title;
    }

    std::string m_setupError;
    std::unique_ptr<SE::ControllerActions> m_steam; // used by m_scripts
    std::unique_ptr<SE::GameModule> m_module; // used by m_scene and m_scripts
    SE::SceneRuntime  m_scene;
    SE::ScriptSystem  m_scripts;
    SE::UiDrawList    m_loadingList;
    std::string       m_title;         // window title when no script set one
    std::string       m_startupScene;
    CaptureSession*   m_capture = nullptr;
};

int main(int argc, char** argv)
{
    const LaunchOptions options = ParseCommandLine(argc, argv);
    if (!options.error.empty())
    {
        ShowFatalError(options.error + "\nUsage: --project <dir-or-project.json> --scene <path>");
        return 1;
    }
    if (!SE::SetProjectRootCwd(options.project))
    {
        ShowFatalError("Could not select a project. Use --project <dir-or-project.json> to select a valid project.");
        return 1;
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(SE::Project::k_fileName, ec))
    {
        ShowFatalError("No project.json in " + std::filesystem::current_path(ec).string() +
                       ".\nUse --project <dir-or-project.json> to select a valid project.");
        return 1;
    }
    // A broken project would run without its scripts or input: refuse instead.
    const SE::ProjectLoadResult loaded = SE::Project::Load();
    if (!loaded.Succeeded())
    {
        std::string message = "project.json has errors (run `FoxProject check` for details):\n";
        for (size_t i = 0; i < loaded.errors.size() && i < 10; ++i)
            message += "\n" + loaded.errors[i];
        if (loaded.errors.size() > 10)
            message += "\n...";
        ShowFatalError(message);
        return 1;
    }
    const SE::ProjectSettings& project = loaded.project;

    // Captures run unattended: errors go to the log and the exit code, not a dialog.
    CaptureSession capture;
    const bool capturing = !options.capture.empty();
    std::string captureError;
    if (capturing && !capture.Load(options.capture,
                                   options.captureOut.empty()
                                       ? std::filesystem::absolute("Cache/Captures" / options.capture.stem())
                                       : options.captureOut,
                                   captureError))
    {
        SE::Logger::Get().Initialize("FoxEngine.log");
        SE_LOG_ERROR("Capture: %s", captureError.c_str());
        SE::Logger::Get().Shutdown();
        return 1;
    }

    std::string startupScene = capturing ? capture.FirstScene() : options.scene;
    if (startupScene.empty())
        startupScene = project.startupScene;
    if (startupScene.empty())
    {
        const std::vector<std::string> scenes = SE::Project::SceneList(project);
        if (!scenes.empty())
            startupScene = scenes.front();
    }
    if (startupScene.empty())
    {
        ShowFatalError("Nothing to play: project.json has no startupScene and Assets/Scenes has no scenes.");
        return 1;
    }

    SE::WindowDesc desc;
    desc.title  = project.window.title.empty() ? project.name : project.window.title;
    desc.width  = capturing ? capture.Width() : project.window.width;
    desc.height = capturing ? capture.Height() : project.window.height;
    desc.offscreen = capturing;
    desc.rayTracing = !capturing || capture.RayTracing();
    desc.gpuMemoryMb = options.gpuMemoryMb;

    Player player;
    if (!player.Initialize(desc))
        return 1;
    for (const std::string& warning : options.warnings)
        SE_LOG_WARN("%s", warning.c_str());
    if (!player.Setup(project, startupScene, capturing ? &capture : nullptr))
    {
        player.Shutdown();
        if (capturing)
            return 1;
        ShowFatalError(player.GetSetupError().empty() ? "Could not start the game; see FoxEngine.log."
                                                      : "Could not start the game: " + player.GetSetupError());
        return 1;
    }
    player.Run();
    const bool lost = player.GetRenderer().GetRhi().IsLost();
    player.Shutdown();
    if (lost && !capturing)
        ShowFatalError("The graphics card stopped responding or was removed. Please start the game again.");
    return lost || (capturing && !capture.Succeeded()) ? 1 : 0;
}
