#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

namespace SE {

enum class LogLevel { Debug, Info, Warning, Error, Fatal };

// Receives every formatted log message. Sinks run on the logging thread
// (level loading logs from workers) under the logger lock, so they must be
// quick and must not log themselves.
using LogSink   = std::function<void(LogLevel level, const char* file, int line, const char* message)>;
using LogSinkId = uint32_t;

class Logger
{
public:
    static Logger& Get();

    void Initialize(const char* logFilePath = nullptr);
    void Shutdown();
#if defined(__GNUC__)
    __attribute__((format(printf, 5, 6)))
#endif
    void Log(LogLevel level, const char* file, int line, const char* fmt, ...);

    LogSinkId AddSink(LogSink sink);
    void      RemoveSink(LogSinkId id);

private:
    Logger() = default;
    void Write(LogLevel level, const char* file, int line, const char* message);

    std::recursive_mutex m_mutex;
    FILE* m_logFile = nullptr;
#ifdef _WIN32
    bool  m_hasConsole = false;
#endif
    std::vector<std::pair<LogSinkId, LogSink>> m_sinks;
    LogSinkId m_nextSinkId = 1;
};

// The file name of a __FILE__ path, for readable log lines.
constexpr const char* LogFileName(const char* path)
{
    const char* name = path;
    for (; *path; ++path)
        if (*path == '/' || *path == '\\')
            name = path + 1;
    return name;
}

} // namespace SE

#define SE_LOG(level, fmt, ...)  ::SE::Logger::Get().Log(level, ::SE::LogFileName(__FILE__), __LINE__, fmt, ##__VA_ARGS__)
#define SE_LOG_DEBUG(fmt, ...)   SE_LOG(::SE::LogLevel::Debug,   fmt, ##__VA_ARGS__)
#define SE_LOG_INFO(fmt, ...)    SE_LOG(::SE::LogLevel::Info,    fmt, ##__VA_ARGS__)
#define SE_LOG_WARN(fmt, ...)    SE_LOG(::SE::LogLevel::Warning, fmt, ##__VA_ARGS__)
#define SE_LOG_ERROR(fmt, ...)   SE_LOG(::SE::LogLevel::Error,   fmt, ##__VA_ARGS__)
#define SE_LOG_FATAL(fmt, ...)   SE_LOG(::SE::LogLevel::Fatal,   fmt, ##__VA_ARGS__)
