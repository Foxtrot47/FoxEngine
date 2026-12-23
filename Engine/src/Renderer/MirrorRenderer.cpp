#include "Engine/Renderer/MirrorRenderer.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/HResult.h"
#include <algorithm>

using namespace DirectX;

namespace SE {

namespace {

constexpr float k_surfaceLift = 0.004f; // m toward the viewer
constexpr float k_minDistance = 0.02f;  // m: closer to the plane than this is not a view of it

} // namespace

MirrorFrame MakeMirrorFrame(const XMFLOAT3& position, const XMFLOAT3& normal, const XMFLOAT3& aim,
                            const XMFLOAT2& size, FXMMATRIX world)
{
    const XMVECTOR n = XMVector3Normalize(XMLoadFloat3(&normal));
    // Vehicle up, made perpendicular to the normal (a mirror facing straight up or
    // down has no defined up; the authored normals never do).
    XMVECTOR up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
    up = XMVector3Normalize(XMVectorSubtract(up, XMVectorMultiply(n, XMVector3Dot(up, n))));

    const XMVECTOR worldNormal = XMVector3Normalize(XMVector3TransformNormal(n, world));
    const XMVECTOR worldUp     = XMVector3Normalize(XMVector3TransformNormal(up, world));
    const XMVECTOR worldAim    = XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat3(&aim), world));

    MirrorFrame frame;
    XMStoreFloat3(&frame.center, XMVector3Transform(XMLoadFloat3(&position), world));
    XMStoreFloat3(&frame.normal, worldNormal);
    XMStoreFloat3(&frame.aim, worldAim);
    XMStoreFloat3(&frame.up, worldUp);
    XMStoreFloat3(&frame.right, XMVector3Cross(worldNormal, worldUp));
    frame.width  = size.x;
    frame.height = size.y;
    return frame;
}

bool MakeMirrorView(const MirrorFrame& frame, const XMFLOAT3& eyePosition, float farZ, MirrorView& out)
{
    const XMVECTOR center = XMLoadFloat3(&frame.center);
    const XMVECTOR aim    = XMLoadFloat3(&frame.aim);
    const XMVECTOR eye    = XMLoadFloat3(&eyePosition);
    // The frame's up (the vehicle's up) made perpendicular to the aim plane.
    const XMVECTOR frameUp = XMLoadFloat3(&frame.up);
    const XMVECTOR up = XMVector3Normalize(XMVectorSubtract(frameUp, XMVectorMultiply(aim, XMVector3Dot(frameUp, aim))));

    const float distance = XMVectorGetX(XMVector3Dot(XMVectorSubtract(eye, center), aim));
    if (distance < k_minDistance)
        return false;

    const XMVECTOR reflectedEye = XMVectorSubtract(eye, XMVectorScale(aim, 2.0f * distance));
    XMStoreFloat3(&out.eye, reflectedEye);
    out.view = XMMatrixLookToLH(reflectedEye, aim, up);

    // Where the eye's line of sight to each glass corner crosses the aim plane, in the
    // reflected camera's view space (x = up x aim, y = up, z = `distance` on the plane).
    static constexpr float k_sx[4] = { -1.0f, 1.0f, -1.0f, 1.0f };
    static constexpr float k_sy[4] = {  1.0f, 1.0f, -1.0f, -1.0f };
    const XMVECTOR xAxis = XMVector3Cross(up, aim);
    float px[4], py[4];
    for (int i = 0; i < 4; ++i)
    {
        const XMVECTOR corner = XMVectorAdd(center,
            XMVectorAdd(XMVectorScale(XMLoadFloat3(&frame.right), k_sx[i] * 0.5f * frame.width),
                        XMVectorScale(XMLoadFloat3(&frame.up),    k_sy[i] * 0.5f * frame.height)));
        const XMVECTOR ray = XMVectorSubtract(corner, eye);
        const float along = XMVectorGetX(XMVector3Dot(ray, aim));
        if (along > -k_minDistance * 0.1f)
            return false;
        const XMVECTOR onPlane = XMVectorAdd(eye, XMVectorScale(ray, -distance / along));
        const XMVECTOR offset = XMVectorSubtract(onPlane, reflectedEye);
        px[i] = XMVectorGetX(XMVector3Dot(offset, xAxis));
        py[i] = XMVectorGetX(XMVector3Dot(offset, up));
    }

    const float nearZ = distance + k_surfaceLift;
    const float scale = nearZ / distance;
    const float left   = (std::min)((std::min)(px[0], px[1]), (std::min)(px[2], px[3])) * scale;
    const float right  = (std::max)((std::max)(px[0], px[1]), (std::max)(px[2], px[3])) * scale;
    const float bottom = (std::min)((std::min)(py[0], py[1]), (std::min)(py[2], py[3])) * scale;
    const float top    = (std::max)((std::max)(py[0], py[1]), (std::max)(py[2], py[3])) * scale;
    out.proj = XMMatrixPerspectiveOffCenterLH(left, right, bottom, top, nearZ, farZ);
    out.viewer = eyePosition;
    return true;
}

XMFLOAT2 MirrorUV(const MirrorFrame& frame, const MirrorView& view, const XMFLOAT3& glassPoint)
{
    const XMVECTOR center = XMLoadFloat3(&frame.center);
    const XMVECTOR aim    = XMLoadFloat3(&frame.aim);
    const XMVECTOR eye    = XMLoadFloat3(&view.viewer);
    const XMVECTOR ray    = XMVectorSubtract(XMLoadFloat3(&glassPoint), eye);
    const float t = XMVectorGetX(XMVector3Dot(XMVectorSubtract(center, eye), aim)) /
                    XMVectorGetX(XMVector3Dot(ray, aim));
    const XMVECTOR clip = XMVector4Transform(XMVectorSetW(XMVectorAdd(eye, XMVectorScale(ray, t)), 1.0f),
                                             XMMatrixMultiply(view.view, view.proj));
    return { 0.5f + 0.5f * XMVectorGetX(clip) / XMVectorGetW(clip),
             0.5f - 0.5f * XMVectorGetY(clip) / XMVectorGetW(clip) };
}

bool MirrorRenderer::Init(Rhi::Device& device, RenderStateCache& cache, ShaderLibrary& shaders)
{
    const ShaderPermutation* perm = shaders.Get("Engine/Shaders/Mirror.hlsl");
    if (!perm)
    {
        SE_LOG_ERROR("MirrorRenderer: failed to compile Mirror.hlsl via ShaderLibrary");
        return false;
    }
    m_shaderPerm = perm;
    if (!m_cb.Create(device))
        return false;

    D3D11_DEPTH_STENCIL_DESC depth = {};
    depth.DepthEnable    = TRUE;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    depth.DepthFunc      = D3D11_COMPARISON_LESS;
    m_depthState = cache.GetDepthStencilState(depth);

    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode        = D3D11_FILL_SOLID;
    raster.CullMode        = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    m_rsState = cache.GetRasterizerState(raster);

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter        = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU      = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressV      = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressW      = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.MaxLOD        = D3D11_FLOAT32_MAX;
    SE_HR(D3D11(device)->CreateSamplerState(&sampler, &m_sampler));
    return true;
}

void MirrorRenderer::Draw(ID3D11DeviceContext* ctx, XMMATRIX viewProj, const MirrorFrame& frame,
                          const MirrorView& view, ID3D11ShaderResourceView* image, float reflectivity,
                          const std::vector<XMFLOAT2>& outline)
{
    MirrorCB cb = {};
    XMStoreFloat4x4(&cb.viewProj, XMMatrixTranspose(viewProj));
    XMStoreFloat4x4(&cb.imageViewProj, XMMatrixTranspose(XMMatrixMultiply(view.view, view.proj)));
    cb.viewer = { view.viewer.x, view.viewer.y, view.viewer.z, 1.0f };
    cb.aimPlane = { frame.aim.x, frame.aim.y, frame.aim.z,
                    frame.aim.x * frame.center.x + frame.aim.y * frame.center.y + frame.aim.z * frame.center.z };

    // Strip order: top-left, top-right, bottom-left, bottom-right as the viewer sees them.
    static constexpr float k_sx[4] = { -1.0f, 1.0f, -1.0f, 1.0f };
    static constexpr float k_sy[4] = {  1.0f, 1.0f, -1.0f, -1.0f };
    const XMVECTOR lifted = XMVectorAdd(XMLoadFloat3(&frame.center),
                                        XMVectorScale(XMLoadFloat3(&frame.normal), k_surfaceLift));
    for (int i = 0; i < 4; ++i)
    {
        const XMVECTOR corner = XMVectorAdd(lifted,
            XMVectorAdd(XMVectorScale(XMLoadFloat3(&frame.right), k_sx[i] * 0.5f * frame.width),
                        XMVectorScale(XMLoadFloat3(&frame.up),    k_sy[i] * 0.5f * frame.height)));
        XMFLOAT3 point;
        XMStoreFloat3(&point, corner);
        cb.corner[i] = { point.x, point.y, point.z, 1.0f };
    }
    const size_t corners = (std::min)(outline.size(), static_cast<size_t>(k_maxMirrorOutline));
    cb.params = { reflectivity, static_cast<float>(corners), 0.5f * frame.width, 0.5f * frame.height };
    for (size_t i = 0; i < corners; ++i)
    {
        float* slot = &cb.outline[i / 2].x + (i % 2) * 2;
        slot[0] = outline[i].x;
        slot[1] = outline[i].y;
    }
    m_cb.Update(ctx, cb);
    m_cb.BindVS(ctx, 0);
    m_cb.BindPS(ctx, 0);

    ctx->OMSetDepthStencilState(m_depthState, 0);
    ctx->RSSetState(m_rsState);
    ctx->VSSetShader(m_shaderPerm->vs.Get(), nullptr, 0);
    ctx->PSSetShader(m_shaderPerm->ps.Get(), nullptr, 0);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->PSSetShaderResources(0, 1, &image);
    ctx->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
    ctx->Draw(4, 0);

    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetState(nullptr);
    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
}

} // namespace SE
