#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "Engine/RHI/Rhi.h"

namespace SE {

enum class TextureDecodeMode { Color, Environment };

struct TextureSubresourceData
{
    std::vector<uint8_t> bytes;
    uint32_t rowPitch = 0;
    uint32_t slicePitch = 0;
};

struct TextureSourceData
{
    std::string name; // the file, for tools
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 0;
    uint32_t arraySize = 1;
    Rhi::Format format = Rhi::Format::Unknown;
    bool cubeMap = false;
    bool hasAlpha = false;
    std::vector<TextureSubresourceData> subresources;
};

class Texture2D
{
public:
    static bool Decode(const std::string& path, TextureSourceData& output,
                       TextureDecodeMode mode = TextureDecodeMode::Color,
                       std::string* error = nullptr);
    bool Upload(Rhi::Device& device, const TextureSourceData& source);
    // 8-bit RGBA; generates the mips.
    bool CreateFromMemory(Rhi::Device& device, const uint8_t* rgba, uint32_t width, uint32_t height);

    // An empty mipmapped RGBA8 texture to draw into, in State::Undefined. Rendering to it writes values
    // as stored (no sRGB encoding); follow with CommandList::GenerateMips.
    bool CreateRenderable(Rhi::Device& device, uint32_t width, uint32_t height);

    // The data as stored (normal, roughness, metallic, data maps), or decoded from sRGB
    // where the format has such a variant (authored colour).
    Rhi::TextureView View() const;
    Rhi::TextureView SrgbView() const;
    const Rhi::TexturePtr& GetTexture() const { return m_texture; }

    uint32_t GetWidth() const { return m_width; }
    uint32_t GetHeight() const { return m_height; }
    bool IsValid() const { return m_texture != nullptr; }
    bool HasAlpha() const { return m_hasAlpha; }

private:
    bool CreateRgba8(Rhi::Device& device, uint32_t width, uint32_t height, const std::vector<Rhi::TextureData>& data);

    Rhi::TexturePtr m_texture;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    bool m_hasAlpha = false;
};

} // namespace SE
