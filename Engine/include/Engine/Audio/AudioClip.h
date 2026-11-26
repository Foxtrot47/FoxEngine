#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace SE {

// Decoded 16-bit PCM sound, interleaved when stereo.
struct AudioClip
{
    uint32_t             sampleRate = 0;
    uint16_t             channels   = 0; // 1 or 2
    std::vector<int16_t> samples;

    uint32_t FrameCount() const { return channels ? static_cast<uint32_t>(samples.size() / channels) : 0; }
};

// RIFF/WAVE with a 16-bit PCM (or WAVE_FORMAT_EXTENSIBLE PCM) mono or stereo
// stream; other chunks are skipped.
bool ParseWav(const uint8_t* data, size_t size, AudioClip& out, std::string* error = nullptr);
bool LoadWav(const std::string& path, AudioClip& out, std::string* error = nullptr);

} // namespace SE
