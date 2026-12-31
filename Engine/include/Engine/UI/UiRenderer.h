#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <string>
#include <unordered_map>
#include <vector>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/RenderStateCache.h"
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Renderer/Texture2D.h"
#include "Engine/UI/UiContext.h"
#include "Engine/UI/UiDrawList.h"
#include "Engine/UI/UiFont.h"

namespace SE {

// Draws UiDrawLists over a finished frame: one instanced draw call per image
// change. Owns the fonts, their atlas texture and the UI image cache.
class UiRenderer : public UiImageSource
{
public:
    bool Init(ID3D11Device* device, RenderStateCache& cache, ShaderLibrary& shaders);
    void Shutdown();

    UiFontLibrary& Fonts() { return m_fonts; }

    // Loads the image on first use (DDS, PNG, TGA, ... as Texture2D decodes
    // them). Returns 0 when it cannot be read (logged once).
    uint32_t AcquireImage(const std::string& path, UiSize& size) override;

    // Draws into the bound render target of width x height pixels.
    void Draw(ID3D11DeviceContext* ctx, const UiDrawList& list, uint32_t width, uint32_t height);

private:
    struct UiCB
    {
        float invHalfSize[2];
        float invAtlas[2];
    };

    bool EnsureInstanceBuffer(size_t count);
    void UploadAtlas(ID3D11DeviceContext* ctx);

    struct Image
    {
        Texture2D texture;
        bool ok = false;
    };

    UiFontLibrary m_fonts;
    ID3D11Device* m_device = nullptr;
    const ShaderPermutation* m_shader = nullptr; // vs/ps read at bind time (hot reload)
    ConstantBuffer<UiCB> m_cb;
    Microsoft::WRL::ComPtr<ID3D11InputLayout>        m_layout;
    Microsoft::WRL::ComPtr<ID3D11Buffer>             m_instances;
    size_t                                           m_instanceCapacity = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>          m_atlas;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_atlasSrv;
    Microsoft::WRL::ComPtr<ID3D11SamplerState>       m_sampler;
    ID3D11BlendState*        m_blend = nullptr; // non-owning; owned by RenderStateCache
    ID3D11DepthStencilState* m_depth = nullptr;
    ID3D11RasterizerState*   m_raster = nullptr;
    std::vector<std::unique_ptr<Image>>       m_images; // image id = index + 1
    std::unordered_map<std::string, uint32_t> m_imageIds;
};

} // namespace SE
