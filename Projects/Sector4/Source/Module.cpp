#include <filesystem>
#include "Sector4.h"
#include "Dash/VehicleDash.h"
#include "Engine/Game/GameModule.h"
#include "Engine/Scene/LevelDependencyPlan.h"
#include "RaceScene.h"
#include "Scripting/Bindings.h"

namespace Sector4 {

namespace {

// settings.game.track; empty without one. False with an error when it is not a path below Assets/.
bool ReadTrackPath(const nlohmann::json& game, std::string& path, std::string& error)
{
    path.clear();
    const auto track = game.find("track");
    if (track == game.end())
        return true;
    if (track->is_string())
        path = LevelDependencyPlan::NormalizePath(track->get<std::string>());
    if (path.rfind("Assets/", 0) == 0)
        return true;
    error = "expected a project-relative path below Assets/";
    return false;
}

} // namespace

class Module : public GameModule
{
public:
    std::unique_ptr<SceneExtension> CreateSceneExtension(SceneRuntime& scene) override
    {
        return std::make_unique<RaceScene>(scene);
    }

    void BindScripts(Scripting::ScriptApi& api, Scripting::ScriptContext& ctx) override
    {
        BindTrack(api, ctx);
        BindDrivers(api, ctx);
    }

    std::unique_ptr<LevelData> PrepareLevel(const nlohmann::json& game, std::string& error) const override
    {
        std::string path;
        if (!ReadTrackPath(game, path, error))
        {
            error = "settings.game.track: " + error;
            return nullptr;
        }
        auto data = std::make_unique<TrackLevelData>();
        if (path.empty())
            return data;
        data->track = std::make_shared<TrackNav>();
        if (!data->track->Load(path, &error))
            return nullptr;
        return data;
    }

    void CheckLevel(const nlohmann::json& game, std::vector<LevelDiagnostic>& out) const override
    {
        for (const auto& item : game.items())
            if (item.key() != "track")
                out.push_back({ LevelDiagnosticSeverity::Error, "/settings/game/" + item.key(), "unknown key (allowed: track)" });
        std::string path, error;
        TrackNav track;
        if (!ReadTrackPath(game, path, error) || (!path.empty() && !track.Load(path, &error)))
            out.push_back({ LevelDiagnosticSeverity::Error, "/settings/game/track", error });
    }

    void LevelFiles(const nlohmann::json& game, std::vector<GameFile>& out) const override
    {
        std::string path, error;
        if (ReadTrackPath(game, path, error) && !path.empty())
            out.push_back({ path, "/settings/game/track" });
    }

    // The dash definition and the fonts and images its gauges draw.
    void VehicleFiles(const std::string& definition, const nlohmann::json& game, std::vector<GameFile>& out,
                      std::vector<LevelDiagnostic>& problems) const override
    {
        const auto entry = game.find("dash");
        if (entry == game.end())
            return;
        if (!entry->is_string())
        {
            problems.push_back({ LevelDiagnosticSeverity::Error, "/game/dash", "expected a path" });
            return;
        }
        const std::string path = (std::filesystem::path(definition).parent_path() / entry->get<std::string>()).generic_string();
        out.push_back({ path, "/game/dash" });
        VehicleDash::Definition dash;
        std::string error;
        if (!VehicleDash::LoadDefinition(path, dash, error))
        {
            problems.push_back({ LevelDiagnosticSeverity::Error, "/game/dash", error });
            return;
        }
        for (const auto& [name, font] : dash.fonts)
            out.push_back({ font.texture, "/game/dash: font " + name });
        for (const VehicleDash::Bar& bar : dash.bars)
            out.push_back({ bar.texture, "/game/dash: bar " + bar.value });
    }

    // Measured vehicle envelopes and planned racing lines, so the game does not recompute them on first
    // use; entries whose key went stale are recomputed.
    std::vector<std::string> CacheDirectories() const override { return { "Cache/AI" }; }
};

} // namespace Sector4

FOX_GAME_MODULE(Sector4::Module)
