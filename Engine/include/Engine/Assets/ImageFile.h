#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace SE {

// Tightly packed 8-bit RGBA, top row first.
struct ImageRgba8
{
    uint32_t             width  = 0;
    uint32_t             height = 0;
    std::vector<uint8_t> pixels;
};

// PNG, JPEG, TGA or BMP. Files without alpha load opaque; samples are not
// converted between colour spaces.
bool LoadImageFile(const std::string& path, ImageRgba8& out, std::string* error = nullptr);

bool EncodePng(const uint8_t* rgba, uint32_t width, uint32_t height, size_t rowPitch, std::vector<uint8_t>& out);
bool SavePng(const std::string& path, const uint8_t* rgba, uint32_t width, uint32_t height, size_t rowPitch);

} // namespace SE
