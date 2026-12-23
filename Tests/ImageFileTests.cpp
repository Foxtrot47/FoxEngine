#include "Engine/Assets/ImageFile.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

using namespace SE;
namespace fs = std::filesystem;

namespace {
void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

std::string Write(const fs::path& path, const std::vector<uint8_t>& bytes)
{
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.string();
}
} // namespace

int main()
{
    // A non-ASCII directory: paths are UTF-8 on every platform.
    const fs::path directory = fs::temp_directory_path() / fs::u8path("fox_image_\xC3\xA9");
    fs::create_directories(directory);

    // 3x2 pixels in rows of 16 bytes: the padding must not reach the file.
    std::vector<uint8_t> padded(32, 0xEE);
    std::vector<uint8_t> tight;
    for (size_t y = 0; y < 2; ++y)
        for (size_t i = 0; i < 12; ++i)
        {
            padded[y * 16 + i] = static_cast<uint8_t>(y * 100 + i * 7);
            tight.push_back(padded[y * 16 + i]);
        }
    const std::string png = (directory / "a.png").string();
    Require(SavePng(png, padded.data(), 3, 2, 16), "PNG written");
    ImageRgba8 image;
    std::string error;
    Require(LoadImageFile(png, image, &error), error.c_str());
    Require(image.width == 3 && image.height == 2 && image.pixels == tight, "PNG keeps every byte, alpha included");

    // Uncompressed 24-bit TGA, bottom row first, BGR: one red pixel above one blue pixel.
    const std::string tga = Write(directory / "b.TGA", { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 2, 0, 24, 0,
                                                         255, 0, 0, 0, 0, 255 });
    Require(LoadImageFile(tga, image, &error), error.c_str());
    Require(image.pixels == std::vector<uint8_t>{ 255, 0, 0, 255, 0, 0, 255, 255 },
            "TGA loads top row first, as RGBA, opaque without alpha");

    // 24-bit BMP, bottom row first with rows padded to 4 bytes: green above blue.
    std::vector<uint8_t> bmp(62, 0);
    const uint8_t header[] = { 'B', 'M', 62, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 1, 0, 24 };
    std::copy(std::begin(header), std::end(header), bmp.begin());
    bmp[54] = 255;
    bmp[59] = 255;
    Require(LoadImageFile(Write(directory / "c.bmp", bmp), image, &error), error.c_str());
    Require(image.pixels == std::vector<uint8_t>{ 0, 255, 0, 255, 0, 0, 255, 255 }, "BMP loads top row first, as RGBA");

    // Runs in the source root. JPEG decoders may differ by a few levels.
    Require(LoadImageFile("Engine/Textures/Sky/Moon.jpg", image, &error), error.c_str());
    const size_t centre = (static_cast<size_t>(image.height / 2) * image.width + image.width / 2) * 4;
    const int expected[] = { 97, 95, 98, 255 };
    Require(image.width == 2048 && image.height == 1024, "JPEG size");
    for (size_t c = 0; c < 4; ++c)
        Require(std::abs(image.pixels[centre + c] - expected[c]) <= 4, "JPEG centre pixel");

    // A tiny file that claims 65535x65535 pixels.
    Require(!LoadImageFile(Write(directory / "huge.tga", { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 24, 0 }),
                           image, &error), "oversized dimensions are rejected");
    std::vector<uint8_t> encoded;
    Require(!EncodePng(padded.data(), 0, 2, 16, encoded) && !EncodePng(padded.data(), 3, 2, 8, encoded) &&
                !EncodePng(padded.data(), 32768, 32768, 32768 * 4, encoded),
            "empty, overlapping and overflowing images are not encoded");
    Require(!LoadImageFile(Write(directory / "bad.png", { 1, 2, 3 }), image, &error) && !error.empty(), "garbage is an error");
    Require(!LoadImageFile(Write(directory / "empty.png", {}), image, &error), "an empty file is an error");
    Require(!LoadImageFile((directory / "missing.png").string(), image, &error), "a missing file is an error");
    Require(!SavePng((directory / "no_such_dir" / "c.png").string(), padded.data(), 3, 2, 16), "an unwritable path is reported");

    fs::remove_all(directory);
    std::puts("ImageFileTests passed");
    return 0;
}
