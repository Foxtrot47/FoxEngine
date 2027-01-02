#include "Engine/Renderer/SkyboxRenderer.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Renderer/ForwardPipeline.h"
#include <algorithm>
#include <cmath>

namespace SE {

bool SkyboxRenderer::Init(Rhi::Device& device)
{
    Rhi::GraphicsPipelineDesc desc;
    desc.vertex      = { "Engine/Shaders/Skybox.hlsl", "VS_Main", {} };
    desc.pixel       = { "Engine/Shaders/Skybox.hlsl", "PS_Main", {} };
    desc.attributes  = { { "POSITION", 0, Rhi::Format::RGB32_Float, 0, 0 } };
    desc.streams     = { { sizeof(DirectX::XMFLOAT3) } };
    desc.raster.cull = Rhi::Cull::None; // the camera is inside the cube
    desc.depth       = { true, false, Rhi::Compare::GreaterEqual }; // at depth 0, over a cleared buffer
    desc.name        = "skybox";
    for (int motion = 0; motion < 2; ++motion)
    {
        ForwardPipeline::SetTargets(desc, motion != 0);
        m_pipelines[motion] = device.CreatePipeline(desc);
    }
    // Wrap U (longitude), clamp V (avoid seam at poles)
    m_sampler = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Wrap,
                                       Rhi::AddressMode::Clamp });
    if (!m_pipelines[0] || !m_pipelines[1] || !m_sampler)
        return false;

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
        !loadSkyTexture("Engine/Textures/Sky/StarsMilkyWay.dds", m_starsTexture))
        return false;

    return true;
}

void SkyboxRenderer::Draw(Rhi::Device& device, DirectX::XMMATRIX view, DirectX::XMMATRIX proj,
                          const DirectX::XMMATRIX* currViewProjNoJitter,
                          const DirectX::XMMATRIX* prevViewProjNoJitter)
{
    if (!m_panorama.texture) return;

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

    Rhi::Bindings bindings;
    bindings.Constants(0, device.Constants(cb)).Texture(0, m_panorama).Sampler(0, m_sampler);
    if (showDiscs)
        bindings.Texture(1, m_sunTexture.SrgbView()).Texture(2, m_moonTexture.SrgbView()).Texture(3, m_starsTexture.SrgbView());
    Rhi::CommandList& commands = device.Commands();
    commands.SetPipeline(m_pipelines[currViewProjNoJitter ? 1 : 0]);
    commands.SetPassBindings(bindings);
    commands.SetVertexBuffer(0, m_cubeVB.Slice());
    commands.SetIndexBuffer(m_cubeIB.Slice(), Rhi::Format::R32_UInt);
    commands.DrawIndexed(m_cubeIB.GetCount());
}

} // namespace SE
