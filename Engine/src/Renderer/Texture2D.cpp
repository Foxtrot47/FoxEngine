#include "Engine/Renderer/Texture2D.h"
#include "Engine/RHI/D3D11Interop.h"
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

bool CopyScratch(const DirectX::ScratchImage& image, TextureSourceData& output)
{
    const auto& meta = image.GetMetadata();
    output = {};
    output.width = static_cast<uint32_t>(meta.width);
    output.height = static_cast<uint32_t>(meta.height);
    output.mipLevels = static_cast<uint32_t>(meta.mipLevels);
    output.arraySize = static_cast<uint32_t>(meta.arraySize);
    output.format = FromDxgi(meta.format);
    output.cubeMap = meta.IsCubemap();
    output.hasAlpha = DirectX::HasAlpha(meta.format) ||
                      meta.format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                      meta.format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    output.subresources.reserve(image.GetImageCount());
    for (size_t i = 0; i < image.GetImageCount(); ++i)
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

} // namespace

bool Texture2D::Decode(const std::string& path, TextureSourceData& output,
                       TextureDecodeMode mode, std::string* error)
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

    // D3D11 only takes block-compressed textures of whole blocks; tiny ones (1x1 flat normals)
    // cost nothing uncompressed. Signed BC variants have no GPU format here.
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
        if (!CopyScratch(image, output)) return false;
        output.hasAlpha = hadAlpha;
        return true;
    }
    return CopyScratch(image, output);
}

bool Texture2D::Upload(Rhi::Device& device, const TextureSourceData& source)
{
    if (source.subresources.empty()) return false;
    Rhi::TextureDesc desc;
    desc.width     = source.width;
    desc.height    = source.height;
    desc.mipLevels = source.mipLevels;
    desc.layers    = source.arraySize;
    desc.format    = source.format;
    desc.cube      = source.cubeMap;
    desc.name      = "texture";
    std::vector<Rhi::TextureData> data;
    data.reserve(source.subresources.size());
    for (const TextureSubresourceData& subresource : source.subresources)
        data.push_back({ subresource.bytes.data(), subresource.rowPitch, subresource.slicePitch });
    m_texture = device.CreateTexture(desc, data);
    m_width = source.width;
    m_height = source.height;
    m_hasAlpha = source.hasAlpha;
    return m_texture && InitViews(device);
}

bool Texture2D::CreateFromMemory(Rhi::Device& device, const uint8_t* rgba, uint32_t width, uint32_t height)
{
    Rhi::TextureDesc desc;
    desc.width  = width;
    desc.height = height;
    desc.format = Rhi::Format::RGBA8_UNorm;
    desc.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::RenderTarget;
    desc.name   = "texture";
    for (uint32_t size = (std::max)(width, height); size > 1; size /= 2)
        ++desc.mipLevels;
    m_texture = device.CreateTexture(desc, { { rgba, width * 4, width * height * 4 } });
    if (!m_texture) return false;
    if (desc.mipLevels > 1)
        device.Commands().GenerateMips(*m_texture, Rhi::State::ShaderRead);
    m_width = width;
    m_height = height;
    m_hasAlpha = true;
    return InitViews(device);
}

Rhi::TextureView Texture2D::View() const
{
    Rhi::TextureView view(m_texture);
    view.format = Rhi::ToLinear(m_texture->Desc().format);
    if (m_texture->Desc().cube)
        view.type = Rhi::ViewType::Cube;
    else if (m_texture->Desc().layers > 1)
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

bool Texture2D::InitViews(Rhi::Device& device)
{
    m_srv     = reinterpret_cast<ID3D11ShaderResourceView*>(device.ImGuiTexture(View()));
    m_srvSrgb = reinterpret_cast<ID3D11ShaderResourceView*>(device.ImGuiTexture(SrgbView()));
    if (!m_srv || !m_srvSrgb)
        m_texture.reset();
    return IsValid();
}

void Texture2D::BindPS(ID3D11DeviceContext* ctx, uint32_t slot) const
{
    ctx->PSSetShaderResources(slot, 1, m_srv.GetAddressOf());
}

void Texture2D::BindPSSrgb(ID3D11DeviceContext* ctx, uint32_t slot) const
{
    ctx->PSSetShaderResources(slot, 1, m_srvSrgb.GetAddressOf());
}

} // namespace SE
