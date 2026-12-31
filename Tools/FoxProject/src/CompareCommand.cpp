#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <vector>
#include <nlohmann/json.hpp>
#include <Engine/Assets/ImageFile.h>
#include "Common.h"

#include <FLIP.h>

namespace FoxProject {

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

bool ReadManifest(const fs::path& directory, json& out)
{
    std::ifstream file(directory / "capture.json");
    if (file)
        out = json::parse(file, nullptr, /*allow_exceptions=*/false);
    const auto isImage = [](const json& image) {
        if (!image.is_object() || !image.contains("name") || !image["name"].is_string())
            return false;
        const auto maxFlip = image.find("maxFlip");
        return maxFlip == image.end() || maxFlip->is_number();
    };
    if (file && out.is_object() && out.contains("format") && out["format"] == "FoxCaptureResult" && out.contains("images") &&
        out["images"].is_array() && std::all_of(out["images"].begin(), out["images"].end(), isImage))
        return true;
    std::fprintf(stderr, "FoxProject compare: %s has no complete capture (capture.json)\n",
                 directory.string().c_str());
    return false;
}

bool ReadBytes(const fs::path& path, std::vector<char>& out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    out.assign(std::istreambuf_iterator<char>(file), {});
    return true;
}

bool SameFile(const fs::path& a, const fs::path& b)
{
    std::vector<char> left, right;
    return ReadBytes(a, left) && ReadBytes(b, right) && left == right;
}

// PNG -> interleaved linear RGB floats, FLIP's input.
bool LoadLinear(const fs::path& path, std::vector<float>& out, int& width, int& height)
{
    SE::ImageRgba8 image;
    std::string error;
    if (!SE::LoadImageFile(path.string(), image, &error))
    {
        std::fprintf(stderr, "FoxProject compare: cannot read %s: %s\n", path.string().c_str(), error.c_str());
        return false;
    }
    float linear[256];
    for (int i = 0; i < 256; ++i)
        linear[i] = FLIP::color3::sRGBToLinearRGB(static_cast<float>(i) / 255.0f);
    width = static_cast<int>(image.width);
    height = static_cast<int>(image.height);
    out.resize(image.pixels.size() / 4 * 3);
    float* dst = out.data();
    for (size_t i = 0; i < image.pixels.size(); i += 4)
        for (size_t c = 0; c < 3; ++c)
            *dst++ = linear[image.pixels[i + c]];
    return true;
}

// Writes FLIP's magma-mapped error image next to the captured one.
void WriteErrorMap(const fs::path& path, const float* rgb, int width, int height)
{
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 255);
    for (size_t i = 0; i < pixels.size(); i += 4)
        for (size_t c = 0; c < 3; ++c)
            pixels[i + c] = static_cast<uint8_t>(std::clamp(*rgb++, 0.0f, 1.0f) * 255.0f + 0.5f);
    if (!SE::SavePng(path.string(), pixels.data(), static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                     static_cast<size_t>(width) * 4))
        std::fprintf(stderr, "FoxProject compare: cannot write %s\n", path.string().c_str());
}

} // namespace

int CommandCompare(ToolContext& context, const std::vector<std::string>& args)
{
    bool exact = false;
    std::vector<fs::path> directories;
    for (const std::string& arg : args)
    {
        if (arg == "--exact")
            exact = true;
        else if (StartsWith(arg, "--"))
            return UsageError("compare", "unknown option '" + arg + "'");
        else
            directories.push_back(context.invocationDirectory / arg);
    }
    if (directories.size() != 2)
        return UsageError("compare", "expected a reference and a captured directory");

    json reference, captured;
    if (!ReadManifest(directories[0], reference) || !ReadManifest(directories[1], captured))
        return k_exitFailure;

    size_t failures = 0;
    for (const json& image : reference["images"])
    {
        const std::string name = image.at("name").get<std::string>();
        const float maxFlip = exact ? 0.0f : image.value("maxFlip", 0.0f);
        const fs::path left = directories[0] / name, right = directories[1] / name;
        const auto file = [](fs::path path, const char* extension) { return path += extension; };
        const bool sameDisplay = SameFile(file(left, ".png"), file(right, ".png"));
        const bool sameHdr = SameFile(file(left, ".dds"), file(right, ".dds"));
        if (sameDisplay && (sameHdr || !exact))
        {
            std::printf("ok    %-32s identical%s\n", name.c_str(), sameHdr ? "" : " (HDR differs)");
            continue;
        }

        std::vector<float> a, b;
        int width = 0, height = 0, otherWidth = 0, otherHeight = 0;
        if (!LoadLinear(file(left, ".png"), a, width, height) ||
            !LoadLinear(file(right, ".png"), b, otherWidth, otherHeight))
        {
            ++failures;
            continue;
        }
        if (width != otherWidth || height != otherHeight)
        {
            std::printf("FAIL  %-32s sizes differ\n", name.c_str());
            ++failures;
            continue;
        }
        size_t differing = 0;
        for (size_t i = 0; i < a.size(); i += 3)
            differing += a[i] != b[i] || a[i + 1] != b[i + 1] || a[i + 2] != b[i + 2];
        FLIP::Parameters parameters;
        float mean = 0.0f;
        float* map = nullptr;
        FLIP::evaluate(a.data(), b.data(), width, height, /*useHDR=*/false, parameters,
                       /*applyMagmaMapToOutput=*/true, /*computeMeanFLIPError=*/true, mean, &map);
        const std::unique_ptr<float[]> ownedMap(map);
        const bool ok = !exact && mean <= maxFlip;
        std::printf("%s  %-32s FLIP %.5f (max %.5f), %.3f%% of pixels differ\n", ok ? "ok  " : "FAIL",
                    name.c_str(), mean, maxFlip,
                    300.0 * static_cast<double>(differing) / static_cast<double>(a.size()));
        if (!ok)
        {
            WriteErrorMap(file(right, ".flip.png"), map, width, height);
            ++failures;
        }
    }
    std::printf("compare: %zu image(s), %zu failure(s)\n", reference["images"].size(), failures);
    return failures == 0 ? k_exitSuccess : k_exitFailure;
}

} // namespace FoxProject
