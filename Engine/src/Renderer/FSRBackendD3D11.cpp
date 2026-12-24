#include "Renderer/FSRBackend.h"
#include "Engine/Core/Logger.h"

#include <d3d11.h>
#include <wrl/client.h>
#include <vector>
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <FidelityFX/host/backends/dx11/ffx_dx11.h>

using Microsoft::WRL::ComPtr;

namespace SE {

namespace {

void FfxMessageCallback(FfxMsgType type, const wchar_t* message)
{
    char buf[1024];
    size_t converted = 0;
    wcstombs_s(&converted, buf, message, _TRUNCATE);
    if (type == FFX_MESSAGE_TYPE_ERROR)
        SE_LOG_ERROR("[FSR] %s", buf);
    else
        SE_LOG_WARN("[FSR] %s", buf);
}

ID3D11Resource* Raw(Rhi::Texture* texture)
{
    return static_cast<ID3D11Texture2D*>(texture->Native());
}

FfxResource WrapResource(ID3D11Resource* resource, const wchar_t* name,
                         FfxResourceStates state = FFX_RESOURCE_STATE_COMPUTE_READ)
{
    return ffxGetResourceDX11_Fsr31(resource, GetFfxResourceDescriptionDX11(resource), name, state);
}

bool CreateSharedTexture(ID3D11Device* device, const FfxCreateResourceDescription& desc,
                         UINT bindFlags, DXGI_FORMAT format, ComPtr<ID3D11Texture2D>& outTex)
{
    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = desc.resourceDescription.width;
    td.Height           = desc.resourceDescription.height;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = format;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = bindFlags;

    HRESULT hr = device->CreateTexture2D(&td, nullptr, outTex.ReleaseAndGetAddressOf());
    if (FAILED(hr))
    {
        SE_LOG_ERROR("FSR: failed to create shared texture (%ux%u)", td.Width, td.Height);
        return false;
    }
    return true;
}

struct Backend final : FSRUpscaler::Impl
{
    ~Backend() override
    {
        if (contextValid)
            ffxFsr3UpscalerContextDestroy(&context);
    }

    void SetVelocityFactor(float factor) override
    {
        ffxFsr3UpscalerSetConstant(&context, FFX_FSR3UPSCALER_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR, &factor);
    }

    void Dispatch(Rhi::CommandList& commands, const FSRUpscaler::DispatchParams& params, DirectX::XMFLOAT2 jitter,
                  bool reset) override;

    FfxInterface            backend = {};
    FfxFsr3UpscalerContext  context = {};
    std::vector<uint8_t>    scratch;
    bool                    contextValid = false;
    ComPtr<ID3D11Texture2D> dilatedDepth, dilatedMotionVectors, reconstructedPrevDepth;
};

void Backend::Dispatch(Rhi::CommandList& commands, const FSRUpscaler::DispatchParams& params, DirectX::XMFLOAT2 jitter,
                       bool reset)
{
    FfxFsr3UpscalerDispatchDescription d = {};
    d.commandList   = ffxGetCommandListDX11(static_cast<ID3D11DeviceContext*>(commands.Native()));
    d.color         = WrapResource(Raw(params.color), L"FSR_Color");
    d.depth         = WrapResource(Raw(params.depth), L"FSR_Depth");
    d.motionVectors = WrapResource(Raw(params.motionVectors), L"FSR_Velocity");
    d.exposure      = {};
    d.reactive      = {};
    d.transparencyAndComposition = {};
    d.dilatedDepth = WrapResource(dilatedDepth.Get(), L"FSR_DilatedDepth",
                                  FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    d.dilatedMotionVectors = WrapResource(dilatedMotionVectors.Get(), L"FSR_DilatedMVs",
                                          FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    d.reconstructedPrevNearestDepth = WrapResource(reconstructedPrevDepth.Get(), L"FSR_ReconPrevDepth",
                                                   FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    d.output = WrapResource(Raw(params.output), L"FSR_Output", FFX_RESOURCE_STATE_UNORDERED_ACCESS);

    d.jitterOffset = { jitter.x, jitter.y };
    // Velocity buffer stores (currUV - prevUV); FSR wants pixels pointing
    // from current to previous, so scale by the negated render size.
    d.motionVectorScale = { -static_cast<float>(renderWidth),
                            -static_cast<float>(renderHeight) };
    d.renderSize  = { renderWidth, renderHeight };
    d.upscaleSize = { displayWidth, displayHeight };

    d.enableSharpening = params.sharpen;
    d.sharpness        = params.sharpness;
    d.frameTimeDelta   = params.frameTimeSeconds * 1000.0f;
    d.preExposure      = params.preExposure;
    d.reset            = reset;
    d.cameraNear       = params.cameraNear;
    d.cameraFar        = params.cameraFar;
    d.cameraFovAngleVertical = params.cameraFovY;
    d.viewSpaceToMetersFactor = 1.0f;

    const FfxErrorCode err = ffxFsr3UpscalerContextDispatch(&context, &d);
    if (err != FFX_OK)
        SE_LOG_ERROR("FSR: dispatch failed (%d)", static_cast<int>(err));
}

} // namespace

std::unique_ptr<FSRUpscaler::Impl> FSRUpscaler::Impl::CreateD3D11(Rhi::Device& device, uint32_t renderWidth,
                                                                  uint32_t renderHeight, uint32_t displayWidth,
                                                                  uint32_t displayHeight)
{
    auto impl = std::make_unique<Backend>();
    impl->renderWidth   = renderWidth;
    impl->renderHeight  = renderHeight;
    impl->displayWidth  = displayWidth;
    impl->displayHeight = displayHeight;
    auto* native = static_cast<ID3D11Device*>(device.Native());
    const size_t scratchSize = ffxGetScratchMemorySizeDX11(FFX_FSR3UPSCALER_CONTEXT_COUNT);
    impl->scratch.resize(scratchSize);

    FfxErrorCode err = ffxGetInterfaceDX11(&impl->backend, ffxGetDeviceDX11_Fsr31(native),
                                           impl->scratch.data(), scratchSize,
                                           FFX_FSR3UPSCALER_CONTEXT_COUNT);
    if (err != FFX_OK)
    {
        SE_LOG_ERROR("FSR: ffxGetInterfaceDX11 failed (%d)", static_cast<int>(err));
        return nullptr;
    }

    FfxFsr3UpscalerContextDescription desc = {};
    desc.flags = FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE |
                 FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE;
#if defined(SE_DEBUG)
    desc.flags |= FFX_FSR3UPSCALER_ENABLE_DEBUG_CHECKING;
#endif
    desc.maxRenderSize  = { renderWidth, renderHeight };
    desc.maxUpscaleSize = { displayWidth, displayHeight };
    desc.fpMessage      = FfxMessageCallback;
    desc.backendInterface = impl->backend;

    err = ffxFsr3UpscalerContextCreate(&impl->context, &desc);
    if (err != FFX_OK)
    {
        SE_LOG_ERROR("FSR: context create failed (%d)", static_cast<int>(err));
        return nullptr;
    }
    impl->contextValid = true;

    // FSR 3.1 requires the app to allocate three shared intermediate textures.
    FfxFsr3UpscalerSharedResourceDescriptions shared = {};
    ffxFsr3UpscalerGetSharedResourceDescriptions(&impl->context, &shared);

    bool ok = true;
    ok &= CreateSharedTexture(native, shared.dilatedDepth,
                              D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                              DXGI_FORMAT_R32_FLOAT, impl->dilatedDepth);
    ok &= CreateSharedTexture(native, shared.dilatedMotionVectors,
                              D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                              DXGI_FORMAT_R16G16_FLOAT, impl->dilatedMotionVectors);
    ok &= CreateSharedTexture(native, shared.reconstructedPrevNearestDepth,
                              D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                              DXGI_FORMAT_R32_UINT, impl->reconstructedPrevDepth);
    if (!ok)
        return nullptr;
    SE_LOG_INFO("FSR 3.1 upscaler initialized: %ux%u -> %ux%u", renderWidth, renderHeight, displayWidth, displayHeight);
    return impl;
}

} // namespace SE
