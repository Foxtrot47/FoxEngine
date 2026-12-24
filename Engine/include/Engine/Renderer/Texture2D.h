#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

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

    // The data as stored (normal, roughness, metallic, data maps), or decoded from sRGB
    // where the format has such a variant (authored colour).
    Rhi::TextureView View() const;
    Rhi::TextureView SrgbView() const;
    const Rhi::TexturePtr& GetTexture() const { return m_texture; }

    uint32_t GetWidth() const { return m_width; }
    uint32_t GetHeight() const { return m_height; }
    bool IsValid() const { return m_texture != nullptr; }
    bool HasAlpha() const { return m_hasAlpha; }

    // --- For passes not yet on the RHI ---
    // Bind the linear interpretation (normal/roughness/metallic/data maps).
    void BindPS(ID3D11DeviceContext* ctx, uint32_t slot) const;
    // Bind the sRGB interpretation so hardware converts authored colour to linear.
    void BindPSSrgb(ID3D11DeviceContext* ctx, uint32_t slot) const;
    ID3D11ShaderResourceView* GetSRV() const { return m_srv.Get(); }
    ID3D11ShaderResourceView* GetSrgbSRV() const { return m_srvSrgb ? m_srvSrgb.Get() : m_srv.Get(); }

private:
    bool InitViews(Rhi::Device& device);

    Rhi::TexturePtr m_texture;
    ComPtr<ID3D11ShaderResourceView> m_srv;
    ComPtr<ID3D11ShaderResourceView> m_srvSrgb;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    bool m_hasAlpha = false;
};

} // namespace SE
