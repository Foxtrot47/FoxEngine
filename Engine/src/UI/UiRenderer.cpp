#include "Engine/UI/UiRenderer.h"

#include <cstddef>
#include "Engine/Core/Logger.h"

namespace SE {

bool UiRenderer::Init(Rhi::Device& device)
{
    using Rhi::Format;
    m_device = &device;
    if (!m_fonts.LoadDefaults())
        return false;

    Rhi::GraphicsPipelineDesc desc;
    desc.vertex  = { "Engine/Shaders/UI.hlsl", "VS_Main", {} };
    desc.pixel   = { "Engine/Shaders/UI.hlsl", "PS_Main", {} };
    desc.streams = { { sizeof(UiInstance), /*perInstance=*/true } };
    const auto attribute = [](const char* semantic, uint32_t index, Format format, size_t offset) {
        return Rhi::VertexAttribute{ semantic, index, format, static_cast<uint32_t>(offset), 0 };
    };
    desc.attributes = { attribute("RECT", 0, Format::RGBA32_Float, offsetof(UiInstance, rect)),
                        attribute("CLIP", 0, Format::RGBA32_Float, offsetof(UiInstance, clip)),
                        attribute("SHAPE", 0, Format::RGBA32_Float, offsetof(UiInstance, shape)),
                        attribute("UV", 0, Format::RGBA32_Float, offsetof(UiInstance, uv)),
                        attribute("COLORS", 0, Format::R32_UInt, offsetof(UiInstance, color0)),
                        attribute("COLORS", 1, Format::R32_UInt, offsetof(UiInstance, color1)),
                        attribute("COLORS", 2, Format::R32_UInt, offsetof(UiInstance, border)),
                        attribute("COLORS", 3, Format::R32_UInt, offsetof(UiInstance, kind)),
                        attribute("PARAMS", 0, Format::RGBA32_Float, offsetof(UiInstance, params)) };
    desc.topology          = Rhi::Topology::TriangleStrip;
    desc.raster.cull       = Rhi::Cull::None;
    desc.blend[0].enable   = true; // premultiplied
    desc.blend[0].dstColor = desc.blend[0].dstAlpha = Rhi::BlendFactor::InvSrcAlpha;
    desc.colorFormats[0]   = device.BackBufferFormat();
    desc.name              = "ui";
    m_pipeline = device.CreatePipeline(desc);
    m_sampler  = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp,
                                        Rhi::AddressMode::Clamp });

    Rhi::TextureDesc atlas;
    atlas.width  = atlas.height = UiFontLibrary::k_atlasSize;
    atlas.format = Format::R8_UNorm;
    atlas.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::CopyDest;
    atlas.name   = "ui glyphs";
    // Filled from the start: filtering reads the empty padding around the glyphs.
    constexpr uint32_t k_row = UiFontLibrary::k_atlasSize;
    m_atlas = device.CreateTexture(atlas, { { m_fonts.AtlasPixels(), k_row, k_row * k_row } });
    return m_pipeline && m_sampler && m_atlas;
}

void UiRenderer::Shutdown()
{
    m_images.clear();
    m_imageIds.clear();
    m_atlas.reset();
    m_pipeline.reset();
    m_sampler.reset();
    m_device = nullptr;
}

uint32_t UiRenderer::AcquireImage(const std::string& path, UiSize& size)
{
    const auto known = m_imageIds.find(path);
    uint32_t id = known != m_imageIds.end() ? known->second : 0;
    if (id == 0)
    {
        auto image = std::make_unique<Image>();
        TextureSourceData source;
        std::string error = "cannot create the texture";
        image->ok = Texture2D::Decode(path, source, TextureDecodeMode::Color, &error) &&
                    image->texture.Upload(*m_device, source);
        if (!image->ok)
            SE_LOG_WARN("UI image '%s': %s", path.c_str(), error.c_str());
        m_images.push_back(std::move(image));
        id = static_cast<uint32_t>(m_images.size());
        m_imageIds.emplace(path, id);
    }
    const Image& image = *m_images[id - 1];
    if (!image.ok)
        return 0;
    size = { static_cast<float>(image.texture.GetWidth()), static_cast<float>(image.texture.GetHeight()) };
    return id;
}

// Copies the new glyphs in through a texture of their size.
void UiRenderer::UploadAtlas()
{
    int x, y, w, h;
    if (!m_fonts.TakeDirty(x, y, w, h))
        return;
    constexpr uint32_t k_row = UiFontLibrary::k_atlasSize;
    Rhi::TextureDesc desc;
    desc.width  = static_cast<uint32_t>(w);
    desc.height = static_cast<uint32_t>(h);
    desc.format = Rhi::Format::R8_UNorm;
    desc.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::CopySource;
    desc.name   = "new ui glyphs";
    const Rhi::TexturePtr glyphs = m_device->CreateTexture(
        desc, { { m_fonts.AtlasPixels() + static_cast<size_t>(y) * k_row + x, k_row, k_row * desc.height } });
    if (!glyphs)
        return;
    using Rhi::State;
    Rhi::CommandList& commands = m_device->Commands();
    const Rhi::Barrier before[] = { { glyphs.get(), nullptr, State::ShaderRead, State::CopySource },
                                    { m_atlas.get(), nullptr, State::ShaderRead, State::CopyDest } };
    commands.Barriers(before, 2);
    commands.CopyTextureRegion(*m_atlas, 0, 0, static_cast<uint32_t>(x), static_cast<uint32_t>(y), *glyphs, 0, 0,
                               { 0, 0, desc.width, desc.height });
    const Rhi::Barrier after = { m_atlas.get(), nullptr, State::CopyDest, State::ShaderRead };
    commands.Barriers(&after, 1);
}

void UiRenderer::Draw(const UiDrawList& list, Rhi::Texture& target)
{
    if (list.instances.empty())
        return;
    UploadAtlas();

    UiCB cb = {};
    cb.invHalfSize[0] = 2.0f / static_cast<float>(target.Desc().width);
    cb.invHalfSize[1] = 2.0f / static_cast<float>(target.Desc().height);
    cb.invAtlas[0] = cb.invAtlas[1] = 1.0f / static_cast<float>(UiFontLibrary::k_atlasSize);

    Rhi::CommandList& commands = m_device->Commands();
    // After whatever drew the image below.
    const Rhi::Barrier barrier = { &target, nullptr, Rhi::State::RenderTarget, Rhi::State::RenderTarget };
    commands.Barriers(&barrier, 1);
    Rhi::RenderPassDesc pass;
    pass.colors.Add({ &target });
    commands.BeginRenderPass(pass);
    commands.SetPipeline(m_pipeline);
    commands.SetPassBindings(Rhi::Bindings().Constants(0, m_device->Constants(cb)).Texture(0, m_atlas).Sampler(0, m_sampler));
    commands.SetVertexBuffer(0, m_device->Upload(list.instances.data(), list.instances.size() * sizeof(UiInstance),
                                                 Rhi::Usage::Vertex));
    uint32_t first = 0;
    for (const UiBatch& batch : list.batches)
    {
        Rhi::Bindings image;
        if (batch.image != 0)
            image.Texture(1, m_images[batch.image - 1]->texture.View());
        commands.SetBindings(image);
        commands.Draw(4, batch.count, 0, first);
        first += batch.count;
    }
    commands.EndRenderPass();
}

} // namespace SE
