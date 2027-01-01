#include "Engine/Core/CacheFile.h"
#include "Engine/Core/Logger.h"
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>

namespace SE {

namespace fs = std::filesystem;

uint64_t HashBytes(const void* data, size_t size)
{
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= static_cast<const uint8_t*>(data)[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

bool ReadWholeFile(const fs::path& path, std::string& bytes)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(in), {});
    return !in.bad();
}

bool ReadCacheFile(const fs::path& path, std::string& payload)
{
    uint64_t expected = 0;
    if (!ReadWholeFile(path, payload) || payload.size() < sizeof(expected))
        return false;
    std::memcpy(&expected, payload.data(), sizeof(expected));
    payload.erase(0, sizeof(expected));
    return HashBytes(payload.data(), payload.size()) == expected;
}

void WriteCacheFile(const fs::path& path, const std::string& payload)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    fs::path temp = path;
    temp += "." + std::to_string(std::random_device()()) + ".tmp";
    const uint64_t hash = HashBytes(payload.data(), payload.size());
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(&hash), sizeof(hash));
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out.close();
    if (out)
        fs::rename(temp, path, ec); // on Windows this fails while another process reads the file
    if (!out || ec)
    {
        SE_LOG_WARN("Cache: cannot write %s", path.u8string().c_str());
        fs::remove(temp, ec);
    }
}

} // namespace SE
