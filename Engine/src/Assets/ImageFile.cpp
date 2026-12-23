#include "Engine/Assets/ImageFile.h"

#include <climits>
#include <filesystem>
#include <fstream>
#include <memory>

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_TGA
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_FAILURE_USERMSG
#define STBI_MAX_DIMENSIONS 16384 // the largest texture the renderer creates
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace SE {

bool LoadImageFile(const std::string& path, ImageRgba8& out, std::string* error)
{
    const auto fail = [&](const char* reason) {
        if (error) *error = reason;
        return false;
    };
    std::ifstream file(std::filesystem::path(path), std::ios::binary | std::ios::ate);
    if (!file)
        return fail("cannot open the file");
    const std::streamoff size = file.tellg();
    if (size <= 0 || size > INT_MAX)
        return fail("empty or larger than 2 GB");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size))
        return fail("cannot read the file");

    int width = 0, height = 0, channels = 0;
    const std::unique_ptr<stbi_uc, void (*)(void*)> pixels(
        stbi_load_from_memory(bytes.data(), static_cast<int>(size), &width, &height, &channels, 4), stbi_image_free);
    if (!pixels)
        return fail(stbi_failure_reason());
    out.width  = static_cast<uint32_t>(width);
    out.height = static_cast<uint32_t>(height);
    out.pixels.assign(pixels.get(), pixels.get() + static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    return true;
}

bool EncodePng(const uint8_t* rgba, uint32_t width, uint32_t height, size_t rowPitch, std::vector<uint8_t>& out)
{
    out.clear();
    // stb sizes its buffers in 32-bit ints without checking.
    const uint64_t rowBytes = static_cast<uint64_t>(width) * 4;
    if (width == 0 || height == 0 || rowPitch < rowBytes || rowPitch > INT_MAX || (rowBytes + 1) * height > INT_MAX / 2)
        return false;
    const auto append = [](void* context, void* data, int size) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        static_cast<std::vector<uint8_t>*>(context)->insert(static_cast<std::vector<uint8_t>*>(context)->end(),
                                                            bytes, bytes + size);
    };
    return stbi_write_png_to_func(append, &out, static_cast<int>(width), static_cast<int>(height), 4, rgba,
                                  static_cast<int>(rowPitch)) != 0 && !out.empty();
}

bool SavePng(const std::string& path, const uint8_t* rgba, uint32_t width, uint32_t height, size_t rowPitch)
{
    std::vector<uint8_t> png;
    if (!EncodePng(rgba, width, height, rowPitch, png))
        return false;
    std::ofstream file(std::filesystem::path(path), std::ios::binary);
    file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(file.flush());
}

} // namespace SE
