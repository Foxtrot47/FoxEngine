#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "Engine/RHI/Rhi.h"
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
    bool Init(Rhi::Device& device);
    void Shutdown();

    UiFontLibrary& Fonts() { return m_fonts; }

    // Loads the image on first use (DDS, PNG, TGA, ... as Texture2D decodes
    // them). Returns 0 when it cannot be read (logged once).
    uint32_t AcquireImage(const std::string& path, UiSize& size) override;

    // Draws over all of `target`, which has Rhi::Device::BackBufferFormat and is in
    // State::RenderTarget, in a render pass of its own.
    void Draw(const UiDrawList& list, Rhi::Texture& target);

private:
    struct UiCB
    {
        float invHalfSize[2];
        float invAtlas[2];
    };

    void UploadAtlas();

    struct Image
    {
        Texture2D texture;
        bool ok = false;
    };

    UiFontLibrary m_fonts;
    Rhi::Device*     m_device = nullptr;
    Rhi::PipelinePtr m_pipeline;
    Rhi::TexturePtr  m_atlas; // R8, in State::ShaderRead
    Rhi::SamplerPtr  m_sampler;
    std::vector<std::unique_ptr<Image>>       m_images; // image id = index + 1
    std::unordered_map<std::string, uint32_t> m_imageIds;
};

} // namespace SE
