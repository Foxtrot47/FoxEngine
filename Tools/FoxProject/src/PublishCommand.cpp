#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <map>
#include <set>
#include <thread>
#include <nlohmann/json.hpp>
#include "Common.h"
#include "Engine/Assets/MeshCache.h"
#include "Engine/Audio/VehicleSound.h"
#include "Engine/Core/Project.h"
#include "Engine/Game/GameModuleLoader.h"
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Input/SteamInput.h"
#include "Engine/Scene/LevelAssetLoader.h"
#include "Engine/Scene/LevelDependencyPlan.h"
#include "Engine/Scene/MeshMaterialUtil.h"
#include "Engine/Scene/SceneLoader.h"
#include "Engine/Scripting/ScriptSystem.h"

#ifndef FOX_PLAYER_EXE
#error "FOX_PLAYER_EXE must name the Player executable (see Tools/FoxProject/CMakeLists.txt)"
#endif

namespace fs = std::filesystem;

namespace FoxProject {

namespace {

constexpr const char* k_presetDirectory = "Assets/Particles/Presets";
constexpr const char* k_vehiclesDirectory = "Assets/Vehicles";

bool IsMeshSource(const std::string& path)
{
    static const char* const k_extensions[] = {
        ".fbx", ".gltf", ".glb", ".obj", ".dae", ".3ds", ".blend", ".ply", ".stl", ".x",
    };
    const std::string extension = ToLower(fs::path(path).extension().string());
    return std::any_of(std::begin(k_extensions), std::end(k_extensions),
                       [&](const char* candidate) { return extension == candidate; });
}

// A Windows file name: invalid characters become '_', no trailing dots or
// spaces, no reserved device names.
std::string SanitizeFileName(const std::string& name)
{
    std::string result;
    for (const char c : name)
    {
        const unsigned char u = static_cast<unsigned char>(c);
        result += (u < 32 || std::string("<>:\"/\\|?*").find(c) != std::string::npos) ? '_' : c;
    }
    while (!result.empty() && (result.back() == '.' || result.back() == ' '))
        result.pop_back();
    while (!result.empty() && result.front() == ' ')
        result.erase(result.begin());
    if (result.empty())
        return "Game";
    std::string upper = result;
    for (char& c : upper)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const char* const k_reserved[] = {
        "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
        "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
    };
    if (std::any_of(std::begin(k_reserved), std::end(k_reserved),
                    [&](const char* reserved) { return upper == reserved; }))
        result += '_';
    return result;
}

// True when path is base or lies below it.
bool IsSameOrInside(const fs::path& path, const fs::path& base)
{
    const fs::path relative = path.lexically_relative(base);
    return !relative.empty() && *relative.begin() != fs::path("..");
}

struct MeshRequest
{
    std::string owner;   // file that references the mesh
    std::string where;   // JSON pointer inside owner, may be empty
    bool required = false;
};

// Everything the published build contains, keyed by output-relative path.
struct PublishSet
{
    std::map<std::string, std::string> files;     // destination -> source
    std::map<std::string, std::string> generated; // destination -> contents
    size_t errors = 0;
    size_t warnings = 0;

    void Add(const std::string& source, const std::string& destination)
    {
        // Project files keep their path; everything else comes from the engine or player.
        if (files.emplace(destination, source).second && source == destination)
            if (const std::string caseError = PathCaseError(source); !caseError.empty())
                Report(Severity::Error, source, {}, caseError);
    }

    // A project file shipped at the same relative path. Missing optional
    // files are warnings: the engine falls back to defaults for them.
    void AddProjectFile(const std::string& path, const std::string& owner, const std::string& where, bool required)
    {
        const std::string normalized = NormalizePath(path);
        if (normalized.empty())
            return;
        if (IsRegularFile(normalized))
        {
            Add(normalized, normalized);
            return;
        }
        Report(required ? Severity::Error : Severity::Warning, owner, where,
               "'" + normalized + "' does not exist" + (required ? "" : "; the published build will use a fallback"));
    }

    void Report(Severity severity, const std::string& owner, const std::string& where, const std::string& message)
    {
        PrintDiagnostic(severity, owner, where.empty() ? message : where + ": " + message);
        ++(severity == Severity::Error ? errors : warnings);
    }
};

class DependencyCollector
{
public:
    DependencyCollector(PublishSet& set, const SE::GameModule* module) : m_set(set), m_module(module) {}

    void AddScene(const std::string& rawPath, const std::string& owner)
    {
        const std::string path = NormalizePath(rawPath);
        if (path.empty() || !m_scenes.insert(path).second)
            return;
        if (!IsRegularFile(path))
        {
            m_set.Report(Severity::Error, owner, {}, "scene '" + path + "' does not exist");
            return;
        }
        m_set.Add(path, path);

        const SE::LevelAssetLoadResult result = SE::LevelAssetLoader::LoadFromFile(path);
        if (!result.Succeeded())
        {
            m_set.Report(Severity::Error, path, {}, "scene failed to load (run 'FoxProject check' for details)");
            return;
        }
        for (const SE::LevelDependency& dependency : SE::LevelDependencyPlan::Build(result.asset).dependencies)
        {
            if (dependency.kind == SE::LevelDependencyKind::Mesh)
                AddMesh(dependency.path, { path, dependency.owner, dependency.required });
            else
                m_set.AddProjectFile(dependency.path, path, dependency.owner, dependency.required);
        }
        if (m_module)
        {
            std::vector<SE::GameFile> files;
            m_module->LevelFiles(result.asset.settings.value("game", nlohmann::json::object()), files);
            for (const SE::GameFile& file : files)
                m_set.AddProjectFile(file.path, path, file.where, file.required);
        }
        const auto& entities = result.asset.entities;
        for (size_t e = 0; e < entities.size(); ++e)
            for (size_t s = 0; s < entities[e].scripts.size(); ++s)
                m_set.AddProjectFile(entities[e].scripts[s].script, path,
                                     "/entities/" + std::to_string(e) + "/scripts/" + std::to_string(s) + "/script",
                                     true);
    }

    void AddMesh(const std::string& rawPath, MeshRequest request)
    {
        const std::string path = NormalizePath(rawPath);
        if (path.empty() || m_meshes.count(path) != 0)
            return;
        if (const std::string caseError = PathCaseError(path); !caseError.empty())
            m_set.Report(Severity::Error, request.owner, request.where, caseError);
        m_meshes.emplace(path, std::move(request));
    }

    // A vehicle definition ({"layout": ..., "visual": {...}}) references its
    // layout, tires, aero, visual meshes and optional sound relative to the
    // definition; ship all of them. Returns false when the file is not a
    // vehicle definition.
    bool AddVehicleDefinition(const std::string& path)
    {
        std::string text;
        if (!ReadTextFile(path, text))
            return false;
        nlohmann::json root;
        try
        {
            root = nlohmann::json::parse(text, nullptr, true, true);
        }
        catch (const nlohmann::json::exception&)
        {
            return false;
        }
        if (!root.is_object() || !root.contains("layout") || !root.contains("visual"))
            return false;

        m_set.Add(path, path);
        const fs::path directory = fs::path(path).parent_path();
        auto resolve = [&directory](const std::string& relative) {
            return NormalizePath((directory / relative).generic_string());
        };
        try
        {
            for (const char* file : { "layout", "tires", "aero" })
                m_set.AddProjectFile(resolve(root.at(file).get<std::string>()), path, std::string("/") + file, true);
            const nlohmann::json& visual = root.at("visual");
            AddMesh(resolve(visual.at("body").get<std::string>()), { path, "/visual/body", true });
            static const char* k_wheelKeys[4] = { "fl", "fr", "rl", "rr" };
            for (const char* part : { "wheels", "spindles" })
            {
                if (!visual.contains(part))
                    continue;
                for (int w = 0; w < 4; ++w)
                    AddMesh(resolve(visual.at(part).at(k_wheelKeys[w]).get<std::string>()),
                            { path, "/visual/" + std::string(part) + "/" + k_wheelKeys[w], true });
            }
            if (visual.contains("steeringWheel"))
                AddMesh(resolve(visual.at("steeringWheel").at("mesh").get<std::string>()),
                        { path, "/visual/steeringWheel/mesh", true });
            if (visual.contains("driver"))
            {
                const nlohmann::json& driver = visual.at("driver");
                AddMesh(resolve(driver.at("mesh").get<std::string>()), { path, "/visual/driver/mesh", true });
                if (driver.contains("rig"))
                    m_set.AddProjectFile(resolve(driver.at("rig").get<std::string>()), path, "/visual/driver/rig", true);
            }
            if (visual.contains("cockpit"))
                for (const char* part : { "mesh", "outside" })
                    if (visual.at("cockpit").contains(part))
                        AddMesh(resolve(visual.at("cockpit").at(part).get<std::string>()),
                                { path, std::string("/visual/cockpit/") + part, true });
            if (visual.contains("cockpit") && visual.at("cockpit").contains("occlusion"))
                m_set.AddProjectFile(resolve(visual.at("cockpit").at("occlusion").at("volume").get<std::string>()), path,
                                     "/visual/cockpit/occlusion/volume", true);
            if (root.contains("lamps"))
                for (size_t i = 0; i < root.at("lamps").size(); ++i)
                    AddMesh(resolve(root.at("lamps").at(i).at("mesh").get<std::string>()),
                            { path, "/lamps/" + std::to_string(i) + "/mesh", true });
            if (root.contains("audio"))
                AddVehicleSound(root.at("audio"), directory.generic_string(), path);
            if (m_module)
                AddModuleVehicleFiles(path, root.value("game", nlohmann::json::object()));
        }
        catch (const nlohmann::json::exception& exception)
        {
            m_set.Report(Severity::Error, path, {}, std::string("invalid vehicle definition: ") + exception.what());
        }
        return true;
    }

    void AddModuleVehicleFiles(const std::string& path, const nlohmann::json& game)
    {
        std::vector<SE::GameFile> files;
        std::vector<SE::LevelDiagnostic> problems;
        m_module->VehicleFiles(path, game, files, problems);
        for (const SE::LevelDiagnostic& problem : problems)
            m_set.Report(problem.severity == SE::LevelDiagnosticSeverity::Error ? Severity::Error : Severity::Warning,
                         path, problem.path, problem.message);
        for (const SE::GameFile& file : files)
            m_set.AddProjectFile(file.path, path, file.where, file.required);
    }

    // Recordings are optional (not in the repository): a missing one only
    // warns and the car ships silent.
    void AddVehicleSound(const nlohmann::json& audio, const std::string& directory, const std::string& owner)
    {
        SE::VehicleSoundDesc sound;
        std::string error;
        if (!SE::ParseVehicleSoundDesc(audio, directory, sound, &error))
        {
            m_set.Report(Severity::Error, owner, {}, error);
            return;
        }
        AddSound(sound.sound, owner, "/audio/sound");
        if (!sound.environment.empty())
            AddSound(sound.environment, owner, "/audio/environment");
    }

    void AddSound(const std::string& file, const std::string& owner, const std::string& pointer)
    {
        const std::string path = NormalizePath(file);
        m_set.AddProjectFile(path, owner, pointer, false);
        if (!IsRegularFile(path))
            return;
        SE::SoundTree::Tree tree;
        std::string error;
        std::vector<std::string> files; // the sound and what it is based on
        if (!SE::SoundTree::Load(path, tree, &error, &files))
        {
            m_set.Report(Severity::Error, path, {}, error);
            return;
        }
        for (const std::string& read : files)
            m_set.AddProjectFile(NormalizePath(read), path, "/base", false);
        const auto addSamples = [&](const auto& self, const SE::SoundTree::Node& node) -> void {
            if (!node.sample.empty())
                m_set.AddProjectFile(NormalizePath(node.sample), path, node.name, false);
            for (const SE::SoundTree::Node& child : node.children)
                self(self, child);
        };
        for (const SE::SoundTree::Node& bank : tree.banks)
            addSamples(addSamples, bank);
    }

    void AddParticlePresets()
    {
        for (const std::string& path : ListFilesRecursive(k_presetDirectory))
        {
            m_set.Add(path, path);
            if (ToLower(fs::path(path).extension().string()) != ".json")
                continue;
            SE::SceneDescriptor::ParticleEmitterDesc preset;
            if (!SE::SceneLoader::LoadParticlePreset(path, preset))
            {
                m_set.Report(Severity::Warning, path, {}, "particle preset failed to load; shipped without its texture");
                continue;
            }
            m_set.AddProjectFile(preset.texture, path, "/emitter/texture", false);
        }
    }

    void AddScriptLiteral(const std::string& literal, const std::string& owner)
    {
        const std::string path = NormalizePath(literal);
        if (!IsRegularFile(path))
            return;
        const bool isScene = StartsWith(path, std::string(k_scenesDirectory) + "/") &&
                             ToLower(fs::path(path).extension().string()) == ".json";
        if (isScene)
            AddScene(path, owner);
        else if (IsMeshSource(path))
            AddMesh(path, { owner, {}, true });
        else if (!AddVehicleDefinition(path))
            m_set.Add(path, path);
    }

    // Asset paths written as string literals in scripts ("Assets/Meshes/Crate.glb",
    // a scene passed to fox.scene.load) ship with their dependencies.
    void ScanScriptLiterals(const std::string& scriptPath)
    {
        std::string text;
        if (!ReadTextFile(scriptPath, text))
            return;
        for (const std::string& literal : AssetLiterals(text))
            AddScriptLiteral(literal, scriptPath);
        // fox.vehicle.definitions() picks cars at runtime: ship every installed definition.
        if (text.find("fox.vehicle.definitions") != std::string::npos)
            for (const std::string& path : ListFilesRecursive(k_vehiclesDirectory))
                if (fs::path(path).filename() == "vehicle.json" &&
                    fs::path(path).parent_path().parent_path() == fs::path(k_vehiclesDirectory))
                    AddVehicleDefinition(path);
    }

    // Ships each mesh as its cooked cache entry (MeshCache loads entries whose
    // source is absent) plus the material textures the level loader resolves.
    void ResolveMeshes()
    {
        const SE::MeshCache cache;
        struct CookJob
        {
            std::string path;
            SE::MeshCookResult result = SE::MeshCookResult::Failed;
            std::string error;
        };
        std::vector<CookJob> jobs;
        for (const auto& mesh : m_meshes)
            if (IsRegularFile(mesh.first))
                jobs.push_back({ mesh.first, SE::MeshCookResult::Failed, {} });

        std::atomic<size_t> cursor { 0 };
        const size_t hardware = (std::max)(1u, std::thread::hardware_concurrency());
        const size_t workerCount = (std::min)(hardware, jobs.size());
        std::vector<std::thread> workers;
        workers.reserve(workerCount);
        for (size_t w = 0; w < workerCount; ++w)
        {
            workers.emplace_back([&] {
                for (;;)
                {
                    const size_t index = cursor.fetch_add(1);
                    if (index >= jobs.size()) return;
                    CookJob& job = jobs[index];
                    try
                    {
                        job.result = cache.Cook(job.path, false, &job.error);
                    }
                    catch (const std::exception& exception)
                    {
                        job.result = SE::MeshCookResult::Failed;
                        job.error = exception.what();
                    }
                }
            });
        }
        for (std::thread& worker : workers)
            worker.join();

        std::set<std::string> failedCooks;
        for (const CookJob& job : jobs)
        {
            if (job.result == SE::MeshCookResult::Cooked)
                std::printf("publish: cooked %s -> %s\n", job.path.c_str(), cache.EntryPath(job.path).c_str());
            else if (job.result == SE::MeshCookResult::Failed)
            {
                const MeshRequest& request = m_meshes.at(job.path);
                m_set.Report(request.required ? Severity::Error : Severity::Warning, request.owner, request.where,
                             "cannot cook mesh '" + job.path + "': " + job.error);
                failedCooks.insert(job.path);
            }
        }

        for (const auto& mesh : m_meshes)
        {
            const std::string& path = mesh.first;
            const MeshRequest& request = mesh.second;
            if (failedCooks.count(path) != 0)
                continue;
            SE::MeshSourceData data;
            std::string error;
            if (!cache.Load(path, data, {}, &error))
            {
                m_set.Report(request.required ? Severity::Error : Severity::Warning, request.owner, request.where,
                             IsRegularFile(path) ? "cannot load mesh '" + path + "': " + error
                                                 : "mesh '" + path + "' does not exist and has no cooked cache entry");
                continue;
            }
            const std::string entry = cache.EntryPath(path);
            m_set.Add(entry, entry);

            size_t missing = 0;
            std::string firstMissing;
            std::set<std::string> textures;
            for (const SE::MeshSubMeshSource& subMesh : data.subMeshes)
                SE::ForEachTexturePath(subMesh.material, [&](const std::string& raw) {
                    textures.insert(SE::MaterialTexturePath(data.directory, raw));
                });
            for (const std::string& texture : textures)
            {
                if (IsRegularFile(texture))
                    m_set.Add(texture, texture);
                else if (missing++ == 0)
                    firstMissing = texture;
            }
            if (missing > 0)
                m_set.Report(Severity::Warning, path, {},
                             std::to_string(missing) + " material texture(s) not found (first: '" + firstMissing +
                             "'); the engine uses default textures for them");
        }
    }

private:
    PublishSet& m_set;
    const SE::GameModule* m_module; // null without one
    std::set<std::string> m_scenes;
    std::map<std::string, MeshRequest> m_meshes;
};

bool PublishedProjectJson(std::string& out, std::string& error)
{
    std::string text;
    if (!ReadTextFile(SE::Project::k_fileName, text))
    {
        error = "cannot read";
        return false;
    }
    nlohmann::json root;
    try
    {
        root = nlohmann::json::parse(text, nullptr, /*allow_exceptions*/ true, /*ignore_comments*/ true);
    }
    catch (const nlohmann::json::parse_error& exception)
    {
        error = std::string("invalid JSON: ") + exception.what();
        return false;
    }
    if (!root.is_object())
    {
        error = "expected an object";
        return false;
    }
    root["published"] = true;
    out = root.dump(2) + "\n";
    return true;
}

struct CopyStats
{
    size_t copied = 0;
    size_t skipped = 0;
    size_t failed = 0;
    uintmax_t totalBytes = 0;
    uintmax_t copiedBytes = 0;
};

void CopyFiles(const PublishSet& set, const fs::path& output, bool force, CopyStats& stats)
{
    for (const auto& file : set.files)
    {
        const fs::path source(file.second);
        const fs::path target = output / fs::path(file.first);
        std::error_code ec;
        const uintmax_t size = fs::file_size(source, ec);
        const fs::file_time_type writeTime = ec ? fs::file_time_type() : fs::last_write_time(source, ec);
        if (ec)
        {
            PrintDiagnostic(Severity::Error, file.second, "cannot read: " + ec.message());
            ++stats.failed;
            continue;
        }
        stats.totalBytes += size;

        if (!force)
        {
            std::error_code targetError;
            const bool sameSize = fs::file_size(target, targetError) == size && !targetError;
            const bool sameTime = sameSize && fs::last_write_time(target, targetError) == writeTime && !targetError;
            if (sameTime)
            {
                ++stats.skipped;
                continue;
            }
        }

        fs::create_directories(target.parent_path(), ec);
        if (!ec)
            fs::copy_file(source, target, fs::copy_options::overwrite_existing, ec);
        if (ec)
        {
            PrintDiagnostic(Severity::Error, target.generic_string(), "cannot copy from '" + file.second + "': " + ec.message());
            ++stats.failed;
            continue;
        }
        // The size + mtime pair is the incremental key of the next publish.
        fs::last_write_time(target, writeTime, ec);
        ++stats.copied;
        stats.copiedBytes += size;
    }

    for (const auto& file : set.generated)
    {
        const std::string target = (output / fs::path(file.first)).string();
        stats.totalBytes += file.second.size();
        std::string existing;
        if (!force && ReadTextFile(target, existing) && existing == file.second)
        {
            ++stats.skipped;
            continue;
        }
        std::string error;
        if (!WriteTextFile(target, file.second, &error))
        {
            PrintDiagnostic(Severity::Error, target, error);
            ++stats.failed;
            continue;
        }
        ++stats.copied;
        stats.copiedBytes += file.second.size();
    }
}

// The notices of everything the player contains, which most of the licences ask to pass on.
void AddLicenses(PublishSet& set)
{
    // FSR's libraries may only be passed on with this one.
    set.Add(SE::EnginePath("ThirdParty/fsr/docs/license.md").generic_string(), "Licenses/FidelityFX.md");
#ifdef FOX_NRD_LICENSE
    set.Add(FOX_NRD_LICENSE, "Licenses/NRD.txt");
#endif
    size_t libraries = 0;
    std::error_code ec;
    for (fs::directory_iterator it(FOX_LIBRARY_LICENSES, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string library = it->path().filename().string();
        if (StartsWith(library, "vcpkg-") || !IsRegularFile((it->path() / "copyright").generic_string()))
            continue;
        set.Add((it->path() / "copyright").generic_string(), "Licenses/" + library + ".txt");
        ++libraries;
    }
    if (libraries == 0)
        set.Report(Severity::Error, FOX_LIBRARY_LICENSES, {}, "the licences of the libraries in the player are missing");
    for (const auto& [destination, source] : set.files)
    {
        if (ToLower(destination).find("fmod") != std::string::npos)
            set.generated.emplace("Licenses/FMOD.txt", "Made using FMOD Studio by Firelight Technologies Pty Ltd.\n"
                                                       "https://www.fmod.com/legal\n");
        if (StartsWith(destination, "libomp"))
            set.generated.emplace("Licenses/libomp.txt", "The LLVM OpenMP runtime library, under the Apache License v2.0 with LLVM Exceptions.\n"
                                                         "https://llvm.org/LICENSE.txt\n");
    }
}

// What a shell would not pass on as it is, even in quotes.
#ifdef _WIN32
constexpr const char* k_unquotable = "%\"";
#else
constexpr const char* k_unquotable = "'";
#endif

// Packs `directory` beside itself with the tar of Windows 10 and Linux; empty when it fails.
std::string Archive(const fs::path& directory)
{
    fs::path archive = directory;
#ifdef _WIN32
    archive += "-windows-x64.zip";
    const std::string tar = "\"%SystemRoot%\\System32\\tar.exe\" -a -c -f "; // not another tar on the PATH, which may not know zip
    const std::string quote = "\"", outer = "\""; // cmd removes the outer pair
#else
    archive += "-linux-x64.tar.gz";
    const std::string tar = "tar -c -z -f ", quote = "'", outer;
#endif
    std::error_code ec;
    fs::remove(archive, ec);
    const std::string parent = (directory.parent_path() / ".").string(); // the backslash of "D:\" would escape the quote
    const std::string command = outer + tar + quote + archive.string() + quote + " -C " + quote + parent + quote +
                                " " + quote + directory.filename().string() + quote + outer;
    std::fflush(stdout);
    return std::system(command.c_str()) == 0 && fs::file_size(archive, ec) > 0 && !ec ? archive.generic_string() : std::string();
}

} // namespace

int CommandPublish(ToolContext& context, const std::vector<std::string>& args)
{
    std::string outArgument;
    bool clean = false, archive = false;
    for (size_t i = 0; i < args.size(); ++i)
    {
        if (args[i] == "--out")
        {
            if (i + 1 >= args.size())
                return UsageError("publish", "--out expects a directory");
            outArgument = args[++i];
        }
        else if (args[i] == "--clean")
            clean = true;
        else if (args[i] == "--archive")
            clean = archive = true; // nothing left over from earlier builds
        else
            return UsageError("publish", "unexpected argument '" + args[i] + "'");
    }

    const CheckReport report = RunCheck(context);
    if (report.errors > 0)
    {
        std::printf("publish: aborted: check reported %zu error(s)\n", report.errors);
        return k_exitFailure;
    }

    const SE::ProjectSettings project = SE::Project::Load().project;
    const std::string name = SanitizeFileName(project.name);
    std::error_code rootError;
    const fs::path root = fs::weakly_canonical(fs::current_path(), rootError);
    std::error_code ec;
    fs::path output = outArgument.empty() ? root / "out" / "Publish" / name
                    : fs::path(outArgument).is_absolute() ? fs::path(outArgument)
                                                          : context.invocationDirectory / outArgument;
    output = fs::weakly_canonical(output, ec);
    if (ec)
        return UsageError("publish", "invalid output directory '" + outArgument + "': " + ec.message());
    if (output.filename().empty()) // a slash at the end
        output = output.parent_path();
    if (archive && output.string().find_first_of(k_unquotable) != std::string::npos)
        return UsageError("publish", std::string("--archive cannot pack a directory with one of ") + k_unquotable + " in its path");
    // The output is deleted by --clean and must never contain the sources it copies.
    if (IsSameOrInside(root, output))
        return UsageError("publish", "output '" + output.generic_string() + "' contains the project");
    const fs::path engineRoot = fs::weakly_canonical(SE::GetEngineRoot(), ec);
    if (ec)
        return UsageError("publish", "cannot resolve engine root: " + ec.message());
    if (IsSameOrInside(engineRoot, output))
        return UsageError("publish", "output '" + output.generic_string() + "' contains the engine root");
    for (const char* source : { "Assets", "Cache" })
        if (IsSameOrInside(output, root / source))
            return UsageError("publish", "output '" + output.generic_string() + "' is inside the project's " + source + "/");
    if (IsSameOrInside(output, engineRoot / "Engine"))
        return UsageError("publish", "output '" + output.generic_string() + "' is inside the engine sources");

    PublishSet set;

    const fs::path player(FOX_PLAYER_EXE);
    if (!fs::is_regular_file(player, ec))
        set.Report(Severity::Error, player.generic_string(), {},
                   "player executable not found; build the Player target for this configuration");
    else
    {
        // For the system it runs on: Windows and Linux games are each published there.
        set.Add(player.generic_string(), name + player.extension().string());
        // Windows: every DLL in the build's bin/<Config>/, which is for DLLs that games ship
        // (CMAKE_RUNTIME_OUTPUT_DIRECTORY in the root CMakeLists.txt).
        for (fs::directory_iterator it(player.parent_path(), ec), end; !ec && it != end; it.increment(ec))
        {
            std::error_code entryError;
            const std::string file = it->path().filename().string();
            if (it->is_regular_file(entryError) &&
#ifdef _WIN32
                EndsWith(ToLower(file), ".dll"))
#else
                file != player.filename()) // the directory holds nothing but the player and its libraries
#endif
                set.Add(it->path().generic_string(), it->path().filename().string());
        }
        AddLicenses(set);
#ifdef SE_DEBUG
        // FOX_PLAYER_EXE comes from this tool's own configuration.
        set.Report(Severity::Warning, player.generic_string(), {},
#ifdef _WIN32
                   "Debug player: it opens a log console and needs the Visual Studio debug runtimes, "
                   "which other machines lack; publish with a Release build of FoxProject to distribute");
#else
                   "Debug player: slow; publish with a Release build of FoxProject to distribute");
#endif
#endif
    }

    for (const std::string& path : ListFilesRecursive(SE::EnginePath("Engine/Shaders").generic_string()))
        set.Add(path, fs::path(path).lexically_relative(engineRoot).generic_string());
#ifndef _WIN32 // FSR's shaders, compiled at run time
    for (const char* directory : { "ThirdParty/fsr/api/internal/gpu", "ThirdParty/fsr/upscalers/fsr3/include/gpu",
                                   "ThirdParty/fsr/upscalers/fsr3/internal/shaders" })
        for (const std::string& path : ListFilesRecursive(SE::EnginePath(directory).generic_string()))
            set.Add(path, fs::path(path).lexically_relative(engineRoot).generic_string());
#endif
    for (const std::string& path : ListFilesRecursive(SE::EnginePath("Engine/Textures").generic_string()))
        set.Add(path, fs::path(path).lexically_relative(engineRoot).generic_string());
    for (const std::string& path : ListFilesRecursive(SE::EnginePath("ThirdParty/fonts").generic_string()))
        set.Add(path, fs::path(path).lexically_relative(engineRoot).generic_string());
    const std::string stubDirectory = SE::EnginePath(SE::ScriptSystem::k_apiStubPath).parent_path().generic_string() + "/";
    std::vector<std::string> scripts;
    for (const std::string& path : ListFilesRecursive(SE::EnginePath("Engine/Scripts").generic_string()))
        if (!StartsWith(path, stubDirectory))
        {
            scripts.push_back(path);
            set.Add(path, fs::path(path).lexically_relative(engineRoot).generic_string());
        }
    for (const std::string& path : ListFilesRecursive(k_scriptsDirectory))
        if (!IsTestScript(path))
        {
            scripts.push_back(path);
            set.Add(path, path);
        }

    DependencyCollector collector(set, context.module.get());
    for (const std::string& scene : SE::Project::SceneList(project))
        collector.AddScene(scene, SE::Project::k_fileName);
    for (const std::string& scene : report.referencedScenes)
        collector.AddScene(scene, SE::Project::k_fileName);
    for (const std::string& file : report.referencedFiles)
        collector.AddScriptLiteral(file, SE::Project::k_fileName);
    for (const std::string& path : scripts)
        if (EndsWith(path, ".lua"))
            collector.ScanScriptLiterals(path);
    collector.AddParticlePresets();
    collector.ResolveMeshes();
    for (const std::string& path : ListFilesRecursive("Assets/Shaders")) // the module's own
        set.Add(path, path);
    if (context.module)
    {
        for (const std::string& directory : context.module->CacheDirectories())
            for (const std::string& path : ListFilesRecursive(directory))
                set.Add(path, path);
        // Beside this tool: on Linux the player it ships has a directory of its own (FOX_PLAYER_EXE).
        const fs::path module = SE::GameModulePath(project.module);
        set.Add(module.generic_string(), "Modules/" + module.filename().string());
    }

    if (project.steamAppId)
        for (SE::SteamInputFile& file : SE::BuildSteamInputFiles(project))
            set.generated.emplace("SteamInput/" + file.name, std::move(file.text));

    std::string projectJson;
    std::string projectError;
    if (PublishedProjectJson(projectJson, projectError))
        set.generated.emplace(SE::Project::k_fileName, std::move(projectJson));
    else
        set.Report(Severity::Error, SE::Project::k_fileName, {}, projectError);

    if (set.errors > 0)
    {
        std::printf("publish: aborted: %zu error(s), %zu warning(s) while collecting files\n", set.errors, set.warnings);
        return k_exitFailure;
    }

    if (clean)
    {
        fs::remove_all(output, ec);
        if (ec)
        {
            PrintDiagnostic(Severity::Error, output.generic_string(), "cannot delete for --clean: " + ec.message());
            return k_exitFailure;
        }
    }
    // Standalone builds keep engine resources beside the project manifest.
    fs::create_directories(output / "Engine", ec);
    fs::create_directories(output / "Assets", ec);

    CopyStats stats;
    CopyFiles(set, output, clean, stats);
    std::printf("publish: %zu file(s) copied, %zu up to date, %zu failed, %zu warning(s); %llu bytes (%.1f MB) total, %llu bytes copied -> %s\n",
                stats.copied, stats.skipped, stats.failed, set.warnings,
                static_cast<unsigned long long>(stats.totalBytes),
                static_cast<double>(stats.totalBytes) / (1024.0 * 1024.0),
                static_cast<unsigned long long>(stats.copiedBytes), output.generic_string().c_str());
    if (stats.failed > 0)
        return k_exitFailure;
    if (archive)
    {
        const std::string file = Archive(output);
        if (file.empty())
        {
            PrintDiagnostic(Severity::Error, output.generic_string(), "packing the archive failed");
            return k_exitFailure;
        }
        std::printf("publish: packed %s (%.1f MB)\n", file.c_str(), static_cast<double>(fs::file_size(file, ec)) / (1024.0 * 1024.0));
    }
    return k_exitSuccess;
}

} // namespace FoxProject
