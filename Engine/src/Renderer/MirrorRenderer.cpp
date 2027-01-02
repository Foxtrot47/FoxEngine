#include "Engine/Renderer/MirrorRenderer.h"
#include "Engine/Renderer/ForwardPipeline.h"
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
    const float scale = farZ / distance; // the planes trade places (CameraComponent::GetProjectionMatrix)
    const float left   = (std::min)((std::min)(px[0], px[1]), (std::min)(px[2], px[3])) * scale;
    const float right  = (std::max)((std::max)(px[0], px[1]), (std::max)(px[2], px[3])) * scale;
    const float bottom = (std::min)((std::min)(py[0], py[1]), (std::min)(py[2], py[3])) * scale;
    const float top    = (std::max)((std::max)(py[0], py[1]), (std::max)(py[2], py[3])) * scale;
    out.proj = XMMatrixPerspectiveOffCenterLH(left, right, bottom, top, farZ, nearZ);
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

bool MirrorRenderer::Init(Rhi::Device& device)
{
    Rhi::GraphicsPipelineDesc desc;
    desc.vertex      = { "Engine/Shaders/Mirror.hlsl", "VS_Main", {} };
    desc.pixel       = { "Engine/Shaders/Mirror.hlsl", "PS_Main", {} };
    desc.topology    = Rhi::Topology::TriangleStrip;
    desc.raster.cull = Rhi::Cull::None;
    desc.depth       = { true, true, Rhi::Compare::Greater };
    desc.name        = "mirror";
    ForwardPipeline::SetTargets(desc, /*motion=*/true);
    m_pipeline = device.CreatePipeline(desc);
    m_sampler  = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    return m_pipeline && m_sampler;
}

void MirrorRenderer::Draw(Rhi::Device& device, XMMATRIX viewProj, const MirrorFrame& frame,
                          const MirrorView& view, const Rhi::TextureView& image, float reflectivity,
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

    Rhi::CommandList& commands = device.Commands();
    commands.SetPipeline(m_pipeline);
    commands.SetPassBindings(Rhi::Bindings().Constants(0, device.Constants(cb)).Texture(0, image).Sampler(0, m_sampler));
    commands.Draw(4);
}

} // namespace SE
