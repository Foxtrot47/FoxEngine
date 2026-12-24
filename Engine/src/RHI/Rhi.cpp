#include "Engine/RHI/Rhi.h"

namespace SE::Rhi {

FormatInfo GetFormatInfo(Format format)
{
    switch (format)
    {
    case Format::Unknown: return { 0, 1, false };
    case Format::R8_UNorm: return { 1, 1, false };
    case Format::RG8_UNorm:
    case Format::R16_UInt:
    case Format::R16_UNorm:
    case Format::R16_Float: return { 2, 1, false };
    case Format::RGBA8_UNorm:
    case Format::RGBA8_UNorm_sRGB:
    case Format::BGRA8_UNorm:
    case Format::BGRA8_UNorm_sRGB:
    case Format::RG16_Float:
    case Format::R32_UInt:
    case Format::R32_Float: return { 4, 1, false };
    case Format::RGBA16_Float:
    case Format::RG32_Float: return { 8, 1, false };
    case Format::RGB32_Float: return { 12, 1, false };
    case Format::RGBA32_Float: return { 16, 1, false };
    case Format::BC1_UNorm:
    case Format::BC1_UNorm_sRGB:
    case Format::BC4_UNorm: return { 8, 4, false };
    case Format::BC2_UNorm:
    case Format::BC2_UNorm_sRGB:
    case Format::BC3_UNorm:
    case Format::BC3_UNorm_sRGB:
    case Format::BC5_UNorm:
    case Format::BC6H_UFloat:
    case Format::BC7_UNorm:
    case Format::BC7_UNorm_sRGB: return { 16, 4, false };
    case Format::D16_UNorm: return { 2, 1, true };
    case Format::D32_Float: return { 4, 1, true };
    }
    return { 0, 1, false };
}

namespace {
constexpr std::pair<Format, Format> k_srgbPairs[] = {
    { Format::RGBA8_UNorm, Format::RGBA8_UNorm_sRGB }, { Format::BGRA8_UNorm, Format::BGRA8_UNorm_sRGB },
    { Format::BC1_UNorm, Format::BC1_UNorm_sRGB },     { Format::BC2_UNorm, Format::BC2_UNorm_sRGB },
    { Format::BC3_UNorm, Format::BC3_UNorm_sRGB },     { Format::BC7_UNorm, Format::BC7_UNorm_sRGB },
};
} // namespace

Format ToSrgb(Format format)
{
    for (const auto& [linear, srgb] : k_srgbPairs)
        if (format == linear) return srgb;
    return format;
}

Format ToLinear(Format format)
{
    for (const auto& [linear, srgb] : k_srgbPairs)
        if (format == srgb) return linear;
    return format;
}

ReadbackPtr ReadNow(Device& device, Texture& texture, State state)
{
    CommandList& commands = device.Commands();
    const Barrier toSource = { &texture, nullptr, state, State::CopySource, 0, 1, 0, 1 };
    commands.Barriers(&toSource, 1);
    ReadbackPtr readback = commands.ReadTexture(texture);
    const Barrier back = { &texture, nullptr, State::CopySource, state, 0, 1, 0, 1 };
    commands.Barriers(&back, 1);
    device.Submit();
    return readback;
}

} // namespace SE::Rhi
