#include "Engine/Renderer/DecalRenderer.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/HResult.h"
#include "Engine/Renderer/Frustum.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace SE {

using Microsoft::WRL::ComPtr;

bool DecalRenderer::Init(Rhi::Device& device, ShaderLibrary& shaders)
{
    m_blit = shaders.Get("Engine/Shaders/DecalBlit.hlsl");
    if (!m_blit)
    {
        SE_LOG_ERROR("DecalRenderer: failed to compile DecalBlit.hlsl");
        return false;
    }
    if (!m_linearClamp.Create(device, { FilterMode::Trilinear, AddressMode::Clamp, AddressMode::Clamp }))
        return false;
    if (!m_blitCB.Create(device))
        return false;
    return EnsureDataBuffer(device);
}

bool DecalRenderer::EnsureDataBuffer(Rhi::Device& device)
{
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth           = k_maxVisible * static_cast<uint32_t>(sizeof(DecalGPU));
    bd.Usage               = D3D11_USAGE_DYNAMIC;
    bd.BindFlags           = D3D11_BIND_SHADER_RESOURCE;
    bd.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
    bd.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = sizeof(DecalGPU);
    if (FAILED(D3D11(device)->CreateBuffer(&bd, nullptr, m_dataBuffer.GetAddressOf())))
    {
        SE_LOG_ERROR("DecalRenderer: decal buffer creation failed");
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format             = DXGI_FORMAT_UNKNOWN;
    sd.ViewDimension      = D3D11_SRV_DIMENSION_BUFFER;
    sd.Buffer.NumElements = k_maxVisible;
    SE_HR(D3D11(device)->CreateShaderResourceView(m_dataBuffer.Get(), &sd, m_dataSRV.GetAddressOf()));
    return m_dataSRV != nullptr;
}

void DecalRenderer::Prepare(ID3D11DeviceContext* ctx, const std::vector<DecalInstance>& decals,
                            DirectX::XMFLOAT3 eye)
{
    using namespace DirectX;
    m_count = 0;
    if (decals.empty())
    {
        // Let go of the source textures (a scene without decals).
        m_albedoSet.clear();
        m_normalSet.clear();
        m_albedoSRV.Reset();
        m_normalSRV.Reset();
        return;
    }

    // The nearest k_maxVisible box centres, then shading order: sortOrder, ties by
    // list order so overlapping decals do not swap as the camera moves.
    m_order.resize(decals.size());
    std::iota(m_order.begin(), m_order.end(), 0u);
    const auto distanceSq = [&](uint32_t i) {
        const XMFLOAT4X4& w = decals[i].world;
        const float dx = w._41 - eye.x, dy = w._42 - eye.y, dz = w._43 - eye.z;
        return dx * dx + dy * dy + dz * dz;
    };
    if (m_order.size() > k_maxVisible)
    {
        std::nth_element(m_order.begin(), m_order.begin() + k_maxVisible, m_order.end(),
                         [&](uint32_t a, uint32_t b) { return distanceSq(a) < distanceSq(b); });
        m_order.resize(k_maxVisible);
    }
    std::sort(m_order.begin(), m_order.end(), [&](uint32_t a, uint32_t b) {
        return decals[a].sortOrder != decals[b].sortOrder ? decals[a].sortOrder < decals[b].sortOrder : a < b;
    });

    // Texture arrays: rebuilt only when a decal needs a texture they lack.
    std::vector<SliceSource> neededAlbedo, neededNormal;
    const auto need = [](std::vector<SliceSource>& set, const Texture2D* texture, bool srgb) {
        if (!texture || !texture->IsValid())
            return;
        ID3D11ShaderResourceView* srv = srgb ? texture->GetSrgbSRV() : texture->GetSRV();
        for (const SliceSource& source : set)
            if (source.srv.Get() == srv)
                return;
        set.push_back({ srv, texture->GetWidth(), texture->GetHeight() });
    };
    for (uint32_t index : m_order)
    {
        need(neededAlbedo, decals[index].albedo, true);
        need(neededNormal, decals[index].normal, false);
    }
    const auto refresh = [&](std::vector<SliceSource>& current, std::vector<SliceSource>& needed, bool srgb,
                             ComPtr<ID3D11ShaderResourceView>& srv, const char* label) {
        if (needed.size() > k_maxTextures)
        {
            static bool warned = false;
            if (!warned)
                SE_LOG_WARN("DecalRenderer: %zu %s textures in view; decals past the first %u show white",
                            needed.size(), label, k_maxTextures);
            warned = true;
            needed.resize(k_maxTextures);
        }
        const bool covered = std::all_of(needed.begin(), needed.end(), [&](const SliceSource& source) {
            return std::any_of(current.begin(), current.end(),
                               [&](const SliceSource& slice) { return slice.srv == source.srv; });
        });
        if (covered && (srv || needed.empty()))
            return;
        current.clear();
        srv.Reset();
        if (needed.empty() || !BuildArray(ctx, needed, srgb, srv))
            return;
        current = std::move(needed);
    };
    refresh(m_albedoSet, neededAlbedo, true, m_albedoSRV, "albedo");
    refresh(m_normalSet, neededNormal, false, m_normalSRV, "normal");

    const auto sliceOf = [](const std::vector<SliceSource>& set, const Texture2D* texture, bool srgb) {
        if (!texture || !texture->IsValid())
            return -1;
        ID3D11ShaderResourceView* srv = srgb ? texture->GetSrgbSRV() : texture->GetSRV();
        for (size_t i = 0; i < set.size(); ++i)
            if (set[i].srv.Get() == srv)
                return static_cast<int>(i);
        return -1;
    };

    static const AABB k_unitBox = { { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } };
    m_upload.clear();
    for (uint32_t index : m_order)
    {
        const DecalInstance& decal = decals[index];
        const XMMATRIX world = XMLoadFloat4x4(&decal.world);
        XMVECTOR determinant;
        const XMMATRIX inverse = XMMatrixInverse(&determinant, world);
        if (std::fabs(XMVectorGetX(determinant)) < 1e-12f)
            continue; // a zero-size box projects nothing

        DecalGPU gpu = {};
        XMStoreFloat4x4(&gpu.worldToDecal, inverse);
        XMStoreFloat3(&gpu.axisX, XMVector3Normalize(world.r[0]));
        XMStoreFloat3(&gpu.axisY, XMVector3Normalize(world.r[1]));
        XMStoreFloat3(&gpu.axisZ, XMVector3Normalize(world.r[2]));
        const float startDeg = std::clamp(decal.angleFadeStart, 0.0f, 90.0f);
        const float endDeg = std::clamp(decal.angleFadeEnd, startDeg, 90.0f);
        const float cosStart = std::cos(XMConvertToRadians(startDeg));
        const float cosEnd = std::cos(XMConvertToRadians(endDeg));
        gpu.angleFadeScale = 1.0f / (std::max)(cosStart - cosEnd, 1e-3f);
        gpu.angleFadeBias = -cosEnd * gpu.angleFadeScale;
        gpu.opacity = std::clamp(decal.opacity, 0.0f, 1.0f);
        gpu.color = decal.color;
        gpu.roughness = std::clamp(decal.roughness, 0.04f, 1.0f);
        gpu.metallic = std::clamp(decal.metallic, 0.0f, 1.0f);
        gpu.normalStrength = std::clamp(decal.normalStrength, 0.0f, 1.0f);
        gpu.albedoSlice = sliceOf(m_albedoSet, decal.albedo, true);
        gpu.normalSlice = sliceOf(m_normalSet, decal.normal, false);
        gpu.flags = (decal.affectAlbedo ? 1u : 0u) | (decal.affectMaterial ? 2u : 0u);
        m_bounds[m_upload.size()] = Frustum::TransformAABB(k_unitBox, world);
        m_upload.push_back(gpu);
    }
    if (m_upload.empty())
        return;

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(ctx->Map(m_dataBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return;
    std::memcpy(mapped.pData, m_upload.data(), m_upload.size() * sizeof(DecalGPU));
    ctx->Unmap(m_dataBuffer.Get(), 0);
    m_count = static_cast<uint32_t>(m_upload.size());
}

bool DecalRenderer::BuildArray(ID3D11DeviceContext* ctx, const std::vector<SliceSource>& sources, bool srgb,
                               ComPtr<ID3D11ShaderResourceView>& outSRV)
{
    ComPtr<ID3D11Device> device;
    ctx->GetDevice(device.GetAddressOf());

    // Albedo keeps sRGB storage (blending and mips in linear light); normals keep RG.
    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = k_textureSize;
    td.Height           = k_textureSize;
    td.MipLevels        = 0; // full chain
    td.ArraySize        = static_cast<UINT>(sources.size());
    td.Format           = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags        = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&td, nullptr, texture.GetAddressOf())) ||
        FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, outSRV.ReleaseAndGetAddressOf())))
    {
        SE_LOG_ERROR("DecalRenderer: %zu-slice %s array creation failed", sources.size(),
                     srgb ? "albedo" : "normal");
        outSRV.Reset();
        return false;
    }

    // Callers render right after; restore what the blit replaces.
    ComPtr<ID3D11RenderTargetView> savedRTVs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    ComPtr<ID3D11DepthStencilView> savedDSV;
    ID3D11RenderTargetView* rawRTVs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rawRTVs, savedDSV.GetAddressOf());
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
        savedRTVs[i].Attach(rawRTVs[i]);
    UINT viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT savedViewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    ctx->RSGetViewports(&viewportCount, savedViewports);
    ComPtr<ID3D11RasterizerState> savedRS;
    ctx->RSGetState(savedRS.GetAddressOf());
    ComPtr<ID3D11BlendState> savedBlend;
    float savedFactor[4];
    UINT savedMask = 0;
    ctx->OMGetBlendState(savedBlend.GetAddressOf(), savedFactor, &savedMask);
    ComPtr<ID3D11DepthStencilState> savedDepth;
    UINT savedRef = 0;
    ctx->OMGetDepthStencilState(savedDepth.GetAddressOf(), &savedRef);
    ComPtr<ID3D11InputLayout> savedLayout;
    ctx->IAGetInputLayout(savedLayout.GetAddressOf());
    D3D11_PRIMITIVE_TOPOLOGY savedTopology;
    ctx->IAGetPrimitiveTopology(&savedTopology);
    ComPtr<ID3D11VertexShader> savedVS;
    ComPtr<ID3D11PixelShader> savedPS;
    ctx->VSGetShader(savedVS.GetAddressOf(), nullptr, nullptr);
    ctx->PSGetShader(savedPS.GetAddressOf(), nullptr, nullptr);
    ComPtr<ID3D11ShaderResourceView> savedSRV;
    ctx->PSGetShaderResources(0, 1, savedSRV.GetAddressOf());
    ComPtr<ID3D11SamplerState> savedSampler;
    ctx->PSGetSamplers(0, 1, savedSampler.GetAddressOf());
    ComPtr<ID3D11Buffer> savedCB;
    ctx->PSGetConstantBuffers(0, 1, savedCB.GetAddressOf());

    const D3D11_VIEWPORT viewport = { 0.0f, 0.0f, static_cast<float>(k_textureSize),
                                      static_cast<float>(k_textureSize), 0.0f, 1.0f };
    ctx->RSSetViewports(1, &viewport);
    ctx->RSSetState(nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_blit->vs.Get(), nullptr, 0);
    ctx->PSSetShader(m_blit->ps.Get(), nullptr, 0);
    m_linearClamp.BindPS(ctx, 0);

    bool ok = true;
    for (size_t slice = 0; slice < sources.size() && ok; ++slice)
    {
        D3D11_RENDER_TARGET_VIEW_DESC rd = {};
        rd.Format                         = td.Format;
        rd.ViewDimension                  = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rd.Texture2DArray.MipSlice        = 0;
        rd.Texture2DArray.FirstArraySlice = static_cast<UINT>(slice);
        rd.Texture2DArray.ArraySize       = 1;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(device->CreateRenderTargetView(texture.Get(), &rd, rtv.GetAddressOf())))
        {
            ok = false;
            break;
        }
        const SliceSource& source = sources[slice];
        const float texels = static_cast<float>((std::max)(source.width, source.height));
        BlitCB cb = {};
        cb.sourceLod = (std::max)(0.0f, std::log2(texels / static_cast<float>(k_textureSize)));
        cb.normalMap = srgb ? 0.0f : 1.0f;
        m_blitCB.Update(ctx, cb);
        m_blitCB.BindPS(ctx, 0);
        ID3D11ShaderResourceView* nullSRV = nullptr;
        ctx->PSSetShaderResources(0, 1, &nullSRV);
        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        ID3D11ShaderResourceView* sourceSRV = source.srv.Get();
        ctx->PSSetShaderResources(0, 1, &sourceSRV);
        ctx->Draw(3, 0);
    }
    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSRV);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    if (ok)
        ctx->GenerateMips(outSRV.Get());
    else
    {
        SE_LOG_ERROR("DecalRenderer: slice render target creation failed");
        outSRV.Reset();
    }

    ID3D11RenderTargetView* restoreRTVs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
        restoreRTVs[i] = savedRTVs[i].Get();
    ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, restoreRTVs, savedDSV.Get());
    ctx->RSSetViewports(viewportCount, savedViewports);
    ctx->RSSetState(savedRS.Get());
    ctx->OMSetBlendState(savedBlend.Get(), savedFactor, savedMask);
    ctx->OMSetDepthStencilState(savedDepth.Get(), savedRef);
    ctx->IASetInputLayout(savedLayout.Get());
    ctx->IASetPrimitiveTopology(savedTopology);
    ctx->VSSetShader(savedVS.Get(), nullptr, 0);
    ctx->PSSetShader(savedPS.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, savedSRV.GetAddressOf());
    ctx->PSSetSamplers(0, 1, savedSampler.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, savedCB.GetAddressOf());
    return ok;
}

} // namespace SE
