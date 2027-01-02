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
    bool reduced = false;     // the file has larger mips
    uint64_t contentHash = 0; // of everything above but the name
    std::vector<TextureSubresourceData> subresources;
};

class Texture2D
{
public:
    // maxSize: leaves out the mips that are larger; 0 = none. Cubes and arrays stay whole.
    static bool Decode(const std::string& path, TextureSourceData& output,
                       TextureDecodeMode mode = TextureDecodeMode::Color,
                       std::string* error = nullptr, uint32_t maxSize = 0);
    bool Upload(Rhi::Device& device, const TextureSourceData& source);

    // A texture decoded with a maxSize can show its whole file for a while, in every material that
    // has it: see SceneRuntime::UpdateVehicleTextures.
    bool IsReduced() const { return m_reduced; }
    bool HasFullSize() const { return m_fullSize != nullptr; }
    void UploadFullSize(Rhi::Device& device, const TextureSourceData& source); // stays reduced when that fails
    void ReleaseFullSize() { m_fullSize = nullptr; }
    const std::string& GetPath() const { return m_path; }
    // 8-bit RGBA; generates the mips.
    bool CreateFromMemory(Rhi::Device& device, const uint8_t* rgba, uint32_t width, uint32_t height);

    // An empty mipmapped RGBA8 texture to draw into, in State::Undefined. Rendering to it writes values
    // as stored (no sRGB encoding); follow with CommandList::GenerateMips.
    bool CreateRenderable(Rhi::Device& device, uint32_t width, uint32_t height);

    // The data as stored (normal, roughness, metallic, data maps), or decoded from sRGB
    // where the format has such a variant (authored colour).
    Rhi::TextureView View() const;
    Rhi::TextureView SrgbView() const;
    const Rhi::TexturePtr& GetTexture() const { return m_fullSize ? m_fullSize : m_texture; }

    uint32_t GetWidth() const { return m_width; }
    uint32_t GetHeight() const { return m_height; }
    bool IsValid() const { return m_texture != nullptr; }
    bool HasAlpha() const { return m_hasAlpha; }

private:
    bool CreateRgba8(Rhi::Device& device, uint32_t width, uint32_t height, const std::vector<Rhi::TextureData>& data);

    std::string m_path;
    Rhi::TexturePtr m_texture;
    Rhi::TexturePtr m_fullSize;
    bool m_reduced = false;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    bool m_hasAlpha = false;
};

} // namespace SE
