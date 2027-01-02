#include "Renderer/FSRBackend.h"
#include "Engine/Core/Logger.h"
#include "RHI/Vulkan/VulkanNative.h"
#include "Renderer/FSRVulkan.h"
#include <cstdint>
#include <memory>
#include <string>
#include <api/include/ffx_api.h>
#include <upscalers/fsr3/include/ffx_fsr3upscaler.h>
#include <backend/vk/ffx_vk.h>

// FSR 3.1 built from AMD's published source, where the signed libraries do not run.
FfxErrorCode GetResourceSizeFromDescription(FfxDevice device, const FfxCreateResourceDescription* description,
                                            uint64_t* sizeInBytes, uint64_t* alignment)
{
    return ffxGetResourceSizeFromDescriptionVK(device, description, sizeInBytes, alignment);
}

namespace SE {

namespace {

void OnMessage(FfxApiMsgType type, const wchar_t* message)
{
    std::string text;
    for (; *message; ++message)
        text += *message < 128 ? static_cast<char>(*message) : '?';
    if (type == FFX_API_MESSAGE_TYPE_ERROR)
        SE_LOG_ERROR("[FSR] %s", text.c_str());
    else
        SE_LOG_WARN("[FSR] %s", text.c_str());
}

struct Backend final : FSRUpscaler::Impl
{
    ~Backend() override
    {
        if (!contextValid)
            return;
        device->WaitIdle(); // it frees its objects at once
        ffxFsr3UpscalerContextDestroy(&context);
    }

    void SetVelocityFactor(float factor) override
    {
        ffxFsr3UpscalerSetConstant(&context, FFX_FSR3UPSCALER_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR, &factor);
    }

    bool CreateShared(Rhi::TexturePtr& texture, Rhi::Format format, const char* name)
    {
        Rhi::TextureDesc desc;
        desc.width  = renderWidth;
        desc.height = renderHeight;
        desc.format = format;
        desc.usage  = Rhi::Usage::Storage | Rhi::Usage::ShaderRead;
        desc.name   = name;
        texture = device->CreateTexture(desc);
        return texture != nullptr;
    }

    void Dispatch(Rhi::CommandList& commands, const FSRUpscaler::DispatchParams& params, DirectX::XMFLOAT2 jitter,
                  bool reset) override
    {
        if (!sharedReady)
        {
            for (const Rhi::TexturePtr& texture : { dilatedDepth, dilatedMotionVectors, reconstructedPrevDepth })
            {
                const Rhi::Barrier barrier = { texture.get(), nullptr, Rhi::State::Undefined, Rhi::State::Storage };
                commands.Barriers(&barrier, 1);
            }
            sharedReady = true;
        }
        const auto native = static_cast<VkCommandBuffer>(commands.Native());
        const VkImage depth = (VkImage)params.depth->Native();
        MoveDepth(native, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        constexpr uint32_t k_read = FFX_API_RESOURCE_STATE_COMPUTE_READ, k_write = FFX_API_RESOURCE_STATE_UNORDERED_ACCESS;
        FfxFsr3UpscalerDispatchDescription d = {};
        d.commandList   = ffxGetCommandListVK(native);
        d.color         = Resource(params.color, k_read, FFX_API_RESOURCE_USAGE_READ_ONLY);
        d.depth         = Resource(params.depth, k_read, FFX_API_RESOURCE_USAGE_DEPTHTARGET);
        d.motionVectors = Resource(params.motionVectors, k_read, FFX_API_RESOURCE_USAGE_READ_ONLY);
        d.dilatedDepth  = Resource(dilatedDepth.get(), k_write, FFX_API_RESOURCE_USAGE_UAV);
        d.dilatedMotionVectors = Resource(dilatedMotionVectors.get(), k_write, FFX_API_RESOURCE_USAGE_UAV);
        d.reconstructedPrevNearestDepth = Resource(reconstructedPrevDepth.get(), k_write, FFX_API_RESOURCE_USAGE_UAV);
        d.output        = Resource(params.output, k_write, FFX_API_RESOURCE_USAGE_UAV);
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
        if (const FfxErrorCode code = ffxFsr3UpscalerContextDispatch(&context, &d); code != FFX_OK)
            SE_LOG_ERROR("FSR: dispatch failed (%d)", static_cast<int>(code));

        MoveDepth(native, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    }

    Rhi::Device*                device = nullptr;
    FfxFsr3UpscalerContext      context = {};
    std::unique_ptr<uint64_t[]> scratch;
    bool                        contextValid = false;
    bool                        sharedReady = false;
    Rhi::TexturePtr             dilatedDepth, dilatedMotionVectors, reconstructedPrevDepth;
};

} // namespace

std::unique_ptr<FSRUpscaler::Impl> FSRUpscaler::Impl::Create(Rhi::Device& device, uint32_t renderWidth,
                                                                   uint32_t renderHeight, uint32_t displayWidth,
                                                                   uint32_t displayHeight, bool)
{
    auto impl = std::make_unique<Backend>();
    impl->device        = &device;
    impl->renderWidth   = renderWidth;
    impl->renderHeight  = renderHeight;
    impl->displayWidth  = displayWidth;
    impl->displayHeight = displayHeight;
    if (!impl->CreateShared(impl->dilatedDepth, Rhi::Format::R32_Float, "FSR dilated depth") ||
        !impl->CreateShared(impl->dilatedMotionVectors, Rhi::Format::RG16_Float, "FSR dilated motion") ||
        !impl->CreateShared(impl->reconstructedPrevDepth, Rhi::Format::R32_UInt, "FSR previous depth"))
        return nullptr;

    const auto& native = *static_cast<const Rhi::VulkanNative*>(device.Native());
    VkDeviceContext vulkan = { native.device, native.physicalDevice, vkGetDeviceProcAddr };
    const size_t scratchSize = ffxGetScratchMemorySizeVK(native.physicalDevice, FFX_FSR3UPSCALER_CONTEXT_COUNT);
    impl->scratch = std::make_unique<uint64_t[]>((scratchSize + 7) / 8);
    FfxFsr3UpscalerContextDescription desc = {};
    FfxErrorCode code = ffxGetInterfaceVK(&desc.backendInterface, ffxGetDeviceVK(&vulkan), impl->scratch.get(), scratchSize,
                                          FFX_FSR3UPSCALER_CONTEXT_COUNT);
    if (code == FFX_OK)
    {
        desc.flags = FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE | FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE |
                     FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED;
#ifdef SE_DEBUG
        desc.flags |= FFX_FSR3UPSCALER_ENABLE_DEBUG_CHECKING;
#endif
        desc.maxRenderSize  = { renderWidth, renderHeight };
        desc.maxUpscaleSize = { displayWidth, displayHeight };
        desc.fpMessage      = OnMessage;
        code = ffxFsr3UpscalerContextCreate(&impl->context, &desc);
    }
    if (code != FFX_OK)
    {
        SE_LOG_WARN("FSR is not available (error %d); rendering at full resolution", static_cast<int>(code));
        return nullptr;
    }
    impl->contextValid = true;
    SE_LOG_INFO("FSR 3.1 (from source) upscaler initialized: %ux%u -> %ux%u", renderWidth, renderHeight, displayWidth,
                displayHeight);
    return impl;
}

} // namespace SE
