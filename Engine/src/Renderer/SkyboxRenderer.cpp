#include "Engine/Renderer/SkyboxRenderer.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Core/HResult.h"
#include "Engine/Core/ProjectRoot.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>

namespace SE {

bool SkyboxRenderer::Init(Rhi::Device& device, RenderStateCache& cache, ShaderLibrary& shaders)
{
    const ShaderPermutation* perm = shaders.Get("Engine/Shaders/Skybox.hlsl");
    if (!perm)
    {
        SE_LOG_ERROR("SkyboxRenderer: failed to compile Skybox.hlsl via ShaderLibrary");
        return false;
    }
    m_shaderPerm = perm;

    D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    SE_HR(D3D11(device)->CreateInputLayout(layoutDesc, 1,
        perm->vsBlob->GetBufferPointer(), perm->vsBlob->GetBufferSize(), &m_layout));

    if (!m_cb.Create(device)) return false;

    // Unit cube vertices — position only; camera is always inside this cube
    static const DirectX::XMFLOAT3 cubeVerts[8] = {
        {-1,-1,-1}, {+1,-1,-1}, {+1,+1,-1}, {-1,+1,-1},
        {-1,-1,+1}, {+1,-1,+1}, {+1,+1,+1}, {-1,+1,+1},
    };
    static const uint32_t cubeInds[36] = {
        0,1,2, 2,3,0,   // front  (z=-1)
        5,4,7, 7,6,5,   // back   (z=+1)
        4,0,3, 3,7,4,   // left   (x=-1)
        1,5,6, 6,2,1,   // right  (x=+1)
        4,5,1, 1,0,4,   // bottom (y=-1)
        3,2,6, 6,7,3,   // top    (y=+1)
    };
    if (!m_cubeVB.Create(device, cubeVerts, sizeof(cubeVerts), sizeof(DirectX::XMFLOAT3))) return false;
    if (!m_cubeIB.Create(device, cubeInds, 36)) return false;

    // Depth: LESS_EQUAL (sky at NDC z=1 passes cleared buffer), no write
    D3D11_DEPTH_STENCIL_DESC dsDesc = {};
    dsDesc.DepthEnable    = TRUE;
    dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsDesc.DepthFunc      = D3D11_COMPARISON_LESS_EQUAL;
    m_depthState = cache.GetDepthStencilState(dsDesc);

    // CULL_NONE — camera is inside the cube so standard winding is backwards
    D3D11_RASTERIZER_DESC rsDesc = {};
    rsDesc.FillMode        = D3D11_FILL_SOLID;
    rsDesc.CullMode        = D3D11_CULL_NONE;
    rsDesc.DepthClipEnable = TRUE;
    m_rsState = cache.GetRasterizerState(rsDesc);

    // Bilinear: wrap U (longitude), clamp V (avoid seam at poles)
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter        = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU      = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV      = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW      = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxAnisotropy = 1;
    sd.MaxLOD        = D3D11_FLOAT32_MAX;
    SE_HR(D3D11(device)->CreateSamplerState(&sd, &m_sampler));

    // Sun/moon disc and starfield textures (engine resources, shared by every
    // project; see Engine/Textures/Sky/ATTRIBUTION.md).
    auto loadSkyTexture = [&device](const char* relativePath, Texture2D& outTex) {
        TextureSourceData src;
        std::string error;
        const std::string path = EnginePath(relativePath).string();
        if (!Texture2D::Decode(path, src, TextureDecodeMode::Color, &error))
        {
            SE_LOG_ERROR("SkyboxRenderer: failed to decode %s: %s", relativePath, error.c_str());
            return false;
        }
        return outTex.Upload(device, src);
    };
    if (!loadSkyTexture("Engine/Textures/Sky/Sun.jpg", m_sunTexture) ||
        !loadSkyTexture("Engine/Textures/Sky/Moon.jpg", m_moonTexture) ||
        !loadSkyTexture("Engine/Textures/Sky/StarsMilkyWay.jpg", m_starsTexture))
        return false;

    return true;
}

void SkyboxRenderer::SetPanorama(ID3D11ShaderResourceView* panorama)
{
    m_panoramaSRV = panorama;
}

void SkyboxRenderer::Draw(ID3D11DeviceContext* ctx, DirectX::XMMATRIX view, DirectX::XMMATRIX proj,
                          const DirectX::XMMATRIX* currViewProjNoJitter,
                          const DirectX::XMMATRIX* prevViewProjNoJitter)
{
    if (!m_panoramaSRV) return;

    // Remove camera translation from view — sky rotates with camera but doesn't translate
    DirectX::XMMATRIX viewRot = view;
    viewRot.r[3] = DirectX::XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
    const DirectX::XMMATRIX vp = viewRot * proj;

    SkyboxCB cb = {};
    DirectX::XMStoreFloat4x4(&cb.viewProjNoTrans, DirectX::XMMatrixTranspose(vp));
    DirectX::XMStoreFloat4x4(&cb.currViewProjNoJitter,
        DirectX::XMMatrixTranspose(currViewProjNoJitter ? *currViewProjNoJitter : vp));
    DirectX::XMStoreFloat4x4(&cb.prevViewProjNoJitter,
        DirectX::XMMatrixTranspose(prevViewProjNoJitter ? *prevViewProjNoJitter : vp));
    const float rad = useRotation ? DirectX::XMConvertToRadians(rotationDegrees) : 0.0f;
    cb.rotationCos = std::cos(rad);
    cb.rotationSin = std::sin(rad);
    cb.intensity   = (std::max)(0.0f, intensity);
    cb.showDiscs   = showDiscs ? 1.0f : 0.0f;
    cb.panoramaScale = panoramaScale;
    cb.selfLitScale  = selfLitScale;
    cb.preExposure   = preExposure;
    if (showDiscs)
    {
        DirectX::XMStoreFloat3(&cb.sunDir, DirectX::XMVector3Normalize(DirectX::XMLoadFloat3(&sunDir)));
        DirectX::XMStoreFloat3(&cb.moonDir, DirectX::XMVector3Normalize(DirectX::XMLoadFloat3(&moonDir)));
        cb.sunCosRadius  = std::cos(DirectX::XMConvertToRadians((std::max)(0.05f, sunAngularRadiusDeg)));
        cb.moonCosRadius = std::cos(DirectX::XMConvertToRadians((std::max)(0.05f, moonAngularRadiusDeg)));
        cb.sunColor     = sunColor;
        cb.moonColor    = moonColor;
        cb.starScale    = (std::max)(0.0f, starScale);
        cb.skyTurbidity = (std::max)(0.15f, skyTurbidity);
    }
    m_cb.Update(ctx, cb);
    m_cb.BindVS(ctx, 0);
    m_cb.BindPS(ctx, 0);

    ctx->OMSetDepthStencilState(m_depthState, 0);
    ctx->RSSetState(m_rsState);
    ctx->VSSetShader(m_shaderPerm->vs.Get(), nullptr, 0);
    ctx->PSSetShader(m_shaderPerm->ps.Get(), nullptr, 0);
    ctx->IASetInputLayout(m_layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_cubeVB.Bind(ctx, 0);
    m_cubeIB.Bind(ctx);

    ID3D11ShaderResourceView* srv = m_panoramaSRV.Get();
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
    if (showDiscs)
    {
        m_sunTexture.BindPSSrgb(ctx, 1);
        m_moonTexture.BindPSSrgb(ctx, 2);
        m_starsTexture.BindPSSrgb(ctx, 3);
    }

    ctx->DrawIndexed(36, 0, 0);

    // Restore defaults so subsequent scene draws are unaffected
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetState(nullptr);
    ID3D11ShaderResourceView* nullSrvs[4] = {};
    ctx->PSSetShaderResources(0, showDiscs ? 4u : 1u, nullSrvs);
}

} // namespace SE
