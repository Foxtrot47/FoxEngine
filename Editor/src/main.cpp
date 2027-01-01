#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <DirectXMath.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "Engine/Core/Engine.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/Project.h"
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Scene/SceneLoader.h"
#include "Engine/Scene/SceneRuntime.h"
#include "Engine/Scene/SceneSaver.h"
#include "Engine/Scripting/ScriptSystem.h"
#include "EditorTheme.h"
#include "EditorCamera.h"
#include "EditorViewportToolbar.h"
#include "EditorViewportDraw.h"
#include "EditorPanels.h"
#include "EditorSelection.h"
#include "EditorUndo.h"
#include "EditorGizmo.h"
#include "EditorEntityOps.h"
#include "EditorOutliner.h"
#include "EditorDetails.h"
#include "EditorContentBrowser.h"
#include "EditorConsole.h"
#include "EditorScripts.h"
#include "EditorGameModule.h"
#include "EditorMcpTools.h"
#include "EditorIcons.h"
#include "EditorWidgets.h"
#include "EditorPreferences.h"
#include "EditorProjectSettings.h"
#include "EditorShortcuts.h"
#include "EditorShowMenu.h"
#include "EditorStatsOverlay.h"
#include "EditorStatusBar.h"
#include "ImGuiLayer.h"
#include <ImGuizmo.h>

class EditorApp : public SE::Engine
{
public:
    ~EditorApp()
    {
        m_scene.Shutdown();
    }

    void Shutdown()
    {
        m_mcp.reset();
        m_editorCam.CancelDrag();
        if (m_scripts.IsRunning())
            m_scripts.Stop();
        GetInput().SetCursorCaptured(false);
        m_scriptCatalog.Stop();
        // The load worker may still be creating D3D resources. Join it before
        // the renderer and device are released by the base engine shutdown.
        m_scene.Shutdown();
        if (m_imguiReady)
        {
            m_imguiReady = false;
            m_imgui.Shutdown();
        }
        SE::Engine::Shutdown();
        m_console.Detach();
    }

    // mcpPort 0 disables the MCP server.
    bool Setup(const std::string& scenePath, uint16_t mcpPort, const SE::ProjectSettings& project)
    {
        m_console.Attach();
        if (!m_imgui.Init(GetWindow().GetSDL(), GetRenderer().GetRhi()))
            return false;
        m_imguiReady = true;
        ImGui::GetIO().IniFilename = "editor.ini";
        SetTitleBase("FoxEditor");
        Editor::ApplyTheme();
        // Read from editor.ini by the first ImGui frame.
        m_preferences.Register(m_editorCam, m_gizmoSettings, m_viewOptions, m_panels, m_recentScenes);
        // Window close goes through the unsaved-changes prompt.
        GetWindow().SetCloseInterception(true);

        if (!m_scene.Init(GetRenderer(), GetAssets(), GetInput(), GetAudio(),
                          GetWindow().GetWidth(), GetWindow().GetHeight()))
            return false;
        // Before the first scene load, which applies them.
        m_scene.graphics = project.graphics;
        m_projectSettings.SetSaved(project.graphics);
        m_moduleReloader.Start(project.module);
        if (!project.module.empty())
        {
            m_module = m_moduleReloader.Load(); // without it the editor runs on, and takes it once built
            m_scene.SetGameModule(m_module.get());
        }
        // A failure (logged) only disables the editor viewport helpers.
        m_viewportRenderer.Init(GetRenderer().GetRhi());
        // Script schemas for Details; a failure only disables property editing.
        m_scriptCatalog.Start(m_module.get(), m_moduleReloader.Name());
        // Edit mode previews placed actors from their class files; the play
        // session installs its own resolver while it runs.
        m_scene.actorClassResolver = [this](const std::string& path) {
            return m_scriptCatalog.ResolveActorClass(path);
        };

        const auto sceneFiles = SE::SceneLoader::ScanSceneDirectory("Assets/Scenes");
        if (sceneFiles.empty() && scenePath.empty())
        {
            SE_LOG_ERROR("No scene files found in Assets/Scenes/");
            return false;
        }

        std::string targetScene = scenePath.empty() ? sceneFiles[0] : scenePath;
        m_scene.RequestSceneLoad(targetScene);
        SE_LOG_INFO("Editor initial scene queued — %s", targetScene.c_str());
        if (mcpPort != 0)
            StartMcp(mcpPort);
        return true;
    }

    // The GPU is gone, so the editor has to close: the usual prompt cannot be drawn.
    void OfferSaveAfterDeviceLoss()
    {
        const char* message = "The graphics card stopped responding or was removed, so FoxEditor has to close.";
        if (!IsSceneDirtyNow())
        {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FoxEditor", message, nullptr);
            return;
        }
        const std::string text = std::string(message) + "\n\nSave the changes to " +
                                 (IsPlaySession() ? m_playScenePath : m_scene.currentScenePath) + "?";
        const SDL_MessageBoxButtonData buttons[] = { { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Don't Save" },
                                                     { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Save" } };
        const SDL_MessageBoxData box = { SDL_MESSAGEBOX_ERROR, nullptr, "FoxEditor", text.c_str(), 2, buttons, nullptr };
        int button = 0;
        if (SDL_ShowMessageBox(&box, &button) && button == 1 && !SaveScene())
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FoxEditor", "The scene could not be saved; see FoxEngine.log.", nullptr);
    }

protected:
    void OnEvent(const SDL_Event& event) override
    {
        // While captured the cursor stands still, so ImGui must not see it move.
        if (m_imguiReady && (event.type != SDL_EVENT_MOUSE_MOTION || !GetInput().IsCursorCaptured()))
            Editor::ImGuiLayer::HandleEvent(event);
    }

    void OnUpdate() override
    {
        m_imgui.BeginFrame(GetWindow().GetWidth(), GetWindow().GetHeight());
        // A ready signal while another load is already in flight belongs to a
        // superseded request (e.g. Stop pressed while the play scene loaded).
        if (m_scene.TickSceneLoad([this]() { return GetWindow().PumpMessages(); }) &&
            !m_scene.IsLoading())
            OnSceneLoadReady();
        UpdatePlayTransitions();
        if (m_mcp) m_mcp->BeginFrame();

        // Match the offscreen viewport RT to last frame's panel size before
        // this frame's ImGui::Image captures its SRV.
        UpdateViewportRT();

        const bool sceneActive = m_scene.HasScene() && !m_scene.IsLoading();
        if (sceneActive && m_playState == PlayState::Edit)
            UpdateDirtyFlag();
        // Resolve this frame's image, toolbar and gizmo ownership before
        // camera input. Using last frame's window hover let UI clicks navigate.
        DrawUI(sceneActive);
        m_preferences.Update();
        if (std::exchange(m_togglePlayRequested, false))
            TogglePlay();
        UpdateModule();
        if (m_scene.HasScene() && !m_scene.IsLoading() && m_viewportRT.IsValid())
            UpdateSceneViewport();
        else if (m_playState == PlayState::Playing && m_scene.IsLoading() && m_viewportRT.IsValid())
        {
            SetPlayView();
            m_scripts.UpdateUi(GetClock().GetDeltaTime());
        }

        const std::string openRequest = m_contentBrowser.TakeSceneOpenRequest();
        if (!openRequest.empty())
            RequestSceneAction(SceneAction::Open, openRequest);
        if (GetWindow().ConsumeCloseRequest())
            RequestExit();
    }

    void OnPostProcess() override
    {
        const bool rendered = m_scene.HasScene() && !m_scene.IsLoading() && m_viewportRT.IsValid();
        if (rendered)
        {
            const bool animate = m_viewOptions.realtime || m_playState != PlayState::Edit;
            m_viewportRT.To(GetRenderer().GetRhi().Commands(), SE::Rhi::State::RenderTarget);
            m_scene.PostProcess(m_viewportRT.GetTexture(), animate ? GetClock().GetDeltaTime() : 0.0f);
            // Editor helpers go on top of the final image: no TAA, bloom or tone mapping.
            if (m_playState == PlayState::Edit && !m_viewOptions.gameView)
                m_viewportRenderer.Render(GetRenderer().GetRhi(), m_scene, m_selection, m_viewOptions.show,
                                          m_viewportRT);
            // The game's own UI is part of its image (viewport screenshots show it).
            if (m_playState == PlayState::Playing && m_playSimulated)
                m_scripts.DrawUi(*m_viewportRT.GetTexture());
            m_viewportRT.To(GetRenderer().GetRhi().Commands(), SE::Rhi::State::ShaderRead); // for ImGui
        }
        // The game's loading screen, when it has one, replaces the editor's overlay.
        else if (m_playState == PlayState::Playing && m_scene.IsLoading() && m_viewportRT.IsValid())
        {
            SE::Rhi::CommandList& commands = GetRenderer().GetRhi().Commands();
            m_viewportRT.To(commands, SE::Rhi::State::RenderTarget);
            SE::Rhi::RenderPassDesc clear;
            clear.colors.Add({ m_viewportRT.GetTexture(), SE::Rhi::LoadOp::Clear, { 0.0f, 0.0f, 0.0f, 1.0f } });
            commands.BeginRenderPass(clear);
            commands.EndRenderPass();
            m_playLoadingScreen = m_scripts.DrawUi(*m_viewportRT.GetTexture());
            m_viewportRT.To(commands, SE::Rhi::State::ShaderRead);
        }
        if (!m_scene.IsLoading())
            m_playLoadingScreen = true;
        if (m_mcp && (rendered || (m_playState == PlayState::Playing && m_playLoadingScreen)))
            m_mcp->OnViewportRendered();
        m_imgui.EndFrame();
    }

    void OnPrePresent() override
    {
        if (m_mcp) m_mcp->OnFrameRendered();
    }

private:
    void StartMcp(uint16_t port)
    {
        Editor::McpEditorAccess access;
        access.scene       = &m_scene;
        access.selection   = &m_selection;
        access.undo        = &m_undo;
        access.camera      = &m_editorCam;
        access.viewOptions = &m_viewOptions;
        access.gizmoOp     = &m_gizmoOp;
        access.scripts     = &m_scripts;
        access.console     = &m_console;
        access.input       = &GetInput();
        access.renderer    = &GetRenderer();
        access.clock       = &GetClock();
        access.assets      = &GetAssets();
        access.viewportRT  = &m_viewportRT;
        access.imageMin    = &m_imageMin;
        access.imageMax    = &m_imageMax;
        access.playState = [this]() {
            switch (m_playState)
            {
            case PlayState::Starting: return "starting";
            case PlayState::Playing:  return "playing";
            case PlayState::Stopping: return "stopping";
            default:                  return "edit";
            }
        };
        access.canTogglePlay     = [this]() { return CanTogglePlay(); };
        access.requestTogglePlay = [this]() { m_togglePlayRequested = true; };
        access.isDirty           = [this]() { return IsSceneDirtyNow(); };
        access.save              = [this]() { return SaveScene(); };
        access.saveAs            = [this](const std::string& path) { return SaveSceneAs(path); };
        access.loadEditedScene   = [this](const std::string& json) {
            m_editedSceneJson = json;
            m_scene.RequestSceneLoad(m_scene.currentScenePath, json);
        };
        access.sceneReadyCount   = [this]() { return m_sceneReadyCount; };
        access.spawnPosition     = [this]() { return SpawnPosition(); };
        m_mcp = std::make_unique<Editor::McpTools>(std::move(access));
        if (!m_mcp->Start(port))
            m_mcp.reset();
        else
            m_mcpPort = port;
    }

    // Edit: the editor owns the scene. Starting/Stopping: the play or edit
    // copy of the scene is loading. Playing: scripts drive the scene.
    enum class PlayState { Edit, Starting, Playing, Stopping };

    // Pose of the scene camera component the editor camera drives.
    struct CameraPose
    {
        DirectX::XMFLOAT3 eye = {}, target = {}, up = {};
        float fovDeg = 60.0f, nearZ = 0.1f, farZ = 1000.0f;
        bool  orthographic = false;
        float orthoHeight = 20.0f;
    };

    // The editor's view of a scene, for when the same scene loads again.
    struct EditView
    {
        Editor::EditorCamera editorCam;
        CameraPose           camera;
        float                previewTime = 0.0f;
    };

    void KeepView()
    {
        m_keptView = { m_editorCam, CapturePose(*m_scene.camera), m_previewTime };
    }

    void RestoreView()
    {
        m_editorCam = m_keptView.editorCam;
        ApplyPose(m_keptView.camera, *m_scene.camera);
        m_previewTime = m_keptView.previewTime;
        m_scene.ResetTemporalHistory();
    }

    bool IsPlaySession() const { return m_playState != PlayState::Edit; }

    void UpdateSceneViewport()
    {
        const float dt = GetClock().GetDeltaTime();
        if (m_playState == PlayState::Playing)
        {
            m_scene.drawDebugHelpers = false;
            m_scene.simulatePhysics = true;
            UpdatePlayViewport(dt);
            m_scene.UpdateAudio(dt);
            m_scene.Render(m_viewportRT.GetWidth(), m_viewportRT.GetHeight());
            return;
        }
        if (IsPlaySession())
        {
            // Between play transitions: keep the image valid, simulate nothing.
            m_scene.drawDebugHelpers = false;
            m_scene.simulatePhysics = false;
            m_scene.Update(0.0f, m_previewTime);
            m_scene.Render(m_viewportRT.GetWidth(), m_viewportRT.GetHeight());
            return;
        }
        const bool blocked = ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive() ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) || m_marqueeActive;
        if (blocked && !ImGuizmo::IsUsing()) m_editorCam.CancelDrag();
        m_editorCam.Update(dt, GetInput(), *m_scene.camera,
            m_viewportHovered && !blocked, m_viewportSize.y);
        CheckViewportCameraCut();
        const float sceneDt = m_viewOptions.realtime ? dt : 0.0f;
        m_previewTime += sceneDt;
        // Engine collider/raycast debug draw; the editor helpers are drawn by m_viewportRenderer.
        m_scene.drawDebugHelpers = !m_viewOptions.gameView;
        // Edit mode animates the preview but never moves dynamic actors.
        m_scene.simulatePhysics = false;
        if (!m_scene.IsLoading())
            m_scriptCatalog.RefreshActorPreviews(m_scene);
        m_scene.Update(sceneDt, m_previewTime);
        m_scene.Render(m_viewportRT.GetWidth(), m_viewportRT.GetHeight());
    }

    // Scripts see the viewport image as their game view; Simulate drives
    // the scene update.
    void UpdatePlayViewport(float dt)
    {
        SetPlayView();
        // A captured cursor stands still, maybe over the Play button that started the
        // game: keep ImGui's pointer on the image so clicks belong to the game.
        if (m_gameFocused && GetInput().IsCursorCaptured())
            ImGui::GetIO().AddMousePosEvent((m_imageMin.x + m_imageMax.x) * 0.5f, (m_imageMin.y + m_imageMax.y) * 0.5f);
        m_scripts.Simulate(dt);
        m_scripts.UpdateUi(dt);
        m_playSimulated = true;
    }

    void SetPlayView()
    {
        const ImVec2 origin = ImGui::GetMainViewport()->Pos; // ImGui -> client coords
        m_scripts.SetViewRect({ m_imageMin.x - origin.x, m_imageMin.y - origin.y,
                                static_cast<float>(m_viewportRT.GetWidth()),
                                static_cast<float>(m_viewportRT.GetHeight()) });
        m_scripts.SetInputFocus(m_gameFocused || (m_mcp && m_mcp->AgentHasInputFocus()));
    }

    void CheckViewportCameraCut()
    {
        const auto view = m_editorCam.GetViewMode();
        const auto shading = m_scene.pipeline.viewShading;
        if (view == m_previousView && shading == m_previousShading) return;
        m_scene.ResetTemporalHistory();
        m_previousView = view;
        m_previousShading = shading;
    }

    void OnSceneLoadReady()
    {
        switch (m_playState)
        {
        case PlayState::Starting:
            m_playState = PlayState::Playing;
            m_playSimulated = false;
            m_gameFocused = true;
            m_scripts.OnSceneReady();
            SE_LOG_INFO("Play mode: running %s", m_playScenePath.c_str());
            break;
        case PlayState::Playing: // the game loaded another level
            m_selection.Clear();
            m_scripts.OnSceneReady();
            break;
        case PlayState::Stopping:
            FinishStop();
            break;
        default:
            OnSceneReady();
            break;
        }
        ++m_sceneReadyCount;
    }

    void OnSceneReady()
    {
        m_previewTime = 0.0f;
        m_editorCam.SyncFromCamera(*m_scene.camera);
        m_selection.Clear();
        m_undo.Clear(); // undo entries point into the previous scene
        // apply_scene_json and a module reload load unsaved edits: compare them
        // against the last save instead of treating them as clean.
        const bool restoreView = std::exchange(m_restoreView, false);
        if (!m_editedSceneJson.empty() && m_scene.lastRequestedSceneJson == m_editedSceneJson)
        {
            if (restoreView)
                RestoreView();
            m_scene.SyncDescriptorFromRuntime();
            m_sceneDirty = SE::SceneSaver::ToJson(m_scene.currentDesc) != m_savedSceneJson;
            m_dirtyCheckFrames = 0;
            UpdateWindowTitle();
        }
        else
            TakeSavedSnapshot();
        m_editedSceneJson.clear();
        Editor::AddRecentScene(m_recentScenes, m_scene.currentScenePath);
    }

    // --- The game's C++ module ---------------------------------------------

    void UpdateModule()
    {
        if (std::exchange(m_buildModuleRequested, false))
        {
            StopPlay();
            m_moduleReloader.Build();
        }
        m_moduleReloader.Update();
        if (!m_moduleReloader.HasNewBuild())
        {
            m_moduleWaits = false;
            return;
        }
        if (m_playState == PlayState::Starting || m_playState == PlayState::Playing)
        {
            if (!std::exchange(m_moduleWaits, true))
                SE_LOG_INFO("%s changed: it reloads when Play stops", m_moduleReloader.Name().c_str());
        }
        else if (m_playState == PlayState::Edit && !m_scene.IsLoading() && m_pendingAction == SceneAction::None)
            ReloadModule();
    }

    // Swaps in the new build. The open scene loads again from its unsaved state, so nothing of the old
    // module stays in use.
    void ReloadModule()
    {
        std::unique_ptr<SE::GameModule> module = m_moduleReloader.Load();
        if (!module)
            return;
        std::string json;
        if (m_scene.HasScene())
        {
            m_editorCam.CancelDrag();
            m_scene.SyncDescriptorFromRuntime();
            json = SE::SceneSaver::ToJson(m_scene.currentDesc);
            KeepView();
        }
        m_scriptCatalog.Stop();
        m_scene.SetGameModule(module.get());
        m_module = std::move(module);
        m_scriptCatalog.Start(m_module.get(), m_moduleReloader.Name());
        SE_LOG_INFO("Reloaded %s: undo history, selection and its debug views are reset", m_moduleReloader.Name().c_str());
        if (json.empty())
            return;
        m_undo.Clear();
        m_selection.Clear();
        CancelViewportGestures();
        m_restoreView = true;
        m_editedSceneJson = json;
        m_scene.RequestSceneLoad(m_scene.currentScenePath, json);
    }

    // --- Play mode ---------------------------------------------------------

    bool CanTogglePlay() const
    {
        switch (m_playState)
        {
        case PlayState::Edit:
            return m_scene.HasScene() && !m_scene.IsLoading() &&
                   m_pendingAction == SceneAction::None;
        case PlayState::Starting:
        case PlayState::Playing:
            return true;
        case PlayState::Stopping: // only to retry a failed restore
            return !m_scene.IsLoading() && !m_scene.sceneLoadError.empty();
        }
        return false;
    }

    void TogglePlay()
    {
        if (!CanTogglePlay())
            return;
        switch (m_playState)
        {
        case PlayState::Edit:     StartPlay(); break;
        case PlayState::Starting:
        case PlayState::Playing:  StopPlay(); break;
        case PlayState::Stopping:
            m_scene.sceneLoadError.clear();
            m_scene.RequestSceneLoad(m_playScenePath, m_playEditJson);
            break;
        }
    }

    // The play session runs on a fresh copy of the unsaved edit state; the
    // edit state itself is kept as JSON and reloaded on Stop.
    void StartPlay()
    {
        m_editorCam.CancelDrag();
        m_scene.SyncDescriptorFromRuntime();
        m_playEditDesc       = m_scene.currentDesc;
        m_playEditJson       = SE::SceneSaver::ToJson(m_playEditDesc);
        m_playScenePath      = m_scene.currentScenePath;
        KeepView();

        SE::ProjectLoadResult loaded = SE::Project::Load();
        for (const std::string& error : loaded.errors)
            SE_LOG_ERROR("%s", error.c_str());
        const SE::ProjectSettings& project = loaded.project;

        SE::ScriptHost host;
        host.input        = &GetInput();
        host.window       = &GetWindow();
        host.scene        = &m_scene;
        host.module       = m_module.get();
        host.moduleName   = m_moduleReloader.Name();
        host.projectName  = project.name;
        host.editor       = true;
        host.published    = false;
        host.hotReload    = true;
        host.inputActions = project.inputActions;
        host.inputSets = project.inputSets;
        host.scenes       = SE::Project::SceneList(project);
        host.ui           = &GetUi();
        host.audio        = &GetAudio();
        host.storagePath  = SE::ScriptSystem::DefaultStoragePath(project.name);
        // Never stop inside a script callback: the request is handled next frame.
        host.requestQuit  = [this]() { m_quitRequested = true; };
        host.setTitle     = [this](const std::string& title) { m_playTitle = title; };
        if (!m_scripts.Start(host, project.autoloads))
        {
            SE_LOG_ERROR("Play mode: could not create the script session");
            return;
        }

        m_undo.Clear(); // entries point into the edit scene, which is replaced
        CancelViewportGestures();
        m_quitRequested = false;
        m_playTitle.clear();
        m_scene.sceneLoadError.clear();
        m_playState = PlayState::Starting;
        m_scene.RequestSceneLoad(m_playScenePath, m_playEditJson);
        UpdateWindowTitle();
        SE_LOG_INFO("Play mode: starting %s", m_playScenePath.c_str());
    }

    void StopPlay()
    {
        if (m_playState != PlayState::Starting && m_playState != PlayState::Playing)
            return;
        if (m_scripts.IsRunning())
            m_scripts.Stop();
        ReleaseGameFocus();
        m_quitRequested = false;
        m_playTitle.clear();
        m_scene.sceneLoadError.clear();
        m_playState = PlayState::Stopping;
        m_scene.RequestSceneLoad(m_playScenePath, m_playEditJson);
        UpdateWindowTitle();
        SE_LOG_INFO("Play mode: stopped");
    }

    // The edit state is back: restore the editor view and compare against
    // the last save (not the reload) for the dirty marker.
    void FinishStop()
    {
        m_playState = PlayState::Edit;
        RestoreView();
        m_selection.Clear();
        m_undo.Clear();
        m_sceneDirty       = m_playEditJson != m_savedSceneJson;
        m_dirtyCheckFrames = 0;
        m_playEditJson.clear();
        m_playEditDesc = {};
        UpdateWindowTitle();
    }

    // Deferred work that must not run inside script callbacks.
    void UpdatePlayTransitions()
    {
        if (std::exchange(m_quitRequested, false))
            StopPlay();
        // A failed fox.scene.load leaves the current scene running.
        if (m_playState == PlayState::Playing && !m_scene.IsLoading() && !m_scene.sceneLoadError.empty())
        {
            SE_LOG_ERROR("Could not load scene %s: %s", m_scene.lastRequestedScenePath.c_str(),
                         m_scene.sceneLoadError.c_str());
            m_scene.sceneLoadError.clear();
        }
        // A failed play load leaves the edit scene in place: go straight back.
        if (m_playState == PlayState::Starting && !m_scene.IsLoading() &&
            !m_scene.sceneLoadError.empty())
        {
            SE_LOG_ERROR("Play mode: scene load failed: %s", m_scene.sceneLoadError.c_str());
            m_scene.sceneLoadError.clear();
            if (m_scripts.IsRunning())
                m_scripts.Stop();
            ReleaseGameFocus();
            m_playState = PlayState::Edit;
            m_playEditJson.clear();
            m_playEditDesc = {};
            UpdateWindowTitle();
        }
    }

    void ReleaseGameFocus()
    {
        m_gameFocused = false;
        GetInput().SetCursorCaptured(false);
    }

    // Clicking the viewport image focuses the game; clicking any other editor
    // window or leaving the app releases it.
    void UpdateGameFocus(bool imageHovered)
    {
        if (m_playState != PlayState::Playing)
            return;
        if (!GetWindow().HasFocus())
        {
            if (m_gameFocused || GetInput().IsCursorCaptured())
                ReleaseGameFocus();
            return;
        }
        const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                             ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                             ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
        if (!clicked)
            return;
        if (imageHovered)
            m_gameFocused = true;
        else if (m_gameFocused)
            ReleaseGameFocus();
    }

    static CameraPose CapturePose(const SE::CameraComponent& cam)
    {
        CameraPose pose;
        pose.eye = cam.eye;
        pose.target = cam.target;
        pose.up = cam.up;
        pose.fovDeg = cam.fovDeg;
        pose.nearZ = cam.nearZ;
        pose.farZ = cam.farZ;
        pose.orthographic = cam.orthographic;
        pose.orthoHeight = cam.orthoHeight;
        return pose;
    }

    static void ApplyPose(const CameraPose& pose, SE::CameraComponent& cam)
    {
        cam.eye = pose.eye;
        cam.target = pose.target;
        cam.up = pose.up;
        cam.fovDeg = pose.fovDeg;
        cam.nearZ = pose.nearZ;
        cam.farZ = pose.farZ;
        cam.orthographic = pose.orthographic;
        cam.orthoHeight = pose.orthoHeight;
    }

    // --- Scene save, open/exit guard + dirty tracking ---

    enum class SceneAction { None, Open, New, Exit };

    bool SaveScene()
    {
        if (IsPlaySession())
            return SavePlayEditState();
        return SaveSceneAs(m_scene.currentScenePath);
    }

    // While playing (or restoring) the runtime is not the edit state; the
    // snapshot taken on Play is.
    bool SavePlayEditState()
    {
        if (!SE::SceneSaver::SaveToFile(m_playScenePath, m_playEditDesc))
            return false;
        m_savedSceneJson   = m_playEditJson;
        m_sceneDirty       = false;
        m_dirtyCheckFrames = 0;
        UpdateWindowTitle();
        return true;
    }

    bool SaveSceneAs(const std::string& path)
    {
        if (!m_scene.HasScene() || m_scene.IsLoading() || IsPlaySession())
            return false;
        m_scene.SyncDescriptorFromRuntime();
        if (!SE::SceneSaver::SaveToFile(path, m_scene.currentDesc))
            return false;
        if (path != m_scene.currentScenePath)
        {
            m_scene.currentScenePath       = path;
            m_scene.lastRequestedScenePath = path;
            m_contentBrowser.RequestRefresh();
            Editor::AddRecentScene(m_recentScenes, path);
        }
        TakeSavedSnapshot();
        return true;
    }

    // Unthrottled dirty check for decisions that discard the scene.
    bool IsSceneDirtyNow()
    {
        if (IsPlaySession())
            return m_playEditJson != m_savedSceneJson;
        if (!m_scene.HasScene() || m_scene.IsLoading())
            return false;
        m_scene.SyncDescriptorFromRuntime();
        return SE::SceneSaver::ToJson(m_scene.currentDesc) != m_savedSceneJson;
    }

    // Opening another scene, reloading, or exiting first asks to save
    // unsaved edits; clean scenes proceed immediately.
    void RequestSceneAction(SceneAction action, const std::string& path = {})
    {
        if (action != SceneAction::Exit && (m_scene.IsLoading() || IsPlaySession()))
            return;
        m_pendingAction = action;
        m_pendingScenePath = path;
        if (IsSceneDirtyNow())
            m_openUnsavedPrompt = true;
        else
            PerformSceneAction();
    }

    // Exit stops a running game first; the save prompt then works on the
    // edit state kept from Play.
    void RequestExit()
    {
        StopPlay();
        RequestSceneAction(SceneAction::Exit);
    }

    void PerformSceneAction()
    {
        const SceneAction action = std::exchange(m_pendingAction, SceneAction::None);
        const bool canLoad = !m_scene.IsLoading() && !IsPlaySession();
        if (action == SceneAction::Open && canLoad)
            m_scene.RequestSceneLoad(m_pendingScenePath);
        if (action == SceneAction::New && canLoad && CreateDefaultScene(m_pendingScenePath))
        {
            m_contentBrowser.RequestRefresh();
            m_scene.RequestSceneLoad(m_pendingScenePath);
        }
        if (action == SceneAction::Exit)
        {
            GetWindow().SetCloseInterception(false);
            GetWindow().RequestClose();
        }
    }

    static std::string FileName(const std::string& path)
    {
        const size_t pos = path.find_last_of("\\/");
        return pos == std::string::npos ? path : path.substr(pos + 1);
    }

    // "<name>" or "<name>.json" typed in a dialog -> Assets/Scenes/<name>.json.
    // False for an empty name or one with path or reserved characters.
    static bool SceneFilePath(const char* text, std::string& path)
    {
        std::string name = text;
        if (name.size() > 5 && name.compare(name.size() - 5, 5, ".json") == 0)
            name.resize(name.size() - 5);
        if (name.empty() || name.find_first_of("\\/:*?\"<>|") != std::string::npos)
            return false;
        path = "Assets/Scenes/" + name + ".json";
        return true;
    }

    // File > New Scene: an empty level with the default camera, sun and
    // procedural sky, written through the saver so it round-trips.
    static bool CreateDefaultScene(const std::string& path)
    {
        SE::SceneDescriptor desc;
        std::string stem = FileName(path);
        if (const size_t dot = stem.rfind('.'); dot != std::string::npos)
            stem.resize(dot);
        desc.name        = stem;
        desc.skyMode     = SE::SceneDescriptor::SkyMode::Procedural;
        desc.camera.name = "Camera";
        desc.sun.name    = "Sun";
        if (!SE::SceneSaver::SaveToFile(path, desc))
        {
            SE_LOG_ERROR("New scene: could not write %s", path.c_str());
            return false;
        }
        SE_LOG_INFO("New scene created: %s", path.c_str());
        return true;
    }

    // Snapshot the serialized scene as the clean state and clear the marker.
    void TakeSavedSnapshot()
    {
        m_scene.SyncDescriptorFromRuntime();
        m_savedSceneJson = SE::SceneSaver::ToJson(m_scene.currentDesc);
        m_sceneDirty       = false;
        m_dirtyCheckFrames = 0;
        UpdateWindowTitle();
    }

    // Serialize-and-compare dirty check, throttled — catches every edit path
    // (details, gizmos, undo/redo) without per-widget change wiring.
    void UpdateDirtyFlag()
    {
        if (++m_dirtyCheckFrames < 30)
            return;
        m_dirtyCheckFrames = 0;
        m_scene.SyncDescriptorFromRuntime();
        const bool dirty = SE::SceneSaver::ToJson(m_scene.currentDesc) != m_savedSceneJson;
        if (dirty != m_sceneDirty)
        {
            m_sceneDirty = dirty;
            UpdateWindowTitle();
        }
    }

    void UpdateWindowTitle()
    {
        m_sceneFileName = FileName(m_scene.currentScenePath);
        std::string title = "FoxEditor - " + m_sceneFileName;
        if (m_sceneDirty)
            title += "*";
        if (IsPlaySession())
            title += " [Playing]";
        SetTitleBase(title);
    }

    void UpdateViewportRT()
    {
        const uint32_t w = (std::max)(1u, static_cast<uint32_t>(m_viewportSize.x));
        const uint32_t h = (std::max)(1u, static_cast<uint32_t>(m_viewportSize.y));
        if (m_viewportRT.IsValid() && m_viewportRT.GetWidth() == w &&
            m_viewportRT.GetHeight() == h)
            return;
        m_viewportRT.Shutdown();
        m_viewportRT.Init(GetRenderer().GetRhi(), w, h, GetRenderer().GetRhi().BackBufferFormat());
    }

    bool CanEditScene() const
    {
        return m_scene.HasScene() && !m_scene.IsLoading() && !IsPlaySession();
    }

    void DrawUI(bool sceneActive)
    {
        ImGuizmo::BeginFrame();
        // Side bars first: the dock space fills the work area they leave.
        DrawMainMenu();
        DrawMainToolbar();
        DrawStatusBar();
        DrawUnsavedChangesModal();
        DrawSaveAsModal();
        DrawNewSceneModal();
        DrawAboutModal();

        ImGuiID dockspaceId = ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
        if (m_firstFrame || m_resetLayout)
        {
            BuildDefaultLayout(dockspaceId, m_resetLayout);
            m_firstFrame  = false;
            m_resetLayout = false;
        }

        DrawViewportPanel(sceneActive);
        HandleHotkeys();
        m_preferences.DrawWindow(m_showPreferences);
        m_projectSettings.DrawWindow(m_showProjectSettings, m_scene, m_viewportRT.GetWidth(),
                                     m_viewportRT.GetHeight());
        Editor::DrawShortcutsWindow(m_showShortcuts);
        if (m_viewOptions.immersive) return;
        const bool playing = IsPlaySession();
        if (m_panels.outliner)
        {
            bool focusRequest = false;
            Editor::DrawOutlinerPanel(m_scene, m_selection, m_undo, SpawnPosition(),
                                      CameraEye(), CameraForward(), m_scriptCatalog, playing,
                                      focusRequest);
            // While playing the scene camera belongs to the game.
            if (focusRequest && !playing)
                FocusSelection();
        }
        if (m_panels.details)
            Editor::DrawDetailsPanel(m_scene, m_selection, m_undo, m_propertyUndo, GetAssets(),
                                     GetRenderer().GetRhi(),
                                     m_scriptCatalog, playing);
        if (m_panels.contentBrowser)
            m_contentBrowser.Draw(m_scene, m_selection, m_undo, GetAssets(),
                                  GetRenderer().GetRhi(), SpawnPosition(), playing);
        if (m_panels.console)
        {
            // A layout saved before the Console existed has no entry for it: dock
            // it with the Content Browser, as the default layout does.
            if (const ImGuiWindow* browser = ImGui::FindWindowByName("Content Browser");
                browser && browser->DockId != 0)
                ImGui::SetNextWindowDockID(browser->DockId, ImGuiCond_FirstUseEver);
            m_console.Draw(m_scripts, m_playState == PlayState::Playing);
        }
    }

    // --- Main menu bar ------------------------------------------------------

    static bool MenuItem(const char* icon, const char* label, const char* shortcut = nullptr,
                         bool enabled = true, bool selected = false)
    {
        return Editor::Widgets::MenuItem(icon, label, shortcut, selected, enabled);
    }

    void DrawMainMenu()
    {
        if (!ImGui::BeginMainMenuBar())
            return;
        DrawFileMenu();
        DrawEditMenu();
        DrawViewMenu();
        DrawWindowMenu();
        DrawToolsMenu();
        DrawHelpMenu();
        ImGui::EndMainMenuBar();
    }

    void DrawFileMenu()
    {
        if (!Editor::Widgets::BeginMenu("File"))
            return;
        const bool canSave = CanEditScene();
        const bool canOpen = !m_scene.IsLoading() && !IsPlaySession();
        if (MenuItem(ICON_MD_ADD, "New Scene...", "Ctrl+N", canOpen))
            BeginNewScene();
        if (Editor::Widgets::BeginMenu("Open Scene", canOpen, ICON_MD_FOLDER_OPEN))
        {
            DrawSceneListItems();
            Editor::Widgets::EndMenu();
        }
        DrawOpenRecentMenu(canOpen);
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_SAVE, "Save Scene", "Ctrl+S", canSave))
            SaveScene();
        if (MenuItem(nullptr, "Save Scene As...", "Ctrl+Shift+S", canSave))
            BeginSaveAs();
        if (MenuItem(ICON_MD_REFRESH, "Reload Scene", nullptr, canSave))
            RequestSceneAction(SceneAction::Open, m_scene.currentScenePath);
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_CLOSE, "Exit", "Alt+F4"))
            RequestExit();
        Editor::Widgets::EndMenu();
    }

    // Scene files of Assets/Scenes as menu items (File > Open Scene and the
    // toolbar's Open popup); a click opens through the unsaved-changes guard.
    void DrawSceneListItems()
    {
        const auto scenes = SE::SceneLoader::ScanSceneDirectory("Assets/Scenes");
        if (scenes.empty())
            ImGui::TextDisabled("No scenes in Assets/Scenes");
        for (const std::string& path : scenes)
        {
            const std::string name = FileName(path);
            if (ImGui::MenuItem(name.c_str(), nullptr, name == m_sceneFileName))
                RequestSceneAction(SceneAction::Open, path);
        }
    }

    void DrawOpenRecentMenu(bool enabled)
    {
        if (!Editor::Widgets::BeginMenu("Open Recent", enabled && !m_recentScenes.empty()))
            return;
        std::string open;
        for (size_t i = 0; i < m_recentScenes.size(); ++i)
        {
            const std::string& path = m_recentScenes[i];
            char label[300];
            snprintf(label, sizeof(label), "%zu  %s##recent%zu", i + 1, FileName(path).c_str(), i);
            if (ImGui::MenuItem(label, nullptr, false, std::filesystem::exists(path)))
                open = path;
            Editor::Widgets::Tooltip(path.c_str());
        }
        Editor::Widgets::MenuSeparator();
        const bool clear = ImGui::MenuItem("Clear Recent Scenes");
        Editor::Widgets::EndMenu();
        if (clear)
            m_recentScenes.clear();
        if (!open.empty())
            RequestSceneAction(SceneAction::Open, open);
    }

    void DrawEditMenu()
    {
        if (!Editor::Widgets::BeginMenu("Edit"))
            return;
        const bool canEdit = CanEditScene();
        const Editor::Selection primary = m_selection.Primary();
        const bool hasSelection = !m_selection.Empty();
        const std::string undoText = m_undo.CanUndo()
            ? std::string("Undo ") + m_undo.UndoLabel() : std::string("Undo");
        const std::string redoText = m_undo.CanRedo()
            ? std::string("Redo ") + m_undo.RedoLabel() : std::string("Redo");
        if (MenuItem(ICON_MD_UNDO, undoText.c_str(), "Ctrl+Z", canEdit && m_undo.CanUndo()))
            m_undo.Undo();
        if (MenuItem(ICON_MD_REDO, redoText.c_str(), "Ctrl+Y", canEdit && m_undo.CanRedo()))
            m_undo.Redo();
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_CONTENT_COPY, "Duplicate", "Ctrl+D", canEdit && hasSelection))
            Editor::DuplicateSelection(m_scene, m_selection, m_undo);
        if (MenuItem(ICON_MD_DELETE, "Delete", "Del", canEdit && hasSelection))
            Editor::DeleteSelection(m_scene, m_selection, m_undo);
        if (MenuItem(nullptr, "Rename", "F2", canEdit && hasSelection))
            Editor::RequestRenameSelection(m_scene, primary);
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_SELECT_ALL, "Select All", "Ctrl+A", canEdit))
            Editor::SelectAll(m_scene, m_selection);
        if (MenuItem(nullptr, "Select All of Same Type", nullptr, canEdit && hasSelection))
            Editor::SelectAllOfKind(m_scene, m_selection, primary.kind);
        if (MenuItem(ICON_MD_DESELECT, "Deselect", "Esc", hasSelection))
            m_selection.Clear();
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_VISIBILITY_OFF, "Hide Selected", "H", canEdit && hasSelection))
            Editor::HideSelection(m_scene, m_selection);
        if (MenuItem(ICON_MD_VISIBILITY, "Unhide All", "Ctrl+H", canEdit))
            Editor::UnhideAll(m_scene);
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_VERTICAL_ALIGN_BOTTOM, "Snap to Floor", "End", canEdit && hasSelection))
            Editor::SnapSelectionToFloor(m_scene, m_selection, m_undo);
        if (MenuItem(nullptr, "Bring to View", "Ctrl+B", canEdit && hasSelection))
            Editor::BringSelectionToView(m_scene, m_selection, m_undo, SpawnPosition());
        if (MenuItem(nullptr, "Align with View", "Ctrl+Shift+B", canEdit && hasSelection))
            Editor::AlignSelectionWithView(m_scene, primary, m_undo, CameraEye(), CameraForward());
        if (MenuItem(ICON_MD_CENTER_FOCUS_STRONG, "Focus Selection", "F", canEdit && hasSelection))
            FocusSelection();
        Editor::Widgets::MenuSeparator();
        if (MenuItem(IsPlaySession() ? ICON_MD_STOP : ICON_MD_PLAY_ARROW,
                     IsPlaySession() ? "Stop" : "Play", "F5", CanTogglePlay()))
            m_togglePlayRequested = true;
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_TUNE, "Project Settings..."))
            m_showProjectSettings = true;
        if (MenuItem(ICON_MD_SETTINGS, "Editor Preferences..."))
            m_showPreferences = true;
        Editor::Widgets::EndMenu();
    }

    void DrawViewMenu()
    {
        if (!Editor::Widgets::BeginMenu("View"))
            return;
        Editor::DrawShowFlagMenuItems(m_viewOptions, m_scene);
        Editor::Widgets::EndMenu();
    }

    void DrawWindowMenu()
    {
        if (!Editor::Widgets::BeginMenu("Window"))
            return;
        ImGui::MenuItem("Outliner", nullptr, &m_panels.outliner);
        ImGui::MenuItem("Details", nullptr, &m_panels.details);
        ImGui::MenuItem("Content Browser", nullptr, &m_panels.contentBrowser);
        ImGui::MenuItem("Console", nullptr, &m_panels.console);
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_KEYBOARD, "Keyboard Shortcuts", nullptr, true, m_showShortcuts))
            m_showShortcuts = !m_showShortcuts;
        if (MenuItem(ICON_MD_DASHBOARD, "Reset Layout"))
        {
            m_panels = {};
            m_resetLayout = true;
        }
        Editor::Widgets::EndMenu();
    }

    void DrawToolsMenu()
    {
        if (!Editor::Widgets::BeginMenu("Tools"))
            return;
        const bool hasScene = m_scene.HasScene() && !m_scene.IsLoading();
        if (ImGui::MenuItem("Fire All Single Emitters", nullptr, false, hasScene))
        {
            for (auto& emitter : m_scene.particleSystems)
                if (emitter->config.emitMode == 1)
                    emitter->Burst(8);
        }
        if (ImGui::MenuItem("Rescan Particle Presets", nullptr, false, hasScene))
            m_scene.RefreshParticlePresets();
        if (MenuItem(ICON_MD_CACHED, "Recapture Reflection Probes", nullptr,
                     hasScene && !m_scene.ReflectionProbeDescs().empty()))
            m_scene.RecaptureReflectionProbes();
        ImGui::Separator();
        if (MenuItem(ICON_MD_BUILD, "Build and Reload C++", "Ctrl+Alt+F11", CanBuildModule()))
            m_buildModuleRequested = true;
        Editor::Widgets::EndMenu();
    }

    void DrawHelpMenu()
    {
        if (!Editor::Widgets::BeginMenu("Help"))
            return;
        if (MenuItem(ICON_MD_KEYBOARD, "Keyboard Shortcuts", nullptr, true, m_showShortcuts))
            m_showShortcuts = !m_showShortcuts;
        Editor::Widgets::MenuSeparator();
        if (MenuItem(ICON_MD_INFO_OUTLINE, "About FoxEditor"))
            m_openAbout = true;
        Editor::Widgets::EndMenu();
    }

    // --- Main toolbar and status bar ---------------------------------------

    void DrawMainToolbar()
    {
        const float buttonSize = ImGui::GetFrameHeight() + 4.0f;
        const float padding = 4.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 8.0f, padding });
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(24, 24, 24, 255));
        const bool open = ImGui::BeginViewportSideBar("##FoxMainToolbar", ImGui::GetMainViewport(),
            ImGuiDir_Up, buttonSize + padding * 2.0f,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
            ImGuiWindowFlags_NoSavedSettings);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        if (open)
            DrawMainToolbarButtons(buttonSize);
        ImGui::End();
    }

    void DrawMainToolbarButtons(float size)
    {
        using Editor::Widgets::IconButton;
        using Editor::Widgets::ToolbarSeparator;
        const bool canEdit = CanEditScene();
        const bool canOpen = !m_scene.IsLoading() && !IsPlaySession();

        ImGui::BeginDisabled(!canEdit);
        if (IconButton("save", ICON_MD_SAVE, m_sceneDirty ? "Save scene (Ctrl+S)\nUnsaved changes"
                                                          : "Save scene (Ctrl+S)", false, size))
            SaveScene();
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 2.0f);
        ImGui::BeginDisabled(!canOpen);
        if (IconButton("open", ICON_MD_FOLDER_OPEN, "Open scene", false, size))
            ImGui::OpenPopup("##openScenePopup");
        ImGui::EndDisabled();
        if (Editor::Widgets::BeginPopup("##openScenePopup"))
        {
            DrawSceneListItems();
            Editor::Widgets::EndPopup();
        }

        ToolbarSeparator();
        char tooltip[160];
        snprintf(tooltip, sizeof(tooltip), "Undo %s (Ctrl+Z)", m_undo.UndoLabel());
        ImGui::BeginDisabled(!canEdit || !m_undo.CanUndo());
        if (IconButton("undo", ICON_MD_UNDO, tooltip, false, size))
            m_undo.Undo();
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 2.0f);
        snprintf(tooltip, sizeof(tooltip), "Redo %s (Ctrl+Y)", m_undo.RedoLabel());
        ImGui::BeginDisabled(!canEdit || !m_undo.CanRedo());
        if (IconButton("redo", ICON_MD_REDO, tooltip, false, size))
            m_undo.Redo();
        ImGui::EndDisabled();

        ToolbarSeparator();
        struct Tool { const char* id; const char* icon; const char* tooltip; Editor::GizmoOp op; };
        static constexpr Tool tools[] = {
            { "select", ICON_MD_NEAR_ME, "Select (Q)", Editor::GizmoOp::None },
            { "move", ICON_MD_OPEN_WITH, "Move (W)", Editor::GizmoOp::Translate },
            { "rotate", ICON_MD_ROTATE_3D, "Rotate (E)", Editor::GizmoOp::Rotate },
            { "scale", ICON_MD_ZOOM_OUT_MAP, "Scale (R)", Editor::GizmoOp::Scale },
        };
        ImGui::BeginDisabled(IsPlaySession());
        for (const Tool& tool : tools)
        {
            if (IconButton(tool.id, tool.icon, tool.tooltip, m_gizmoOp == tool.op, size))
                m_gizmoOp = tool.op;
            ImGui::SameLine(0.0f, 2.0f);
        }
        ImGui::EndDisabled();

        ToolbarSeparator();
        DrawPlayButton(size);

        ImGui::SameLine();
        const float settingsX = ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x -
                                2.0f * size - 2.0f;
        ImGui::SetCursorPosX((std::max)(ImGui::GetCursorPosX(), settingsX));
        if (IconButton("projectSettings", ICON_MD_TUNE,
                       m_projectSettings.IsDirty() ? "Project Settings\nUnsaved changes"
                                                   : "Project Settings",
                       m_showProjectSettings, size))
            m_showProjectSettings = !m_showProjectSettings;
        ImGui::SameLine(0.0f, 2.0f);
        if (IconButton("preferences", ICON_MD_SETTINGS, "Editor Preferences", m_showPreferences, size))
            m_showPreferences = !m_showPreferences;
    }

    // Prominent Play/Stop (green/red) plus, while playing, the script error
    // badge and the title the game set.
    void DrawPlayButton(float height)
    {
        const bool playing = IsPlaySession();
        const ImVec4 tint = playing ? ImVec4(0.72f, 0.20f, 0.20f, 1.0f)
                                    : ImVec4(0.16f, 0.52f, 0.22f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, tint);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ImVec4(tint.x * 1.25f, tint.y * 1.25f, tint.z * 1.25f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ImVec4(tint.x * 0.85f, tint.y * 0.85f, tint.z * 0.85f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_WHITE);
        ImGui::BeginDisabled(!CanTogglePlay());
        if (ImGui::Button(playing ? ICON_MD_STOP "  Stop" : ICON_MD_PLAY_ARROW "  Play",
                          ImVec2(0.0f, height)))
            m_togglePlayRequested = true;
        ImGui::EndDisabled();
        ImGui::PopStyleColor(4);
        Editor::Widgets::Tooltip(playing
            ? "Stop (F5) and restore the edited scene\nShift+F1 releases game focus"
            : "Play (F5) the current edit state with the project's scripts");
        if (!playing)
            return;
        ImGui::SameLine();
        const uint32_t errors = m_scripts.IsRunning() ? m_scripts.ErrorCount() : 0;
        ImGui::AlignTextToFramePadding();
        if (errors > 0)
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), ICON_MD_ERROR " %u", errors);
        else
            ImGui::TextDisabled(ICON_MD_ERROR " 0");
        Editor::Widgets::Tooltip("Script errors this session (details in the Console)");
        if (!m_playTitle.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", m_playTitle.c_str());
        }
    }

    static const char* LoadPhaseText(SE::LevelLoadState state)
    {
        switch (state)
        {
        case SE::LevelLoadState::Preparing: return "PREPARING LEVEL DEPENDENCIES";
        case SE::LevelLoadState::Uploading: return "UPLOADING LEVEL RESOURCES";
        case SE::LevelLoadState::Complete:  return "READY";
        case SE::LevelLoadState::Failed:    return "LOAD FAILED";
        case SE::LevelLoadState::Cancelled: return "LOAD CANCELLED";
        default:                            return "READING LEVEL DATA";
        }
    }

    void DrawStatusBar()
    {
        Editor::StatusBarInfo info;
        info.sceneFile = m_sceneFileName.c_str();
        info.dirty     = m_sceneDirty;
        switch (m_playState)
        {
        case PlayState::Starting:
            info.playState = ICON_MD_PLAY_ARROW " Starting...";
            info.playColor = IM_COL32(240, 205, 80, 255);
            break;
        case PlayState::Playing:
            info.playState = ICON_MD_PLAY_ARROW " Playing";
            info.playColor = IM_COL32(110, 215, 110, 255);
            break;
        case PlayState::Stopping:
            info.playState = ICON_MD_STOP " Stopping...";
            info.playColor = IM_COL32(240, 205, 80, 255);
            break;
        default:
            info.playState = ICON_MD_TRANSFORM " Editing";
            break;
        }
        info.console   = &m_console;
        info.adapterLuid = GetRenderer().GetRhi().AdapterLuid();
        info.loading   = m_scene.IsLoading();
        if (info.loading)
        {
            const SE::LevelLoadStatus status = m_scene.GetLoadStatus();
            info.loadPhase    = LoadPhaseText(status.state);
            info.loadProgress = status.progress;
        }
        info.fps        = ImGui::GetIO().Framerate;
        info.frameMs    = GetClock().GetDeltaTime() * 1000.0f;
        info.gpuFrameMs = m_scene.GetGpuFrameMs();
        m_statusBar.Draw(info);
    }

    // --- Modal dialogs -------------------------------------------------------

    void DrawUnsavedChangesModal()
    {
        constexpr const char* k_popup = "Unsaved Changes";
        if (std::exchange(m_openUnsavedPrompt, false))
        {
            m_saveError = false;
            ImGui::OpenPopup(k_popup);
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                                ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(k_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        ImGui::Text("Save changes to %s before %s?",
                    FileName(m_scene.currentScenePath).c_str(),
                    m_pendingAction == SceneAction::Exit ? "exiting" : "closing it");
        if (m_saveError)
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Save failed; see log.");
        ImGui::Spacing();
        bool proceed = false;
        if (ImGui::Button("Save", ImVec2(110.0f, 0.0f)))
        {
            m_saveError = !SaveScene();
            proceed = !m_saveError;
        }
        ImGui::SameLine();
        if (ImGui::Button("Don't Save", ImVec2(110.0f, 0.0f)))
            proceed = true;
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f)) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            m_pendingAction = SceneAction::None;
            ImGui::CloseCurrentPopup();
        }
        if (proceed)
        {
            ImGui::CloseCurrentPopup();
            PerformSceneAction();
        }
        ImGui::EndPopup();
    }

    void BeginSaveAs()
    {
        std::string stem = FileName(m_scene.currentScenePath);
        if (const size_t dot = stem.rfind('.'); dot != std::string::npos)
            stem.resize(dot);
        std::snprintf(m_saveAsName, sizeof(m_saveAsName), "%s", stem.c_str());
        m_saveError = false;
        m_openSaveAs = true;
    }

    // Save As writes <name>.json into Assets/Scenes and switches the editor
    // to the new file.
    void DrawSaveAsModal()
    {
        constexpr const char* k_popup = "Save Scene As";
        if (std::exchange(m_openSaveAs, false))
            ImGui::OpenPopup(k_popup);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                                ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(k_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(320.0f);
        const bool entered = ImGui::InputText("##name", m_saveAsName, sizeof(m_saveAsName),
                                              ImGuiInputTextFlags_EnterReturnsTrue |
                                              ImGuiInputTextFlags_AutoSelectAll);
        std::string path;
        const bool valid = SceneFilePath(m_saveAsName, path);
        if (!valid)
            ImGui::TextDisabled("Enter a file name");
        else
            ImGui::TextDisabled("%s", path.c_str());
        if (valid && std::filesystem::exists(path))
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Overwrites the existing file.");
        if (m_saveError)
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Save failed; see log.");

        ImGui::BeginDisabled(!valid);
        const bool save = ImGui::Button("Save", ImVec2(110.0f, 0.0f)) || (entered && valid);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f)) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        if (save)
        {
            m_saveError = !SaveSceneAs(path);
            if (!m_saveError)
                ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void BeginNewScene()
    {
        if (m_scene.IsLoading() || IsPlaySession())
            return;
        std::snprintf(m_newSceneName, sizeof(m_newSceneName), "%s", "NewScene");
        m_openNewScene = true;
    }

    // New Scene creates Assets/Scenes/<name>.json (never overwriting) and
    // opens it once the current scene's unsaved changes are resolved.
    void DrawNewSceneModal()
    {
        constexpr const char* k_popup = "New Scene";
        if (std::exchange(m_openNewScene, false))
            ImGui::OpenPopup(k_popup);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                                ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(k_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(320.0f);
        const bool entered = ImGui::InputText("##name", m_newSceneName, sizeof(m_newSceneName),
                                              ImGuiInputTextFlags_EnterReturnsTrue |
                                              ImGuiInputTextFlags_AutoSelectAll);
        std::string path;
        bool valid = SceneFilePath(m_newSceneName, path);
        if (!valid)
            ImGui::TextDisabled("Enter a file name");
        else if (std::filesystem::exists(path))
        {
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s already exists.", path.c_str());
            valid = false;
        }
        else
            ImGui::TextDisabled("%s  (camera, sun and procedural sky)", path.c_str());

        ImGui::BeginDisabled(!valid);
        const bool create = ImGui::Button("Create", ImVec2(110.0f, 0.0f)) || (entered && valid);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f)) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        if (create)
        {
            ImGui::CloseCurrentPopup();
            RequestSceneAction(SceneAction::New, path);
        }
        ImGui::EndPopup();
    }

    void DrawAboutModal()
    {
        constexpr const char* k_popup = "About FoxEditor";
        if (std::exchange(m_openAbout, false))
            ImGui::OpenPopup(k_popup);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                                ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(k_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        ImGui::TextUnformatted("FoxEditor");
        ImGui::TextDisabled("Level editor of FoxEngine (Vulkan forward PBR renderer, Lua scripting)");
        ImGui::Separator();
        ImGui::Text("Project: %s", std::filesystem::current_path().string().c_str());
        if (m_mcp)
            ImGui::Text("MCP server: http://127.0.0.1:%u/mcp", static_cast<unsigned>(m_mcpPort));
        else
            ImGui::TextDisabled("MCP server: off");
        ImGui::Text("Dear ImGui %s", ImGui::GetVersion());
        ImGui::TextUnformatted("Fonts: Roboto, Material Icons (Google, Apache 2.0)");
        ImGui::Spacing();
        if (ImGui::Button("Close", ImVec2(110.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // --- Hotkeys -------------------------------------------------------------

    // UE bindings. Nothing fires while typing, in a popup or menu, while the
    // camera navigates or during a gizmo or marquee drag.
    bool CanBuildModule() const { return !m_moduleReloader.Name().empty() && !m_moduleReloader.IsBuilding(); }

    bool CanUseEditorShortcuts()
    {
        return m_scene.HasScene() && !m_scene.IsLoading() &&
            !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            !m_editorCam.IsNavigating() && !GetInput().IsKeyDown(SE::Key::MouseRight) &&
            !Editor::IsGizmoDragging() && !m_marqueeActive;
    }

    void HandleHotkeys()
    {
        // F5, Shift+F1 and Ctrl+Alt+F11 work even while the game has focus.
        HandlePlayKeys();
        if (m_gameFocused) return;
        if (!CanUseEditorShortcuts()) return;
        const ImGuiIO& io = ImGui::GetIO();
        auto& input = GetInput();
        if (IsPlaySession())
        {
            // Editing is off while playing; only view toggles remain.
            if (m_viewportHovered && !io.KeyCtrl && !io.KeyAlt &&
                input.IsKeyPressed(SE::Key::F11))
                m_viewOptions.immersive = !m_viewOptions.immersive;
            return;
        }
        if (io.KeyCtrl)
        {
            HandleControlKeys(input);
            return;
        }
        if (io.KeyAlt)
        {
            if (m_viewportHovered) HandleViewModeKeys(input, io.KeyShift);
            return;
        }
        HandleEditKeys(input);
        if (m_viewportHovered) HandleViewportKeys(input);
    }

    void HandlePlayKeys()
    {
        const ImGuiIO& io = ImGui::GetIO();
        auto& input = GetInput();
        if (io.KeyShift && input.IsKeyPressed(SE::Key::F1))
            ReleaseGameFocus();
        // Outside the game, F5 must not fire while typing or in a modal prompt.
        const bool editorBusy = io.WantTextInput ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        if (input.IsKeyPressed(SE::Key::F5) && (m_gameFocused || !editorBusy))
            m_togglePlayRequested = true;
        if (io.KeyCtrl && io.KeyAlt && input.IsKeyPressed(SE::Key::F11) && (m_gameFocused || !editorBusy) && CanBuildModule())
            m_buildModuleRequested = true;
    }

    void HandleControlKeys(SE::InputManager& input)
    {
        const bool shift = ImGui::GetIO().KeyShift;
        if (input.IsKeyPressed('Z')) shift ? m_undo.Redo() : m_undo.Undo();
        if (input.IsKeyPressed('Y')) m_undo.Redo();
        if (input.IsKeyPressed('S')) shift ? BeginSaveAs() : (void)SaveScene();
        if (input.IsKeyPressed('N')) BeginNewScene();
        if (input.IsKeyPressed('D')) Editor::DuplicateSelection(m_scene, m_selection, m_undo);
        if (input.IsKeyPressed('A')) Editor::SelectAll(m_scene, m_selection);
        if (input.IsKeyPressed('H')) Editor::UnhideAll(m_scene);
        if (input.IsKeyPressed('B'))
        {
            if (shift)
                Editor::AlignSelectionWithView(m_scene, m_selection.Primary(), m_undo,
                                               CameraEye(), CameraForward());
            else
                Editor::BringSelectionToView(m_scene, m_selection, m_undo, SpawnPosition());
        }
        // Ctrl+R, not R: plain R is the scale tool.
        if (m_viewportHovered && input.IsKeyPressed('R'))
            m_viewOptions.realtime = !m_viewOptions.realtime;
    }

    void HandleEditKeys(SE::InputManager& input)
    {
        if (input.IsKeyPressed(SE::Key::Delete)) Editor::DeleteSelection(m_scene, m_selection, m_undo);
        if (input.IsKeyPressed(SE::Key::F2)) Editor::RequestRenameSelection(m_scene, m_selection.Primary());
        if (input.IsKeyPressed(SE::Key::Escape)) m_selection.Clear();
        if (input.IsKeyPressed('H')) Editor::HideSelection(m_scene, m_selection);
        if (input.IsKeyPressed(SE::Key::End)) Editor::SnapSelectionToFloor(m_scene, m_selection, m_undo);
        if (input.IsKeyPressed('F')) FocusSelection();
    }

    void HandleViewportKeys(SE::InputManager& input)
    {
        if (input.IsKeyPressed('Q')) m_gizmoOp = Editor::GizmoOp::None;
        if (input.IsKeyPressed('W')) m_gizmoOp = Editor::GizmoOp::Translate;
        if (input.IsKeyPressed('E')) m_gizmoOp = Editor::GizmoOp::Rotate;
        if (input.IsKeyPressed('R')) m_gizmoOp = Editor::GizmoOp::Scale;
        if (input.IsKeyPressed(SE::Key::Space))
            m_gizmoOp = static_cast<Editor::GizmoOp>(static_cast<int>(m_gizmoOp) % 3 + 1);
        if (input.IsKeyPressed('G')) m_viewOptions.gameView = !m_viewOptions.gameView;
        if (input.IsKeyPressed(SE::Key::F11)) m_viewOptions.immersive = !m_viewOptions.immersive;
    }

    // Unreal view shortcuts. Shift chooses the opposite orthographic side.
    void HandleViewModeKeys(SE::InputManager& input, bool opposite)
    {
        if (!m_scene.HasScene() || !m_scene.camera)
            return;
        using VM = Editor::EditorCamera::ViewMode;
        auto set = [this](VM mode) { m_editorCam.SetViewMode(mode, *m_scene.camera); };

        if (input.IsKeyPressed('G')) set(VM::Perspective);
        if (input.IsKeyPressed('J')) set(opposite ? VM::Bottom : VM::Top);
        if (input.IsKeyPressed('H')) set(opposite ? VM::Back : VM::Front);
        if (input.IsKeyPressed('K')) set(opposite ? VM::Right : VM::Left);
    }

    // New entities spawn a few metres in front of the editor camera.
    DirectX::XMFLOAT3 SpawnPosition() const
    {
        using namespace DirectX;
        if (!m_scene.HasScene() || !m_scene.camera)
            return { 0.0f, 0.0f, 0.0f };
        const auto& cam = *m_scene.camera;
        const XMVECTOR eye = XMLoadFloat3(&cam.eye);
        const XMVECTOR dir = XMVector3Normalize(
            XMVectorSubtract(XMLoadFloat3(&cam.target), eye));
        XMFLOAT3 out;
        XMStoreFloat3(&out, XMVectorAdd(eye, XMVectorScale(dir, 8.0f)));
        return out;
    }

    DirectX::XMFLOAT3 CameraEye() const
    {
        if (!m_scene.HasScene() || !m_scene.camera)
            return { 0.0f, 0.0f, 0.0f };
        return m_scene.camera->eye;
    }

    DirectX::XMFLOAT3 CameraForward() const
    {
        using namespace DirectX;
        if (!m_scene.HasScene() || !m_scene.camera)
            return { 0.0f, 0.0f, 1.0f };
        const auto& cam = *m_scene.camera;
        const XMVECTOR delta = XMVectorSubtract(XMLoadFloat3(&cam.target), XMLoadFloat3(&cam.eye));
        if (XMVectorGetX(XMVector3LengthSq(delta)) < 1e-12f)
            return { 0.0f, 0.0f, 1.0f };
        XMFLOAT3 out;
        XMStoreFloat3(&out, XMVector3Normalize(delta));
        return out;
    }

    // Frames the union bounds of every selected entity.
    void FocusSelection()
    {
        DirectX::XMFLOAT3 center;
        float radius;
        if (!m_scene.camera || !Editor::GetSelectionBounds(m_scene, m_selection, center, radius))
            return;
        m_editorCam.FocusOn(center, radius, *m_scene.camera,
            m_viewportSize.x / (std::max)(m_viewportSize.y, 1.0f));
        m_scene.ResetTemporalHistory();
    }

    void BuildDefaultLayout(ImGuiID dockspaceId, bool force)
    {
        std::error_code ec;
        const bool hasIni = std::filesystem::exists("editor.ini", ec);
        if (hasIni && !force)
            return;

        ImGui::DockBuilderRemoveNode(dockspaceId);
        ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(dockspaceId, ImGui::GetMainViewport()->WorkSize);

        ImGuiID dockCenter = dockspaceId;
        ImGuiID dockRight;
        ImGui::DockBuilderSplitNode(dockCenter, ImGuiDir_Right, 0.22f, &dockRight, &dockCenter);
        ImGuiID dockBottom;
        ImGui::DockBuilderSplitNode(dockCenter, ImGuiDir_Down, 0.28f, &dockBottom, &dockCenter);
        ImGuiID dockRightTop, dockRightBottom;
        ImGui::DockBuilderSplitNode(dockRight, ImGuiDir_Up, 0.30f, &dockRightTop, &dockRightBottom);

        ImGui::DockBuilderDockWindow("Viewport", dockCenter);

        ImGui::DockBuilderDockWindow("Outliner", dockRightTop);

        ImGui::DockBuilderDockWindow("Details", dockRightBottom);
        ImGui::DockBuilderDockWindow("Content Browser", dockBottom);
        ImGui::DockBuilderDockWindow("Console", dockBottom);
        ImGui::DockBuilderFinish(dockspaceId);
    }

    // --- Viewport ------------------------------------------------------------

    void DrawViewportPanel(bool sceneActive)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGuiWindowFlags flags = ImGuiWindowFlags_MenuBar;
        if (m_viewOptions.immersive)
        {
            const ImGuiViewport* viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(viewport->WorkPos);
            ImGui::SetNextWindowSize(viewport->WorkSize);
            flags |= ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoSavedSettings;
        }
        const char* title = m_viewOptions.immersive ? "Immersive Viewport" : "Viewport";
        const bool open = ImGui::Begin(title, nullptr, flags);
        ImGui::PopStyleVar();
        if (!open)
        {
            m_viewportHovered = false;
            ImGui::End();
            return;
        }
        if (sceneActive || m_playState == PlayState::Playing) // stays, so the view keeps its size
        {
            Editor::PlayControls play;
            play.playing    = IsPlaySession();
            play.canToggle  = CanTogglePlay();
            play.errorCount = m_scripts.IsRunning() ? m_scripts.ErrorCount() : 0;
            play.title      = m_playTitle.empty() ? nullptr : m_playTitle.c_str();
            Editor::DrawViewportToolbar(m_editorCam, *m_scene.camera, m_gizmoOp,
                                         m_gizmoSettings, m_viewOptions, m_scene.pipeline,
                                         m_scene, play);
            if (play.toggleRequested)
                m_togglePlayRequested = true;
        }
        m_viewportHovered = false;
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        m_viewportSize = ImVec2((std::max)(avail.x, 1.0f), (std::max)(avail.y, 1.0f));

        // A failed restore after Stop keeps the stopped play scene loaded;
        // show the error and Retry instead of that image.
        const bool restoreFailed = m_playState == PlayState::Stopping &&
            !m_scene.sceneLoadError.empty();
        const bool imageShown = sceneActive || (m_playState == PlayState::Playing && m_playLoadingScreen);
        if (imageShown && m_viewportRT.IsValid() && !restoreFailed) DrawViewportImage(avail);
        else DrawViewportLoadingOverlay();

        ImGui::End();
    }

    void DrawViewportImage(ImVec2 size)
    {
        ImGui::Image(GetRenderer().GetRhi().ImGuiTexture(m_viewportRT.GetTexture()), size);
        const ImVec2 imageMin = ImGui::GetItemRectMin();
        const ImVec2 imageMax = ImGui::GetItemRectMax();
        m_imageMin = imageMin;
        m_imageMax = imageMax;
        const bool imageHovered = ImGui::IsItemHovered();
        const float frameMs = 1000.0f / (std::max)(ImGui::GetIO().Framerate, 0.001f);
        if (IsPlaySession())
        {
            // The game owns the view: no editor overlays, picking or navigation.
            CancelViewportGestures();
            UpdateGameFocus(imageHovered);
            DrawPlayOverlay(imageMin, imageMax);
            if (m_viewOptions.showStats)
                Editor::DrawStatsOverlay(m_scene, GetAssets(), &m_scripts.UiStats(), frameMs,
                                         m_viewportRT.GetWidth(), m_viewportRT.GetHeight(), imageMin, imageMax);
            return;
        }
        AcceptAssetDrop(imageMin, imageMax);
        m_viewportHovered = imageHovered;
        const bool helpers = !m_viewOptions.gameView;
        if (helpers && m_viewOptions.show.grid)
            Editor::DrawOrthographicGrid(*m_scene.camera, imageMin, imageMax);
        DrawViewportOverlays(imageMin, imageMax);
        if (helpers && m_viewOptions.showAxes)
            Editor::DrawOrientationAxes(*m_scene.camera, imageMin, imageMax);
        if (!m_viewOptions.realtime)
            Editor::DrawRealtimeOffBadge(imageMin, imageMax);
        if (m_viewOptions.showStats)
            Editor::DrawStatsOverlay(m_scene, GetAssets(), nullptr, frameMs, m_viewportRT.GetWidth(),
                                     m_viewportRT.GetHeight(), imageMin, imageMax);
    }

    // Content Browser tiles dropped on the viewport are placed at the surface
    // under the mouse, or in front of the camera when the ray hits nothing.
    void AcceptAssetDrop(ImVec2 imageMin, ImVec2 imageMax)
    {
        if (!ImGui::BeginDragDropTarget())
            return;
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(Editor::k_assetPayload))
        {
            const char* data = static_cast<const char*>(payload->Data);
            if (payload->DataSize > 1 && data[payload->DataSize - 1] == '\0')
            {
                DirectX::XMFLOAT3 position;
                if (!Editor::RaycastViewport(m_scene, imageMin, imageMax, ImGui::GetMousePos(), position))
                    position = SpawnPosition();
                m_contentBrowser.PlaceAsset(data, position, m_scene, m_selection, m_undo, GetAssets(),
                                            GetRenderer().GetRhi());
            }
        }
        ImGui::EndDragDropTarget();
    }

    // Focus frame around the game view.
    void DrawPlayOverlay(ImVec2 imageMin, ImVec2 imageMax)
    {
        if (m_playState == PlayState::Playing && m_gameFocused)
            ImGui::GetWindowDrawList()->AddRect(imageMin, imageMax, IM_COL32(90, 170, 255, 200), 0.0f, 0, 2.0f);
    }

    // Icons, gizmo, click picking and marquee selection on the viewport image.
    void DrawViewportOverlays(ImVec2 imageMin, ImVec2 imageMax)
    {
        const ImGuiIO& io = ImGui::GetIO();
        const bool navigating = m_editorCam.IsNavigating() || GetInput().IsKeyDown(SE::Key::MouseRight);
        Editor::ViewportIconHit icons;
        bool gizmoBusy = false;
        if (!m_viewOptions.gameView)
        {
            // Icons first so the gizmo draws over them.
            icons = Editor::DrawViewportIcons(m_scene, m_selection, m_viewOptions.show,
                                              imageMin, imageMax);
            if (!navigating)
                gizmoBusy = Editor::DrawGizmo(m_scene, m_selection, m_undo, m_gizmoOp,
                                              m_gizmoSettings, imageMin, imageMax);
        }
        bool iconClicked = false;
        if (!navigating && !gizmoBusy && m_viewportHovered && !io.KeyAlt &&
            icons.hovered.kind != Editor::Selection::Kind::None &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            ApplyClickSelection(icons.hovered);
            iconClicked = true;
        }
        HandleViewportSelection(imageMin, imageMax, gizmoBusy || iconClicked);
        m_viewportHovered = m_viewportHovered && !gizmoBusy && !iconClicked;
    }

    // UE click modifiers: Ctrl toggles, Shift adds, a plain click replaces;
    // a plain click on nothing clears.
    void ApplyClickSelection(const Editor::Selection& hit)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (hit.kind == Editor::Selection::Kind::None)
        {
            if (!io.KeyCtrl && !io.KeyShift)
                m_selection.Clear();
            return;
        }
        if (io.KeyCtrl)
            m_selection.Toggle(hit);
        else if (io.KeyShift)
            m_selection.Add(hit);
        else
            m_selection.Set(hit);
    }

    void CancelViewportGestures()
    {
        m_pendingPick   = false;
        m_marqueeArmed  = false;
        m_marqueeActive = false;
    }

    // Click picks on release (LMB navigation must not change the selection).
    // A LMB drag in orthographic views, or Ctrl+Alt+LMB drag in perspective,
    // draws a marquee instead.
    void HandleViewportSelection(ImVec2 imageMin, ImVec2 imageMax, bool blocked)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            const bool start = m_viewportHovered && !blocked;
            const bool marqueeChord = m_scene.camera->orthographic ? !io.KeyAlt
                                                                   : io.KeyCtrl && io.KeyAlt;
            m_pendingPick   = start && !io.KeyAlt;
            m_marqueeArmed  = start && marqueeChord;
            m_marqueeActive = false;
            m_marqueeStart  = io.MousePos;
        }
        if (blocked || IsPickingGestureCancelled())
            m_pendingPick = false;
        if (ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle))
            m_marqueeArmed = m_marqueeActive = false;
        if (m_marqueeArmed && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            m_marqueeActive = true;
        if (m_marqueeActive)
            DrawMarquee(imageMin, imageMax);
        if (!ImGui::IsMouseReleased(ImGuiMouseButton_Left)) return;
        if (m_marqueeActive)
            ApplyMarquee(imageMin, imageMax);
        else if (m_pendingPick && m_viewportHovered)
            ApplyClickSelection(Editor::PickScene(m_scene, imageMin, imageMax, ImGui::GetMousePos()));
        CancelViewportGestures();
    }

    bool IsPickingGestureCancelled() const
    {
        return ImGui::GetIO().KeyAlt || ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
            ImGui::IsMouseDragging(ImGuiMouseButton_Left);
    }

    void MarqueeRect(ImVec2 imageMin, ImVec2 imageMax, ImVec2& outMin, ImVec2& outMax) const
    {
        const ImVec2 mouse = ImGui::GetMousePos();
        auto clampX = [&](float x) { return std::clamp(x, imageMin.x, imageMax.x); };
        auto clampY = [&](float y) { return std::clamp(y, imageMin.y, imageMax.y); };
        outMin = { clampX((std::min)(m_marqueeStart.x, mouse.x)), clampY((std::min)(m_marqueeStart.y, mouse.y)) };
        outMax = { clampX((std::max)(m_marqueeStart.x, mouse.x)), clampY((std::max)(m_marqueeStart.y, mouse.y)) };
    }

    void DrawMarquee(ImVec2 imageMin, ImVec2 imageMax) const
    {
        ImVec2 rectMin, rectMax;
        MarqueeRect(imageMin, imageMax, rectMin, rectMax);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(rectMin, rectMax, IM_COL32(38, 128, 235, 45));
        dl->AddRect(rectMin, rectMax, IM_COL32(120, 180, 255, 230), 0.0f, 0, 1.0f);
    }

    // Replaces the selection, adds to it with Shift, or (orthographic, where
    // Ctrl is not part of the chord) removes from it with Ctrl.
    void ApplyMarquee(ImVec2 imageMin, ImVec2 imageMax)
    {
        const ImGuiIO& io = ImGui::GetIO();
        ImVec2 rectMin, rectMax;
        MarqueeRect(imageMin, imageMax, rectMin, rectMax);
        const std::vector<Editor::Selection> hits =
            Editor::PickSceneRect(m_scene, imageMin, imageMax, rectMin, rectMax);
        if (m_scene.camera->orthographic && io.KeyCtrl)
        {
            for (const Editor::Selection& hit : hits)
                m_selection.Remove(hit);
            return;
        }
        if (!io.KeyShift)
            m_selection.Clear();
        for (const Editor::Selection& hit : hits)
            m_selection.Add(hit);
    }

    void DrawViewportLoadingOverlay()
    {
        const SE::LevelLoadStatus status = m_scene.GetLoadStatus();
        const ImVec2 region = ImGui::GetContentRegionAvail();
        ImGui::SetCursorPos(ImVec2(region.x * 0.5f - 120.0f, region.y * 0.5f - 20.0f));
        ImGui::BeginGroup();
        if (m_scene.sceneLoadError.empty())
        {
            ImGui::TextUnformatted(LoadPhaseText(status.state));
            ImGui::ProgressBar(std::clamp(status.progress, 0.0f, 1.0f),
                               ImVec2(240.0f, 6.0f), "");
        }
        else
        {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s",
                               m_scene.sceneLoadError.c_str());
            if (ImGui::Button("Retry"))
            {
                m_scene.sceneLoadError.clear();
                m_scene.RequestSceneLoad(m_scene.lastRequestedScenePath,
                                         m_scene.lastRequestedSceneJson);
            }
        }
        ImGui::EndGroup();
    }

    // Declared first so it is destroyed last: everything else may still log.
    Editor::Console       m_console;
    Editor::GameModuleReloader m_moduleReloader;
    std::unique_ptr<SE::GameModule> m_module; // used by m_scene and the script sessions; null without one
    SE::SceneRuntime      m_scene;
    Editor::PropertyUndoTracker m_propertyUndo;
    // The play session references m_scene, so it is declared (and destroyed) after it.
    SE::ScriptSystem      m_scripts;
    Editor::ScriptCatalog m_scriptCatalog;
    Editor::EditorCamera  m_editorCam;
    Editor::SelectionSet  m_selection;
    Editor::UndoStack     m_undo;
    Editor::ContentBrowser m_contentBrowser;
    Editor::ViewportRenderer m_viewportRenderer;
    Editor::GizmoOp       m_gizmoOp = Editor::GizmoOp::Translate;
    Editor::GizmoSettings m_gizmoSettings;
    Editor::ViewportOptions m_viewOptions;
    Editor::PanelVisibility m_panels;
    std::vector<std::string> m_recentScenes;
    Editor::Preferences   m_preferences;   // binds the five members above
    Editor::ProjectSettingsWindow m_projectSettings;
    Editor::StatusBar     m_statusBar;
    bool  m_playLoadingScreen = true; // the play session draws its own loading screen (false once it drew none)
    float m_previewTime = 0.0f;
    bool m_pendingPick = false;
    bool m_marqueeArmed = false;           // LMB went down with the marquee chord
    bool m_marqueeActive = false;          // ... and has dragged past the threshold
    ImVec2 m_marqueeStart = ImVec2(0.0f, 0.0f);
    Editor::EditorCamera::ViewMode m_previousView = Editor::EditorCamera::ViewMode::Perspective;
    SE::ForwardPipeline::ViewShading m_previousShading = SE::ForwardPipeline::ViewShading::Lit;
    SE::RenderTarget      m_viewportRT;
    ImVec2           m_viewportSize    = ImVec2(1280.0f, 720.0f);
    ImVec2           m_imageMin        = ImVec2(0.0f, 0.0f);
    ImVec2           m_imageMax        = ImVec2(1280.0f, 720.0f);
    bool             m_viewportHovered = false;
    bool             m_firstFrame      = true;
    bool             m_resetLayout     = false;
    bool             m_showPreferences = false;
    bool             m_showProjectSettings = false;
    bool             m_showShortcuts   = false;
    bool             m_openAbout       = false;
    uint16_t         m_mcpPort         = 0;

    std::string              m_savedSceneJson;
    std::string              m_sceneFileName;   // file name of currentScenePath
    bool                     m_sceneDirty       = false;
    int                      m_dirtyCheckFrames = 0;

    SceneAction              m_pendingAction     = SceneAction::None;
    std::string              m_pendingScenePath;
    bool                     m_openUnsavedPrompt = false;
    bool                     m_openSaveAs        = false;
    bool                     m_openNewScene      = false;
    bool                     m_saveError         = false;
    char                     m_saveAsName[128]   = {};
    char                     m_newSceneName[128] = {};

    // Play mode
    PlayState            m_playState = PlayState::Edit;
    std::string          m_playEditJson;      // the unsaved edit state, reloaded on Stop
    SE::SceneDescriptor  m_playEditDesc;      // same state, for saving on exit while playing
    std::string          m_playScenePath;
    std::string          m_playTitle;         // fox.window.set_title, shown in the toolbar
    bool                 m_togglePlayRequested = false;
    bool                 m_quitRequested = false; // fox.app.quit, handled next frame
    bool                 m_gameFocused = false;
    bool                 m_playSimulated = false; // the game UI waits for the first Simulate
    Editor::ImGuiLayer   m_imgui;
    bool                 m_imguiReady = false;

    std::string          m_editedSceneJson;   // unsaved scene text being loaded (apply_scene_json, module reload)
    EditView             m_keptView;          // during Play, or while a reloaded module's scene loads
    bool                 m_restoreView = false;
    bool                 m_buildModuleRequested = false;
    bool                 m_moduleWaits = false; // a new build waits for Play to stop
    uint64_t             m_sceneReadyCount = 0; // scene loads handled by OnSceneLoadReady
    // Declared last: destroyed first, while everything it references exists.
    std::unique_ptr<Editor::McpTools> m_mcp;
};

namespace {

void ShowFatalError(const std::string& message)
{
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FoxEditor", message.c_str(), nullptr);
}

constexpr const char* k_usage =
    "--project <dir-or-project.json> --scene <path> --mcp-port <port> --no-mcp";

// 1..65535, or 0 when text is not such an integer.
uint16_t ParsePort(const std::string& text)
{
    if (text.empty() || text.size() > 5 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return 0;
    const unsigned long value = std::strtoul(text.c_str(), nullptr, 10);
    return value >= 1 && value <= 65535 ? static_cast<uint16_t>(value) : 0;
}

struct LaunchOptions
{
    std::filesystem::path project;
    std::string scene;
    std::string error;
    std::vector<std::string> warnings;
    uint16_t mcpPort = 47800;
    bool mcp = true;
};

LaunchOptions ParseCommandLine(int argc, char** argv)
{
    LaunchOptions options;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--project" || arg == "--scene")
        {
            if (i + 1 >= argc || argv[i + 1][0] == '\0' ||
                std::string(argv[i + 1]).rfind("--", 0) == 0)
            {
                options.error = "Expected a path after " + arg + ".";
                break;
            }
            if (arg == "--project") options.project = argv[++i];
            else options.scene = argv[++i];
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
        else if (arg == "--mcp-port" || arg.rfind("--mcp-port=", 0) == 0)
        {
            const bool inlineValue = arg != "--mcp-port";
            const std::string value = inlineValue ? arg.substr(11)
                                     : (i + 1 < argc ? std::string(argv[++i]) : std::string());
            options.mcpPort = ParsePort(value);
            if (options.mcpPort == 0)
            {
                options.error = "Expected a port 1-65535 after --mcp-port.";
                break;
            }
        }
        else if (arg == "--no-mcp")
            options.mcp = false;
        else
            options.warnings.push_back("ignoring command-line argument '" + arg +
                                       "' (usage: " + k_usage + ")");
    }
    if (!options.scene.empty() && options.scene.find_first_of("\\/") == std::string::npos)
        options.scene = "Assets/Scenes/" + options.scene;
    return options;
}

} // namespace

int main(int argc, char** argv)
{
    const LaunchOptions options = ParseCommandLine(argc, argv);
    if (!options.error.empty())
    {
        ShowFatalError(options.error + "\nUsage: " + k_usage);
        return 1;
    }
    if (!SE::SetProjectRootCwd(options.project))
    {
        ShowFatalError("Could not select a project. Use --project <dir-or-project.json> to select a valid project.");
        return 1;
    }

    const SE::ProjectLoadResult loaded = SE::Project::Load();
    if (!loaded.Succeeded())
    {
        std::string message = "project.json has errors (run `FoxProject check` for details):\n";
        for (size_t i = 0; i < loaded.errors.size() && i < 10; ++i)
            message += "\n" + loaded.errors[i];
        if (loaded.errors.size() > 10) message += "\n...";
        ShowFatalError(message);
        return 1;
    }

    SE::WindowDesc desc;
    desc.title  = "FoxEditor";
    desc.width  = 1600;
    desc.height = 900;

    const std::string scenePath = options.scene.empty() ? loaded.project.startupScene : options.scene;

    EditorApp app;
    if (!app.Initialize(desc)) return 1;
    for (const std::string& warning : options.warnings)
        SE_LOG_WARN("%s", warning.c_str());
    if (!app.Setup(scenePath, options.mcp ? options.mcpPort : uint16_t(0), loaded.project))
    {
        app.Shutdown();
        return 1;
    }
    app.Run();
    const bool lost = app.GetRenderer().GetRhi().IsLost();
    if (lost)
        app.OfferSaveAfterDeviceLoss();
    app.Shutdown();
    return lost ? 1 : 0;
}
