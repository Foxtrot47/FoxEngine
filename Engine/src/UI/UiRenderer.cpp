#include "Engine/UI/UiRenderer.h"

#include <cstring>
#include <filesystem>
#include "Engine/Core/Logger.h"

namespace SE {

bool UiRenderer::Init(ID3D11Device* device, RenderStateCache& cache, ShaderLibrary& shaders)
{
    m_device = device;
    m_shader = shaders.Get(L"Engine/Shaders/UI.hlsl");
    if (!m_shader || !m_cb.Create(device))
    {
        SE_LOG_ERROR("UiRenderer: failed to compile UI.hlsl");
        return false;
    }
    if (!m_fonts.LoadDefaults())
        return false;

    static constexpr UINT k_append = D3D11_APPEND_ALIGNED_ELEMENT;
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        { "RECT",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,        D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "CLIP",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, k_append, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "SHAPE",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, k_append, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "UV",     0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, k_append, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "COLORS", 0, DXGI_FORMAT_R32G32B32A32_UINT,  0, k_append, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "PARAMS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, k_append, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    };
    SE_HR(device->CreateInputLayout(elements, ARRAYSIZE(elements), m_shader->vsBlob->GetBufferPointer(),
                                    m_shader->vsBlob->GetBufferSize(), &m_layout));

    D3D11_TEXTURE2D_DESC atlas = {};
    atlas.Width = atlas.Height = UiFontLibrary::k_atlasSize;
    atlas.MipLevels = atlas.ArraySize = 1;
    atlas.Format = DXGI_FORMAT_R8_UNORM;
    atlas.SampleDesc.Count = 1;
    atlas.Usage = D3D11_USAGE_DEFAULT;
    atlas.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    // Filled from the start: filtering reads the empty padding around the glyphs.
    const D3D11_SUBRESOURCE_DATA pixels = { m_fonts.AtlasPixels(), UiFontLibrary::k_atlasSize, 0 };
    SE_HR(device->CreateTexture2D(&atlas, &pixels, &m_atlas));
    SE_HR(device->CreateShaderResourceView(m_atlas.Get(), nullptr, &m_atlasSrv));

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    SE_HR(device->CreateSamplerState(&sampler, &m_sampler));

    D3D11_BLEND_DESC blend = {};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE; // premultiplied
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    m_blend = cache.GetBlendState(blend);

    D3D11_DEPTH_STENCIL_DESC depth = {};
    depth.DepthFunc = D3D11_COMPARISON_ALWAYS;
    m_depth = cache.GetDepthStencilState(depth);

    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    m_raster = cache.GetRasterizerState(raster);
    return EnsureInstanceBuffer(1024);
}

void UiRenderer::Shutdown()
{
    m_images.clear();
    m_imageIds.clear();
    m_instances.Reset();
    m_instanceCapacity = 0;
    m_atlasSrv.Reset();
    m_atlas.Reset();
    m_layout.Reset();
    m_sampler.Reset();
    m_cb = {};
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
        image->ok = Texture2D::Decode(std::filesystem::path(path).wstring().c_str(), source, TextureDecodeMode::Color,
                                      &error) &&
                    image->texture.Upload(m_device, source);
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

bool UiRenderer::EnsureInstanceBuffer(size_t count)
{
    if (count <= m_instanceCapacity)
        return true;
    size_t capacity = (std::max)(m_instanceCapacity, size_t(1024));
    while (capacity < count)
        capacity *= 2;
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = static_cast<UINT>(capacity * sizeof(UiInstance));
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    if (FAILED(m_device->CreateBuffer(&desc, nullptr, &buffer)))
    {
        SE_LOG_ERROR("UiRenderer: could not allocate %zu instances", capacity);
        return false;
    }
    m_instances = std::move(buffer);
    m_instanceCapacity = capacity;
    return true;
}

void UiRenderer::UploadAtlas(ID3D11DeviceContext* ctx)
{
    int x, y, w, h;
    if (!m_fonts.TakeDirty(x, y, w, h))
        return;
    const D3D11_BOX box = { static_cast<UINT>(x), static_cast<UINT>(y), 0,
                            static_cast<UINT>(x + w), static_cast<UINT>(y + h), 1 };
    ctx->UpdateSubresource(m_atlas.Get(), 0, &box,
                           m_fonts.AtlasPixels() + static_cast<size_t>(y) * UiFontLibrary::k_atlasSize + x,
                           UiFontLibrary::k_atlasSize, 0);
}

void UiRenderer::Draw(ID3D11DeviceContext* ctx, const UiDrawList& list, uint32_t width, uint32_t height)
{
    if (list.instances.empty() || width == 0 || height == 0 || !EnsureInstanceBuffer(list.instances.size()))
        return;
    UploadAtlas(ctx);

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(ctx->Map(m_instances.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return;
    std::memcpy(mapped.pData, list.instances.data(), list.instances.size() * sizeof(UiInstance));
    ctx->Unmap(m_instances.Get(), 0);

    UiCB cb = {};
    cb.invHalfSize[0] = 2.0f / static_cast<float>(width);
    cb.invHalfSize[1] = 2.0f / static_cast<float>(height);
    cb.invAtlas[0] = cb.invAtlas[1] = 1.0f / static_cast<float>(UiFontLibrary::k_atlasSize);
    m_cb.Update(ctx, cb);
    m_cb.BindVS(ctx, 0);
    m_cb.BindPS(ctx, 0);

    D3D11_VIEWPORT viewport = {};
    viewport.Width = static_cast<float>(width);
    viewport.Height = static_cast<float>(height);
    viewport.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &viewport);
    ctx->RSSetState(m_raster);
    ctx->OMSetDepthStencilState(m_depth, 0);
    ctx->OMSetBlendState(m_blend, nullptr, 0xFFFFFFFFu);

    const UINT stride = sizeof(UiInstance), offset = 0;
    ctx->IASetInputLayout(m_layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->IASetVertexBuffers(0, 1, m_instances.GetAddressOf(), &stride, &offset);
    ctx->VSSetShader(m_shader->vs.Get(), nullptr, 0);
    ctx->PSSetShader(m_shader->ps.Get(), nullptr, 0);
    ctx->PSSetSamplers(0, 1, m_sampler.GetAddressOf());

    UINT first = 0;
    for (const UiBatch& batch : list.batches)
    {
        ID3D11ShaderResourceView* views[2] = {
            m_atlasSrv.Get(), batch.image != 0 ? m_images[batch.image - 1]->texture.GetSRV() : nullptr };
        ctx->PSSetShaderResources(0, 2, views);
        ctx->DrawInstanced(4, batch.count, 0, first);
        first += batch.count;
    }

    ID3D11ShaderResourceView* none[2] = {};
    ctx->PSSetShaderResources(0, 2, none);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetState(nullptr);
}

} // namespace SE
