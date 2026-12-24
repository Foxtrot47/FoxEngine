#pragma once
#include <DirectXMath.h>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/IndexBuffer.h"
#include "Engine/Renderer/Texture2D.h"
#include "Engine/Renderer/VertexBuffer.h"

namespace SE {

class SkyboxRenderer
{
public:
    bool Init(Rhi::Device& device);
    // Not owned; empty draws no sky.
    void SetPanorama(const Rhi::TextureView& panorama) { m_panorama = panorama; }

    // Strip translation from view, draw unit cube at far plane. Optional unjittered
    // current/previous view-proj matrices (translation already stripped) drive sky
    // motion vectors so FSR/TAA reproject the sun, moon and stars cleanly; with them the
    // pass has the scene, normal and velocity targets, without them only the scene's.
    void Draw(Rhi::Device& device, DirectX::XMMATRIX view, DirectX::XMMATRIX proj,
              const DirectX::XMMATRIX* currViewProjNoJitter = nullptr,
              const DirectX::XMMATRIX* prevViewProjNoJitter = nullptr);

    float intensity       = 1.0f; // linear radiance scale (shared with EnvironmentLighting)
    float rotationDegrees = 0.0f; // yaw about +Y (shared with EnvironmentLighting)
    bool  useRotation     = true; // false in procedural mode (orientation comes from sun azimuth)

    // Sun/moon discs and night starfield/Milky Way: composited over the panorama
    // (procedural sky only), textured from Engine/Textures/Sky/{Sun,Moon,StarsMilkyWay}.jpg.
    // Set once per frame by SceneRuntime::UpdateSkyDiscs from the current sun position.
    bool  showDiscs           = false;
    DirectX::XMFLOAT3 sunDir  = { 0.0f, 1.0f, 0.0f };
    DirectX::XMFLOAT3 sunColor = { 0.0f, 0.0f, 0.0f };  // rendered disc radiance
    float sunAngularRadiusDeg = 0.27f; // true angular radius ~0.266 deg (diameter ~0.53 deg)
    DirectX::XMFLOAT3 moonDir  = { 0.0f, 1.0f, 0.0f };
    DirectX::XMFLOAT3 moonColor = { 0.0f, 0.0f, 0.0f };
    float moonAngularRadiusDeg = 1.0f; // enlarged for wide-FOV readability and visible maria
    float starScale            = 0.0f; // linear radiance scale for StarsMilkyWay.jpg
    float skyTurbidity         = 1.0f; // aerosol multiplier for horizon star extinction
    // Set per frame: the panorama's radiance -> pre-exposed HDR multiplier
    // (pre-exposure / its storage scale), the sun and moon discs'
    // (ToneMap::SelfLitScale of their true radiance) and the stars' (the
    // pre-exposure: they must follow the sky through eye adaptation, or a fixed
    // starfield shows its 8-bit texture over a still-dark sky after a fast change).
    float panoramaScale        = 1.0f;
    float selfLitScale         = 1.0f;
    float preExposure          = 1.0f;

private:
    struct SkyboxCB
    {
        DirectX::XMFLOAT4X4 viewProjNoTrans;
        DirectX::XMFLOAT4X4 currViewProjNoJitter;
        DirectX::XMFLOAT4X4 prevViewProjNoJitter;
        float rotationCos = 1.0f;
        float rotationSin = 0.0f;
        float intensity   = 1.0f;
        float showDiscs   = 0.0f;

        DirectX::XMFLOAT3 sunDir  = { 0.0f, 1.0f, 0.0f }; float sunCosRadius  = -1.0f;
        DirectX::XMFLOAT3 moonDir = { 0.0f, 1.0f, 0.0f }; float moonCosRadius = -1.0f;
        DirectX::XMFLOAT3 sunColor  = {}; float starScale    = 0.0f;
        DirectX::XMFLOAT3 moonColor = {}; float skyTurbidity = 1.0f;
        float panoramaScale = 1.0f;
        float selfLitScale  = 1.0f;
        float preExposure   = 1.0f;
        float _pad          = 0.0f;
    };
    static_assert(sizeof(SkyboxCB) == 288, "SkyboxCB must match Skybox.hlsl");

    Rhi::PipelinePtr m_pipelines[2]; // [1] with normal and velocity targets
    Rhi::SamplerPtr  m_sampler;
    VertexBuffer     m_cubeVB;
    IndexBuffer      m_cubeIB;
    Rhi::TextureView m_panorama;
    Texture2D        m_sunTexture;
    Texture2D        m_moonTexture;
    Texture2D        m_starsTexture;
};

} // namespace SE
