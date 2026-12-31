#include "TextureCommand.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <string_view>
#include <system_error>
#include <thread>
#include <DirectXTex.h>
#include "Engine/Assets/ImageFile.h"

namespace fs = std::filesystem;
using namespace DirectX;

namespace {

struct Options
{
    fs::path    output;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; // unknown: chosen from the file name
    size_t      width = 0;                    // 0: the source's size
    size_t      height = 0;
    float       coverageCutoff = -1.0f;       // negative: off
    bool        force = false;
};

struct NamedFormat
{
    const char* name;
    DXGI_FORMAT format;
};

constexpr NamedFormat k_formats[] = {
    { "BC1_UNORM", DXGI_FORMAT_BC1_UNORM }, { "BC1_UNORM_SRGB", DXGI_FORMAT_BC1_UNORM_SRGB },
    { "BC3_UNORM", DXGI_FORMAT_BC3_UNORM }, { "BC3_UNORM_SRGB", DXGI_FORMAT_BC3_UNORM_SRGB },
    { "BC4_UNORM", DXGI_FORMAT_BC4_UNORM }, { "BC5_UNORM", DXGI_FORMAT_BC5_UNORM },
    { "BC6H_UF16", DXGI_FORMAT_BC6H_UF16 }, { "BC7_UNORM", DXGI_FORMAT_BC7_UNORM },
    { "BC7_UNORM_SRGB", DXGI_FORMAT_BC7_UNORM_SRGB },
};

void PrintUsage()
{
    std::printf(
        "Usage: FoxCook texture --out <dir> [options] <image-or-directory>...\n"
        "\n"
        "Writes <name>.dds, block-compressed with a full mip chain. Reads PNG, JPEG, TGA,\n"
        "BMP, HDR and DDS. A directory is searched for everything but DDS, its structure is\n"
        "kept, and files whose DDS is newer are skipped.\n"
        "\n"
        "  --format <name>        BC1_UNORM, BC3_UNORM, BC4_UNORM, BC5_UNORM, BC6H_UF16, BC7_UNORM;\n"
        "                         BC1, BC3 and BC7 also with _SRGB (default: from the file name)\n"
        "  --size <w>x<h>         resize first\n"
        "  --keep-coverage <a>    scale the mips' alpha so that as much passes the cutoff <a>\n"
        "  --force                convert files that are already up to date\n");
}

std::string ToLower(std::string text)
{
    for (char& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

DXGI_FORMAT FormatFromName(const fs::path& path)
{
    if (ToLower(path.extension().string()) == ".hdr")
        return DXGI_FORMAT_BC6H_UF16;
    const std::string name = ToLower(path.stem().string());
    const auto has = [&](std::initializer_list<const char*> words) {
        return std::any_of(words.begin(), words.end(),
                           [&](const char* word) { return name.find(word) != std::string::npos; });
    };
    const auto endsWith = [&](std::string_view suffix) {
        return name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    // Colour maps stay RGBA even when the name contains a channel keyword (tex_Metal_galv_1_Alb).
    const std::string shorter = name.substr(0, name.empty() ? 0 : name.size() - 1);
    const bool albedoSuffix = endsWith("_alb") ||
        (shorter.size() >= 4 && shorter.compare(shorter.size() - 4, 4, "_alb") == 0 && std::isalpha(static_cast<unsigned char>(name.back())));
    if (has({ "basecolor", "albedo", "diffuse" }) || albedoSuffix)
        return DXGI_FORMAT_BC3_UNORM;
    if (has({ "normal", "_nrm" }) || endsWith("_n"))
        return DXGI_FORMAT_BC3_UNORM;
    if (has({ "roughness", "_rough", "metallic", "_metal", "opacity", "_alpha", "_mask", "specular", "_spec", "ao",
              "_occlusion", "ambientocclusion" }))
        return DXGI_FORMAT_BC4_UNORM;
    return DXGI_FORMAT_BC3_UNORM;
}

bool Load(const fs::path& path, ScratchImage& image, std::string& error)
{
    const std::string extension = ToLower(path.extension().string());
    HRESULT hr = S_OK;
    if (extension == ".dds")
        hr = LoadFromDDSFile(path.wstring().c_str(), DDS_FLAGS_NONE, nullptr, image);
    else if (extension == ".hdr")
        hr = LoadFromHDRFile(path.wstring().c_str(), nullptr, image);
    else
    {
        SE::ImageRgba8 decoded;
        if (!SE::LoadImageFile(path.string(), decoded, &error))
            return false;
        hr = image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, decoded.width, decoded.height, 1, 1);
        if (SUCCEEDED(hr))
        {
            const Image& target = *image.GetImage(0, 0, 0);
            const size_t rowBytes = static_cast<size_t>(decoded.width) * 4;
            for (size_t y = 0; y < decoded.height; ++y)
                std::memcpy(target.pixels + y * target.rowPitch, decoded.pixels.data() + y * rowBytes, rowBytes);
        }
    }
    if (FAILED(hr))
        error = "cannot be read";
    return SUCCEEDED(hr);
}

// DirectXTex's encoders run on one thread, so strips of block rows are compressed in parallel.
bool CompressParallel(ScratchImage& source, DXGI_FORMAT format, ScratchImage& output)
{
    // The colour space is only a label here: both sides are treated as linear, which keeps the values.
    TexMetadata metadata = source.GetMetadata();
    if (!source.OverrideFormat(MakeLinear(metadata.format)))
        return false;
    metadata.format = MakeLinear(format);
    if (FAILED(output.Initialize(metadata)))
        return false;

    constexpr size_t k_stripRows = 16; // pixels, a multiple of the block height
    struct Strip { const Image* source; const Image* target; size_t y; };
    std::vector<Strip> strips;
    for (size_t i = 0; i < source.GetImageCount(); ++i)
        for (size_t y = 0; y < source.GetImages()[i].height; y += k_stripRows)
            strips.push_back({ &source.GetImages()[i], &output.GetImages()[i], y });

    std::atomic<size_t> cursor { 0 };
    std::atomic<bool> succeeded { true };
    const auto work = [&] {
        for (size_t index; (index = cursor.fetch_add(1)) < strips.size();)
        {
            const Strip& strip = strips[index];
            Image part = *strip.source;
            part.height = (std::min)(k_stripRows, strip.source->height - strip.y);
            part.slicePitch = part.rowPitch * part.height;
            part.pixels += strip.y * part.rowPitch;
            ScratchImage blocks;
            if (FAILED(Compress(part, metadata.format, TEX_COMPRESS_BC7_QUICK, TEX_THRESHOLD_DEFAULT, blocks)))
            {
                succeeded = false;
                return;
            }
            std::memcpy(strip.target->pixels + strip.y / 4 * strip.target->rowPitch, blocks.GetPixels(),
                        blocks.GetPixelsSize());
        }
    };
    std::vector<std::thread> workers;
    const size_t count = (std::min<size_t>)((std::max)(1u, std::thread::hardware_concurrency()), strips.size());
    for (size_t i = 1; i < count; ++i)
        workers.emplace_back(work);
    work();
    for (std::thread& worker : workers)
        worker.join();
    return succeeded && output.OverrideFormat(format);
}

bool Convert(const fs::path& input, const fs::path& output, DXGI_FORMAT format, const Options& options, std::string& error)
{
    ScratchImage image;
    if (!Load(input, image, error))
        return false;
    if (image.GetMetadata().IsVolumemap())
    {
        error = "volume textures are not supported";
        return false;
    }
    const auto replace = [&](HRESULT hr, ScratchImage& next, const char* what) {
        if (FAILED(hr))
        {
            error = what;
            return false;
        }
        image = std::move(next);
        return true;
    };
    ScratchImage next;
    if (IsCompressed(image.GetMetadata().format) &&
        !replace(Decompress(image.GetImages(), image.GetImageCount(), image.GetMetadata(), DXGI_FORMAT_UNKNOWN, next),
                 next, "cannot be decompressed"))
        return false;

    // Without WIC the result is the same on every platform.
    if (options.width != 0 && (options.width != image.GetMetadata().width || options.height != image.GetMetadata().height) &&
        !replace(Resize(image.GetImages(), image.GetImageCount(), image.GetMetadata(), options.width, options.height,
                        TEX_FILTER_TRIANGLE | TEX_FILTER_FORCE_NON_WIC, next),
                 next, "cannot be resized"))
        return false;

    const auto powerOfTwo = [](size_t value) { return (value & (value - 1)) == 0; };
    const TexMetadata& size = image.GetMetadata();
    if (size.width > 1 || size.height > 1)
    {
        const TEX_FILTER_FLAGS filter = powerOfTwo(size.width) && powerOfTwo(size.height) ? TEX_FILTER_BOX : TEX_FILTER_TRIANGLE;
        // Only the top mip is used, so a source's own chain is rebuilt.
        ScratchImage top;
        TexMetadata topMetadata = size;
        topMetadata.mipLevels = 1;
        if (FAILED(top.Initialize(topMetadata)))
        {
            error = "out of memory";
            return false;
        }
        for (size_t item = 0; item < size.arraySize; ++item)
        {
            const Image& from = *image.GetImage(0, item, 0);
            std::memcpy(top.GetImage(0, item, 0)->pixels, from.pixels, from.slicePitch);
        }
        if (!replace(GenerateMipMaps(top.GetImages(), top.GetImageCount(), topMetadata, filter | TEX_FILTER_FORCE_NON_WIC, 0, next),
                     next, "cannot build mips"))
            return false;
    }
    if (options.coverageCutoff >= 0.0f)
    {
        if (FAILED(next.Initialize(image.GetMetadata())))
        {
            error = "out of memory";
            return false;
        }
        for (size_t item = 0; item < image.GetMetadata().arraySize; ++item)
            if (FAILED(ScaleMipMapsAlphaForCoverage(image.GetImages(), image.GetImageCount(), image.GetMetadata(), item,
                                                    options.coverageCutoff, next)))
            {
                error = "cannot keep the alpha coverage";
                return false;
            }
        image = std::move(next);
    }

    ScratchImage compressed;
    if (!CompressParallel(image, format, compressed))
    {
        error = "cannot be compressed";
        return false;
    }
    std::error_code ec;
    fs::create_directories(output.parent_path(), ec);
    if (FAILED(SaveToDDSFile(compressed.GetImages(), compressed.GetImageCount(), compressed.GetMetadata(), DDS_FLAGS_NONE,
                             output.wstring().c_str())))
    {
        error = "cannot write " + output.generic_string();
        return false;
    }
    return true;
}

int UsageError(const std::string& message)
{
    std::fprintf(stderr, "FoxCook texture: %s\n\n", message.c_str());
    PrintUsage();
    return 1;
}

} // namespace

int CommandTexture(const std::vector<std::string>& args)
{
    Options options;
    std::vector<fs::path> inputs;
    for (size_t i = 0; i < args.size(); ++i)
    {
        const std::string& arg = args[i];
        if (arg == "--help" || arg == "-h")
        {
            PrintUsage();
            return 0;
        }
        if (arg == "--force")
        {
            options.force = true;
            continue;
        }
        if (arg.empty() || arg[0] != '-')
        {
            inputs.emplace_back(arg);
            continue;
        }
        if (arg != "--out" && arg != "--format" && arg != "--size" && arg != "--keep-coverage")
            return UsageError("unknown option '" + arg + "'");
        if (i + 1 >= args.size())
            return UsageError(arg + " expects a value");
        const std::string& value = args[++i];
        if (arg == "--out")
            options.output = value;
        else if (arg == "--format")
        {
            const auto found = std::find_if(std::begin(k_formats), std::end(k_formats),
                                            [&](const NamedFormat& format) { return value == format.name; });
            if (found == std::end(k_formats))
                return UsageError("unknown format '" + value + "'");
            options.format = found->format;
        }
        else if (arg == "--size")
        {
            char* end = nullptr;
            const unsigned long width = std::strtoul(value.c_str(), &end, 10);
            const unsigned long height = *end == 'x' ? std::strtoul(end + 1, &end, 10) : 0;
            if (*end != '\0' || width == 0 || height == 0 || width > 16384 || height > 16384)
                return UsageError("--size expects <width>x<height>, each 1 to 16384");
            options.width = width;
            options.height = height;
        }
        else
        {
            char* end = nullptr;
            options.coverageCutoff = std::strtof(value.c_str(), &end);
            if (end == value.c_str() || *end != '\0' || !(options.coverageCutoff >= 0.0f && options.coverageCutoff <= 1.0f))
                return UsageError("--keep-coverage expects 0 to 1");
        }
    }
    if (options.output.empty())
        return UsageError("--out is required");
    if (inputs.empty())
        return UsageError("no input");

    size_t converted = 0, upToDate = 0, failed = 0;
    const auto fail = [&](const fs::path& path, const std::string& error) {
        std::fprintf(stderr, "[failed]     %s: %s\n", path.generic_string().c_str(), error.c_str());
        ++failed;
    };
    const auto convert = [&](const fs::path& input, const fs::path& output, bool skipNewer) {
        std::error_code sourceError, targetError;
        const fs::file_time_type sourceTime = fs::last_write_time(input, sourceError);
        const fs::file_time_type targetTime = fs::last_write_time(output, targetError);
        if (skipNewer && !options.force && !sourceError && !targetError && targetTime >= sourceTime)
        {
            ++upToDate;
            return;
        }
        const DXGI_FORMAT format = options.format != DXGI_FORMAT_UNKNOWN ? options.format : FormatFromName(input);
        std::string error;
        if (!Convert(input, output, format, options, error))
            return fail(input, error);
        std::printf("[converted]  %s -> %s\n", input.generic_string().c_str(), output.generic_string().c_str());
        ++converted;
    };
    for (const fs::path& input : inputs)
    {
        std::error_code ec;
        if (!fs::is_directory(input, ec))
        {
            convert(input, options.output / input.filename().replace_extension(".dds"), false);
            continue;
        }
        std::vector<fs::path> files;
        for (fs::recursive_directory_iterator it(input, ec), end; !ec && it != end; it.increment(ec))
        {
            const std::string extension = ToLower(it->path().extension().string());
            std::error_code unreadable;
            if (it->is_regular_file(unreadable) && (extension == ".png" || extension == ".jpg" || extension == ".jpeg" ||
                                          extension == ".tga" || extension == ".bmp" || extension == ".hdr"))
                files.push_back(it->path());
        }
        if (ec)
            fail(input, ec.message());
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files)
            convert(file, options.output / file.lexically_relative(input).replace_extension(".dds"), true);
    }
    std::printf("FoxCook: %zu converted, %zu up to date, %zu failed\n", converted, upToDate, failed);
    return failed > 0 ? 1 : 0;
}
