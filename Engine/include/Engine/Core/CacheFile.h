#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace SE {

// FNV-1a.
uint64_t HashBytes(const void* data, size_t size);
bool ReadWholeFile(const std::filesystem::path& path, std::string& bytes);

// Files a run writes for the next one. A damaged file reads as missing, and a reader never
// sees a half-written one. Failing to write only costs the next run time, so it is not an error.
bool ReadCacheFile(const std::filesystem::path& path, std::string& payload);
void WriteCacheFile(const std::filesystem::path& path, const std::string& payload);

} // namespace SE
