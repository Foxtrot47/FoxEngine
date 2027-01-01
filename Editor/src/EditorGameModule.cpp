#include "EditorGameModule.h"
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_process.h>
#include <SDL3/SDL_properties.h>
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Game/GameModuleLoader.h"

namespace Editor {

namespace fs = std::filesystem;

namespace {

constexpr const char* k_copyDirectory = "Cache/Modules";
constexpr int k_pollFrames = 30;

} // namespace

GameModuleReloader::~GameModuleReloader()
{
    SDL_DestroyProcess(m_process); // a build that still runs goes on without the editor
}

GameModuleReloader::Stamp GameModuleReloader::ReadStamp(const fs::path& file)
{
    std::error_code ec;
    Stamp stamp;
    stamp.size = fs::file_size(file, ec);
    if (!ec)
        stamp.time = fs::last_write_time(file, ec);
    return ec ? Stamp() : stamp;
}

std::array<GameModuleReloader::Stamp, 2> GameModuleReloader::EngineStamps()
{
    const fs::path directory = SE::ExecutableDirectory();
#ifdef _WIN32
    return { ReadStamp(directory / "FoxCore.dll"), ReadStamp(directory / "FoxEngine.dll") };
#else
    return { ReadStamp(directory / "libFoxCore.so"), ReadStamp(directory / "libFoxEngine.so") };
#endif
}

void GameModuleReloader::Start(const std::string& name)
{
    m_name = name;
    if (name.empty())
        return;
    m_file = SE::GameModulePath(name);
    m_engine = EngineStamps();
    // Copies of earlier runs. Those that another editor has loaded cannot be deleted on Windows.
    std::error_code ec;
    for (fs::directory_iterator it(k_copyDirectory, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code removeError;
        fs::remove(it->path(), removeError);
    }
}

void GameModuleReloader::Update()
{
    if (m_name.empty())
        return;
    if (m_process)
        ReadBuildOutput();
    if (++m_frame % k_pollFrames != 0)
        return;
    // Written completely once two polls see the same file.
    const Stamp now = ReadStamp(m_file);
    m_newBuild = now.size != 0 && now == m_seen && now != m_tried;
    m_seen = now;
}

std::unique_ptr<SE::GameModule> GameModuleReloader::Load()
{
    m_newBuild = false;
    const Stamp stamp = ReadStamp(m_file);
    if (stamp.size == 0)
    {
        SE_LOG_ERROR("'%s' not found: use Tools > Build and Reload C++", m_file.generic_string().c_str());
        return nullptr;
    }
    if (EngineStamps() != m_engine)
    {
        m_tried = stamp;
        SE_LOG_ERROR("The engine was rebuilt: restart the editor to load %s", m_name.c_str());
        return nullptr;
    }

    // The editor loads a copy, or the linker could not replace the file.
    std::error_code ec;
    fs::create_directories(k_copyDirectory, ec);
    fs::path copy;
    do
        copy = fs::absolute(fs::path(k_copyDirectory) / (m_name + "-" + std::to_string(m_nextCopy++) + m_file.extension().string()));
    while (fs::exists(copy, ec));
    if (!fs::copy_file(m_file, copy, ec))
        return nullptr; // the linker may still have it open; the next poll tries again

    m_tried = stamp;
    std::string error;
    std::unique_ptr<SE::GameModule> module = SE::LoadGameModule(copy, error);
    if (!module)
        SE_LOG_ERROR("%s", error.c_str());
    return module;
}

void GameModuleReloader::Build()
{
    if (m_name.empty() || m_process)
        return;
    const std::string target = "-DTARGET=" + m_name;
    const char* args[] = { FOX_CMAKE, "-DCONFIG=" FOX_CONFIG, target.c_str(), "-P", FOX_BUILD_MODULE, nullptr };
    const SDL_PropertiesID properties = SDL_CreateProperties();
    SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args);
    SDL_SetNumberProperty(properties, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetBooleanProperty(properties, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
    m_process = SDL_CreateProcessWithProperties(properties);
    SDL_DestroyProperties(properties);
    if (m_process)
        SE_LOG_INFO("Building %s (%s)", m_name.c_str(), FOX_CONFIG);
    else
        SE_LOG_ERROR("Cannot run %s: %s", FOX_CMAKE, SDL_GetError());
}

void GameModuleReloader::ReadBuildOutput()
{
    // Before the output is read: what the process wrote before it ended is then all there.
    int exitCode = 0;
    const bool ended = SDL_WaitProcess(m_process, false, &exitCode);

    const auto logLine = [this] {
        if (!m_line.empty() && m_line.back() == '\r')
            m_line.pop_back();
        if (m_line.find("error") != std::string::npos || m_line.find("FAILED") != std::string::npos)
            SE_LOG_ERROR("%s", m_line.c_str());
        else if (!m_line.empty())
            SE_LOG_INFO("%s", m_line.c_str());
        m_line.clear();
    };
    SDL_IOStream* output = SDL_GetProcessOutput(m_process); // does not block
    char buffer[4096];
    while (const size_t count = SDL_ReadIO(output, buffer, sizeof(buffer)))
        for (size_t i = 0; i < count; ++i)
            if (buffer[i] == '\n')
                logLine();
            else
                m_line += buffer[i];
    if (!ended)
        return;
    logLine();
    SDL_DestroyProcess(m_process);
    m_process = nullptr;
    if (exitCode != 0)
        SE_LOG_ERROR("%s was not built; the editor keeps the one it has", m_name.c_str());
    else if (ReadStamp(m_file) == m_tried)
        SE_LOG_INFO("%s is up to date", m_name.c_str());
}

} // namespace Editor
