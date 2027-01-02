#include "Engine/Renderer/Texture2D.h"
#include <DirectXTex.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include "Engine/Assets/ImageFile.h"

namespace SE {
namespace {

Rhi::Format FromDxgi(DXGI_FORMAT format)
{
    using Rhi::Format;
    switch (format)
    {
    case DXGI_FORMAT_R8_UNORM:            return Format::R8_UNorm;
    case DXGI_FORMAT_R8G8_UNORM:          return Format::RG8_UNorm;
    case DXGI_FORMAT_R8G8B8A8_UNORM:      return Format::RGBA8_UNorm;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return Format::RGBA8_UNorm_sRGB;
    case DXGI_FORMAT_B8G8R8A8_UNORM:      return Format::BGRA8_UNorm;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return Format::BGRA8_UNorm_sRGB;
    case DXGI_FORMAT_R16_UNORM:           return Format::R16_UNorm;
    case DXGI_FORMAT_R16_FLOAT:           return Format::R16_Float;
    case DXGI_FORMAT_R16G16_FLOAT:        return Format::RG16_Float;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:  return Format::RGBA16_Float;
    case DXGI_FORMAT_R32_FLOAT:           return Format::R32_Float;
    case DXGI_FORMAT_R32G32_FLOAT:        return Format::RG32_Float;
    case DXGI_FORMAT_R32G32B32A32_FLOAT:  return Format::RGBA32_Float;
    case DXGI_FORMAT_BC1_UNORM:           return Format::BC1_UNorm;
    case DXGI_FORMAT_BC1_UNORM_SRGB:      return Format::BC1_UNorm_sRGB;
    case DXGI_FORMAT_BC2_UNORM:           return Format::BC2_UNorm;
    case DXGI_FORMAT_BC2_UNORM_SRGB:      return Format::BC2_UNorm_sRGB;
    case DXGI_FORMAT_BC3_UNORM:           return Format::BC3_UNorm;
    case DXGI_FORMAT_BC3_UNORM_SRGB:      return Format::BC3_UNorm_sRGB;
    case DXGI_FORMAT_BC4_UNORM:           return Format::BC4_UNorm;
    case DXGI_FORMAT_BC5_UNORM:           return Format::BC5_UNorm;
    case DXGI_FORMAT_BC6H_UF16:           return Format::BC6H_UFloat;
    case DXGI_FORMAT_BC7_UNORM:           return Format::BC7_UNorm;
    case DXGI_FORMAT_BC7_UNORM_SRGB:      return Format::BC7_UNorm_sRGB;
    default:                              return Format::Unknown;
    }
}

// FNV-1a over words: byte by byte would take longer than reading the file.
uint64_t Mix(uint64_t hash, uint64_t value)
{
    hash = (hash ^ value) * 1099511628211ull;
    return hash ^ hash >> 32;
}

uint64_t HashContent(const TextureSourceData& source)
{
    uint64_t hash = 14695981039346656037ull;
    for (const uint64_t value : { uint64_t(source.width), uint64_t(source.height), uint64_t(source.mipLevels),
                                  uint64_t(source.arraySize), uint64_t(source.format), uint64_t(source.cubeMap),
                                  uint64_t(source.hasAlpha), uint64_t(source.reduced) })
        hash = Mix(hash, value);
    for (const TextureSubresourceData& subresource : source.subresources)
    {
        const std::vector<uint8_t>& bytes = subresource.bytes;
        for (size_t i = 0; i < bytes.size(); i += sizeof(uint64_t))
        {
            uint64_t word = 0;
            std::memcpy(&word, bytes.data() + i, (std::min)(sizeof(word), bytes.size() - i));
            hash = Mix(hash, word);
        }
    }
    return hash;
}

// Mips to leave out so that the largest one fits maxSize. Compressed textures start with whole blocks.
size_t SkippedMips(const DirectX::TexMetadata& meta, uint32_t maxSize)
{
    if (maxSize == 0 || meta.arraySize > 1)
        return 0;
    const size_t block = DirectX::IsCompressed(meta.format) ? 4 : 1;
    size_t skip = 0;
    while ((std::max)(meta.width, meta.height) >> skip > maxSize && skip + 1 < meta.mipLevels &&
           (meta.width >> (skip + 1)) % block == 0 && (meta.height >> (skip + 1)) % block == 0)
        ++skip;
    return skip;
}

bool CopyScratch(const DirectX::ScratchImage& image, const std::string& path, uint32_t maxSize, TextureSourceData& output)
{
    const auto& meta = image.GetMetadata();
    const size_t skip = SkippedMips(meta, maxSize);
    output = {};
    output.name = path;
    output.reduced = skip > 0;
    output.width = (std::max)(1u, static_cast<uint32_t>(meta.width >> skip));
    output.height = (std::max)(1u, static_cast<uint32_t>(meta.height >> skip));
    output.mipLevels = static_cast<uint32_t>(meta.mipLevels - skip);
    output.arraySize = static_cast<uint32_t>(meta.arraySize);
    output.format = FromDxgi(meta.format);
    output.cubeMap = meta.IsCubemap();
    output.hasAlpha = DirectX::HasAlpha(meta.format) ||
                      meta.format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                      meta.format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    output.subresources.reserve(image.GetImageCount() - skip);
    for (size_t i = skip; i < image.GetImageCount(); ++i)
    {
        const DirectX::Image& src = image.GetImages()[i];
        TextureSubresourceData dst;
        dst.rowPitch = static_cast<uint32_t>(src.rowPitch);
        dst.slicePitch = static_cast<uint32_t>(src.slicePitch);
        dst.bytes.assign(src.pixels, src.pixels + src.slicePitch);
        output.subresources.push_back(std::move(dst));
    }
    return !output.subresources.empty() && output.format != Rhi::Format::Unknown;
}

bool DecodeImage(const std::string& path, TextureSourceData& output, TextureDecodeMode mode, std::string* error,
                 uint32_t maxSize)
{
    using namespace DirectX;
    ScratchImage image;
    TexMetadata meta = {};
    const std::wstring file = std::filesystem::path(path).wstring();
    std::string extension = std::filesystem::path(path).extension().string();
    for (char& c : extension)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool dds = extension == ".dds";
    const bool hdr = extension == ".hdr";
    HRESULT hr = E_FAIL;
    if (dds)      hr = LoadFromDDSFile(file.c_str(), DDS_FLAGS_NONE, &meta, image);
    else if (hdr) hr = LoadFromHDRFile(file.c_str(), &meta, image);
    else
    {
        ImageRgba8 decoded;
        if (!LoadImageFile(path, decoded, error)) return false;
        hr = image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, decoded.width, decoded.height, 1, 1);
        if (SUCCEEDED(hr))
        {
            const Image& target = *image.GetImage(0, 0, 0);
            const size_t rowBytes = static_cast<size_t>(decoded.width) * 4;
            for (size_t y = 0; y < decoded.height; ++y)
                std::memcpy(target.pixels + y * target.rowPitch, decoded.pixels.data() + y * rowBytes, rowBytes);
            meta = image.GetMetadata();
        }
    }
    if (FAILED(hr))
    {
        if (error) *error = "decode failed (HRESULT " + std::to_string(static_cast<unsigned>(hr)) + ")";
        return false;
    }

    if (mode == TextureDecodeMode::Environment && IsCompressed(meta.format))
    {
        ScratchImage decompressed;
        hr = Decompress(image.GetImages(), image.GetImageCount(), meta,
                        DXGI_FORMAT_R16G16B16A16_FLOAT, decompressed);
        if (FAILED(hr))
        {
            if (error) *error = "environment decompression failed";
            return false;
        }
        image = std::move(decompressed);
    }

    // Compressed textures start with whole blocks; tiny ones (1x1 flat normals) cost nothing
    // uncompressed. Signed BC variants have no GPU format here.
    if (IsCompressed(image.GetMetadata().format) &&
        (image.GetMetadata().width % 4 || image.GetMetadata().height % 4 ||
         FromDxgi(image.GetMetadata().format) == Rhi::Format::Unknown))
    {
        ScratchImage decompressed;
        if (FAILED(Decompress(image.GetImages(), image.GetImageCount(), image.GetMetadata(), DXGI_FORMAT_UNKNOWN,
                              decompressed)))
        {
            if (error) *error = "decompression failed";
            return false;
        }
        image = std::move(decompressed);
    }

    if (image.GetMetadata().mipLevels == 1)
    {
        ScratchImage mipped;
        // Without WIC the mips are the same on every platform.
        const TEX_FILTER_FLAGS flags = TEX_FILTER_FORCE_NON_WIC |
            ((mode == TextureDecodeMode::Environment && !dds && !hdr)
                ? (TEX_FILTER_LINEAR | TEX_FILTER_SRGB)
                : TEX_FILTER_LINEAR);
        hr = GenerateMipMaps(image.GetImages(), image.GetImageCount(), image.GetMetadata(),
                             flags, 0, mipped);
        if (SUCCEEDED(hr)) image = std::move(mipped);
    }
    const bool hadAlpha = DirectX::HasAlpha(image.GetMetadata().format) || image.GetMetadata().format == DXGI_FORMAT_R8G8B8A8_UNORM;
    // Anything the GPU formats do not cover (BGRX, 16-bit colour, RGB9E5, ...) is widened.
    if (FromDxgi(image.GetMetadata().format) == Rhi::Format::Unknown)
    {
        const DXGI_FORMAT format = image.GetMetadata().format;
        const FORMAT_TYPE type = FormatDataType(format);
        const DXGI_FORMAT wide = BitsPerColor(format) > 16 ? DXGI_FORMAT_R32G32B32A32_FLOAT
                                 : BitsPerColor(format) > 8 || type == FORMAT_TYPE_FLOAT || type == FORMAT_TYPE_SNORM
                                     ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                     : IsSRGB(format) ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        ScratchImage converted;
        if (FAILED(Convert(image.GetImages(), image.GetImageCount(), image.GetMetadata(), wide,
                           TEX_FILTER_FORCE_NON_WIC, TEX_THRESHOLD_DEFAULT, converted)))
        {
            if (error) *error = "unsupported pixel format";
            return false;
        }
        image = std::move(converted);
        if (!CopyScratch(image, path, maxSize, output)) return false;
        output.hasAlpha = hadAlpha;
        return true;
    }
    return CopyScratch(image, path, maxSize, output);
}

Rhi::TexturePtr Create(Rhi::Device& device, const TextureSourceData& source)
{
    if (source.subresources.empty()) return nullptr;
    Rhi::TextureDesc desc;
    desc.width     = source.width;
    desc.height    = source.height;
    desc.mipLevels = source.mipLevels;
    desc.layers    = source.arraySize;
    desc.format    = source.format;
    desc.cube      = source.cubeMap;
    desc.name      = source.name.empty() ? "texture" : source.name;
    std::vector<Rhi::TextureData> data;
    data.reserve(source.subresources.size());
    for (const TextureSubresourceData& subresource : source.subresources)
        data.push_back({ subresource.bytes.data(), subresource.rowPitch, subresource.slicePitch });
    return device.CreateTexture(desc, data);
}

} // namespace

bool Texture2D::Decode(const std::string& path, TextureSourceData& output, TextureDecodeMode mode,
                       std::string* error, uint32_t maxSize)
{
    if (!DecodeImage(path, output, mode, error, maxSize))
        return false;
    output.contentHash = HashContent(output);
    return true;
}

bool Texture2D::Upload(Rhi::Device& device, const TextureSourceData& source)
{
    m_texture = Create(device, source);
    m_fullSize = nullptr;
    m_path = source.name;
    m_width = source.width;
    m_height = source.height;
    m_hasAlpha = source.hasAlpha;
    m_reduced = source.reduced;
    return IsValid();
}

void Texture2D::UploadFullSize(Rhi::Device& device, const TextureSourceData& source)
{
    m_fullSize = Create(device, source);
    if (!m_fullSize)
        m_fullSize = m_texture; // not asked for again
}

bool Texture2D::CreateFromMemory(Rhi::Device& device, const uint8_t* rgba, uint32_t width, uint32_t height)
{
    if (!CreateRgba8(device, width, height, { { rgba, width * 4, width * height * 4 } }))
        return false;
    if (m_texture->Desc().mipLevels > 1)
        device.Commands().GenerateMips(*m_texture, Rhi::State::ShaderRead);
    return true;
}

bool Texture2D::CreateRenderable(Rhi::Device& device, uint32_t width, uint32_t height)
{
    return CreateRgba8(device, width, height, {});
}

bool Texture2D::CreateRgba8(Rhi::Device& device, uint32_t width, uint32_t height, const std::vector<Rhi::TextureData>& data)
{
    Rhi::TextureDesc desc;
    desc.width  = width;
    desc.height = height;
    desc.format = Rhi::Format::RGBA8_UNorm;
    desc.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::RenderTarget;
    desc.name   = "texture";
    for (uint32_t size = (std::max)(width, height); size > 1; size /= 2)
        ++desc.mipLevels;
    m_texture = device.CreateTexture(desc, data);
    if (!m_texture) return false;
    m_width = width;
    m_height = height;
    m_hasAlpha = true;
    return true;
}

Rhi::TextureView Texture2D::View() const
{
    const Rhi::TexturePtr& texture = GetTexture();
    Rhi::TextureView view(texture);
    view.format = Rhi::ToLinear(texture->Desc().format);
    if (texture->Desc().cube)
        view.type = Rhi::ViewType::Cube;
    else if (texture->Desc().layers > 1)
        view.type = Rhi::ViewType::Texture2DArray;
    view.layerCount = Rhi::k_all;
    return view;
}

Rhi::TextureView Texture2D::SrgbView() const
{
    Rhi::TextureView view = View();
    view.format = Rhi::ToSrgb(view.format);
    return view;
}

} // namespace SE
