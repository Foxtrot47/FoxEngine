#include "Engine/Audio/AudioClip.h"

#include <cstring>
#include <fstream>

namespace SE {

namespace {

bool Fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t U32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

constexpr uint16_t k_formatPcm        = 1;
constexpr uint16_t k_formatExtensible = 0xFFFE;

} // namespace

bool ParseWav(const uint8_t* data, size_t size, AudioClip& out, std::string* error)
{
    if (size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0)
        return Fail(error, "not a RIFF/WAVE file");

    bool haveFormat = false;
    const uint8_t* pcm = nullptr;
    uint32_t pcmBytes = 0;
    for (size_t at = 12; at + 8 <= size;)
    {
        const uint8_t* chunk = data + at;
        const uint32_t chunkSize = U32(chunk + 4);
        const size_t body = at + 8;
        if (chunkSize > size - body)
            return Fail(error, "truncated chunk");
        if (std::memcmp(chunk, "fmt ", 4) == 0)
        {
            if (chunkSize < 16)
                return Fail(error, "fmt chunk too small");
            uint16_t format = U16(chunk + 8);
            if (format == k_formatExtensible && chunkSize >= 26)
                format = U16(chunk + 8 + 24); // first two bytes of the SubFormat GUID
            out.channels   = U16(chunk + 10);
            out.sampleRate = U32(chunk + 12);
            const uint16_t bits = U16(chunk + 22);
            if (format != k_formatPcm || bits != 16)
                return Fail(error, "only 16-bit PCM is supported");
            if (out.channels != 1 && out.channels != 2)
                return Fail(error, "only mono and stereo are supported");
            if (out.sampleRate == 0)
                return Fail(error, "sample rate is 0");
            haveFormat = true;
        }
        else if (std::memcmp(chunk, "data", 4) == 0)
        {
            pcm = chunk + 8;
            pcmBytes = chunkSize;
        }
        at = body + chunkSize + (chunkSize & 1); // chunks are word aligned
    }
    if (!haveFormat)
        return Fail(error, "missing fmt chunk");
    if (!pcm)
        return Fail(error, "missing data chunk");
    const size_t frameBytes = 2u * out.channels;
    const size_t frames = pcmBytes / frameBytes;
    if (frames == 0)
        return Fail(error, "no samples");
    out.samples.resize(frames * out.channels);
    std::memcpy(out.samples.data(), pcm, out.samples.size() * sizeof(int16_t));
    return true;
}

bool LoadWav(const std::string& path, AudioClip& out, std::string* error)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        return Fail(error, "cannot open " + path);
    const std::streamoff size = file.tellg();
    if (size < 0)
        return Fail(error, "cannot read " + path);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        return Fail(error, "cannot read " + path);
    std::string reason;
    if (!ParseWav(bytes.data(), bytes.size(), out, &reason))
        return Fail(error, path + ": " + reason);
    return true;
}

} // namespace SE
