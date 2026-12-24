#include "Engine/Input/SteamInput.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/Project.h"
#ifdef FOX_STEAMWORKS
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include <SDL3/SDL_stdinc.h>
#include <steam/steam_api.h>
#endif

namespace SE {

#ifdef FOX_STEAMWORKS

namespace {

class SteamActions final : public ControllerActions
{
public:
    SteamActions() = default;
    SteamActions(const SteamActions&) = delete;
    SteamActions& operator=(const SteamActions&) = delete;
    ~SteamActions() override
    {
        if (!m_running)
            return;
        if (m_inputRunning)
            SteamInput()->Shutdown();
        SteamAPI_Shutdown();
    }

    bool Init(const ProjectSettings& project)
    {
        // Steam sets these itself for a game it starts.
        const std::string app = std::to_string(project.steamAppId);
        SDL_setenv_unsafe("SteamAppId", app.c_str(), 0);
        SDL_setenv_unsafe("SteamGameId", app.c_str(), 0);
        SteamErrMsg error = {};
        if (SteamAPI_InitEx(&error) != k_ESteamAPIInitResult_OK)
        {
            SE_LOG_WARN("Steam: not available: %s", error);
            return false;
        }
        m_running = true;
        const std::string manifest = Manifest(project);
        m_inputRunning = SteamInput()->Init(false);
        if (!m_inputRunning || manifest.empty() || !SteamInput()->SetInputActionManifestFilePath(manifest.c_str()))
        {
            SE_LOG_WARN("Steam Input: could not load the action manifest '%s'", manifest.c_str());
            return false;
        }
        for (const SteamActionSet& set : SteamActionSets(project))
        {
            Set& out = m_sets[set.set];
            out.name = set.name;
            for (const InputAction* action : set.actions)
                for (const SteamControl& control : SteamControls(*action))
                    out.controls.push_back({ *action, control, SteamActionName(set, control), 0 });
        }
        SE_LOG_INFO("Steam Input: running as app %u", SteamUtils()->GetAppID());
        return true;
    }

    bool Update(const std::string& activeSet) override
    {
        m_values.clear();
        // Handles stay 0 until Steam has read the manifest.
        Set& set = m_sets.at(activeSet);
        if (!set.handle)
            set.handle = SteamInput()->GetActionSetHandle(set.name.c_str());
        if (set.handle)
            SteamInput()->ActivateActionSet(STEAM_INPUT_HANDLE_ALL_CONTROLLERS, set.handle);
        SteamAPI_RunCallbacks();

        InputHandle_t controllers[STEAM_INPUT_MAX_COUNT] = {};
        const int connected = SteamInput()->GetConnectedControllers(controllers);
        // A layout without the game's actions makes Steam pose as a plain gamepad, which the
        // project's own bindings read.
        int handled = 0;
        for (int i = 0; set.handle && i < connected; ++i)
            if (const auto it = m_usesActions.find(controllers[i]); it != m_usesActions.end() && it->second)
                controllers[handled++] = controllers[i];
        if (handled != m_handled || connected != m_connected)
            SE_LOG_INFO("Steam Input: %d of %d controller(s) use the game's actions", handled, connected);
        m_handled = handled;
        m_connected = connected;
        for (Control& control : set.controls)
        {
            const bool button = control.steam.kind == SteamControl::Kind::Button;
            if (!control.handle)
                control.handle = button ? SteamInput()->GetDigitalActionHandle(control.name.c_str())
                                        : SteamInput()->GetAnalogActionHandle(control.name.c_str());
            for (int i = 0; control.handle && i < handled; ++i)
                Add(control, button ? Button(controllers[i], control) : Analog(controllers[i], control));
        }
        return handled > 0;
    }

    ControllerAction Get(const std::string& action) const override
    {
        const auto it = m_values.find(action);
        return it != m_values.end() ? it->second : ControllerAction{ 0.0f, 0.0f, false, false };
    }

private:
    // Fires when a layout is loaded or the player picks another one.
    STEAM_CALLBACK(SteamActions, OnLayoutLoaded, SteamInputConfigurationLoaded_t)
    {
        if (pParam->m_unAppID == SteamUtils()->GetAppID()) // not the desktop's layout
            m_usesActions[pParam->m_ulDeviceHandle] = pParam->m_bUsesSteamInputAPI;
    }

    struct Control
    {
        InputAction  action;
        SteamControl steam;
        std::string  name; // in Steam
        uint64_t     handle = 0;
    };

    struct Set
    {
        std::string            name; // in Steam
        InputActionSetHandle_t handle = 0;
        std::vector<Control>   controls;
    };

    // The absolute path of the manifest: shipped with a published game, else written anew.
    static std::string Manifest(const ProjectSettings& project)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path directory = fs::absolute(project.published ? "SteamInput" : "Cache/SteamInput", ec);
        if (!project.published)
        {
            fs::create_directories(directory, ec);
            for (const SteamInputFile& file : BuildSteamInputFiles(project))
            {
                std::ofstream out(directory / file.name, std::ios::binary);
                if (!(out << file.text))
                    return {};
            }
        }
        const auto path = (directory / k_steamManifestName).u8string();
        return std::string(path.begin(), path.end());
    }

    static ControllerAction Button(InputHandle_t controller, const Control& control)
    {
        const InputDigitalActionData_t data = SteamInput()->GetDigitalActionData(controller, control.handle);
        const float sign = control.steam.negative ? -1.0f : 1.0f;
        return { data.bState ? sign : 0.0f, 0.0f, false, data.bActive };
    }

    static ControllerAction Analog(InputHandle_t controller, const Control& control)
    {
        const InputAnalogActionData_t data = SteamInput()->GetAnalogActionData(controller, control.handle);
        if (!data.bActive)
            return { 0.0f, 0.0f, true, false };
        // A packed struct: copy before passing references around.
        const float x = data.x, y = data.y;
        if (control.steam.kind == SteamControl::Kind::Stick)
            return FromSteamStick(control.action, x, y);
        return { control.steam.negative ? -x : x, 0.0f, true, true };
    }

    // Two directions add up; of two controllers, the one pushed further wins.
    void Add(const Control& control, const ControllerAction& value)
    {
        if (!value.active)
            return;
        ControllerAction& total = m_values[control.action.name];
        if (total.x * value.x < 0.0f && control.steam.kind != SteamControl::Kind::Stick)
            total.x += value.x;
        else if (std::hypot(value.x, value.y) > std::hypot(total.x, total.y))
            total = value;
    }

    bool m_running = false;
    bool m_inputRunning = false;
    int  m_handled = 0;
    int  m_connected = 0;
    std::unordered_map<InputHandle_t, bool> m_usesActions; // by controller
    std::unordered_map<std::string, Set> m_sets; // by project name
    std::unordered_map<std::string, ControllerAction> m_values;
};

} // namespace

std::unique_ptr<ControllerActions> CreateSteamInput(const ProjectSettings& project)
{
    auto steam = std::make_unique<SteamActions>();
    if (!steam->Init(project))
        return nullptr;
    return steam;
}

#else

std::unique_ptr<ControllerActions> CreateSteamInput(const ProjectSettings&)
{
    SE_LOG_INFO("Steam: this build has no Steamworks SDK (CMake FOX_STEAMWORKS_ROOT)");
    return nullptr;
}

#endif

} // namespace SE
