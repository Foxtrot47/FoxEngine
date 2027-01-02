#include "RHI/Vulkan/FrameGeneration.h"
#include "Renderer/FidelityFX.h"
#include "Renderer/FSRVulkan.h"
#include <algorithm>
#include <framegeneration/include/ffx_framegeneration.h>
#include <framegeneration/include/vk/ffx_api_framegeneration_vk.h>

namespace SE::Rhi {

namespace {

struct FsrFrameGeneration final : FrameGeneration
{
    explicit FsrFrameGeneration(const FidelityFX& l) : library(l) {}

    ~FsrFrameGeneration() override
    {
        if (generator)
        {
            Configure(false, {});
            library.destroy(&generator, nullptr);
        }
        if (!context)
            return;
        ffxDispatchDescFrameGenerationSwapChainWaitForPresentsVK wait = {};
        wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FGSWAPCHAIN_WAIT_FOR_PRESENTS_VK;
        library.dispatch(&context, &wait.header);
        if (presentCount)
            SE_LOG_INFO("Frame generation stopped: %llu frames rendered, %llu presented",
                        static_cast<unsigned long long>(frameId - 1), static_cast<unsigned long long>(presentCount(swapchain)));
        library.destroy(&context, nullptr);
        if (destroySwapchain && swapchain)
            destroySwapchain(native.device, swapchain, nullptr, nullptr);
    }

    bool Init(const VkQueue (&queues)[k_queues], uint32_t family, const VkSwapchainCreateInfoKHR& info, Format format)
    {
        extent = info.imageExtent;
        ffxCreateContextDescFrameGenerationSwapChainVersionVK swapVersion = {};
        swapVersion.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_VK;
        swapVersion.version = FFX_FRAMEGENERATION_SWAPCHAIN_VK_VERSION;
        ffxCreateContextDescFrameGenerationSwapChainVK swap = {};
        swap.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK, &swapVersion.header };
        swap.physicalDevice    = native.physicalDevice;
        swap.device            = native.device;
        swap.swapchain         = &swapchain;
        swap.createInfo        = info;
        swap.gameQueue         = { queues[0], family, nullptr };
        swap.asyncComputeQueue = { queues[1], family, nullptr };
        swap.presentQueue      = { queues[2], family, nullptr };
        swap.imageAcquireQueue = { queues[3], family, nullptr };
        if (!Ok(library.create(&context, &swap.header, nullptr), "creating the swap chain"))
        {
            context = nullptr;
            return false;
        }
        ffxQueryDescSwapchainReplacementFunctionsVK functions = {};
        functions.header.type = FFX_API_QUERY_DESC_TYPE_FGSWAPCHAIN_FUNCTIONS_VK;
        const bool queried = Ok(library.query(&context, &functions.header), "querying the swap chain");
        destroySwapchain = functions.pOutDestroySwapchainFFXAPI;
        getImages        = functions.pOutGetSwapchainImagesKHR;
        acquire          = functions.pOutAcquireNextImageKHR;
        present          = functions.pOutQueuePresentKHR;
        presentCount     = functions.pOutGetLastPresentCountFFXAPI;
        if (!queried || !destroySwapchain || !getImages || !acquire || !present)
            return false;

        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        backend.deviceContext = { native.device, native.physicalDevice, vkGetDeviceProcAddr };
        version.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION, &backend.header };
        version.version = FFX_FRAMEGENERATION_VERSION;
        desc.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, &version.header };
        desc.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED;
        desc.displaySize = desc.maxRenderSize = { extent.width, extent.height };
        desc.backBufferFormat = format == Format::BGRA8_UNorm ? FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM
                                                              : FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
        if (!Ok(library.create(&generator, &desc.header, nullptr), "creating the context"))
        {
            generator = nullptr;
            return false;
        }
        ffxQueryGetProviderVersion provider = {};
        provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        library.query(&generator, &provider.header);
        SE_LOG_INFO("FSR %s frame generation initialized: %ux%u", provider.versionName ? provider.versionName : "?",
                    extent.width, extent.height);
        return true;
    }

    void Prepare(VkCommandBuffer commands, const GenerateFrameDesc& frame, const Texture& scene) override
    {
        const FfxApiResource hudless = Resource(&scene, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_READ_ONLY);
        if (!Configure(true, hudless))
            return;
        const VkImage depth = (VkImage)frame.depth->Native();
        MoveDepth(commands, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        const float width = static_cast<float>(frame.depth->Desc().width), height = static_cast<float>(frame.depth->Desc().height);
        ffxDispatchDescFrameGenerationPrepareV2 d = {};
        d.header.type       = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
        d.frameID           = frameId;
        d.commandList       = commands;
        d.renderSize        = { frame.depth->Desc().width, frame.depth->Desc().height };
        d.jitterOffset      = { frame.jitter[0], frame.jitter[1] };
        d.motionVectorScale = { -width, -height }; // the engine stores current - previous, in UV
        d.frameTimeDelta    = frame.frameTimeSeconds * 1000.0f;
        d.reset             = frame.reset;
        d.cameraNear        = frame.cameraNear;
        d.cameraFar         = frame.cameraFar;
        d.cameraFovAngleVertical  = frame.cameraFovY;
        d.viewSpaceToMetersFactor = 1.0f;
        d.depth         = Resource(frame.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_DEPTHTARGET);
        d.motionVectors = Resource(frame.motionVectors, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_READ_ONLY);
        std::copy_n(frame.cameraPosition, 3, d.cameraPosition);
        std::copy_n(frame.cameraUp, 3, d.cameraUp);
        std::copy_n(frame.cameraRight, 3, d.cameraRight);
        std::copy_n(frame.cameraForward, 3, d.cameraForward);
        prepared = Ok(library.dispatch(&generator, &d.header), "preparing a frame");

        MoveDepth(commands, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    }

    VkResult Present(VkQueue queue, const VkPresentInfoKHR& info) override
    {
        if (!prepared && enabled)
            Configure(false, {});
        prepared = false;
        ++frameId;
        return present(queue, &info);
    }

private:
    bool Configure(bool generate, const FfxApiResource& hudless)
    {
        ffxConfigureDescFrameGeneration c = {};
        c.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        c.swapChain   = swapchain;
        c.frameGenerationCallback = [](ffxDispatchDescFrameGeneration* params, void* user) {
            auto& self = *static_cast<FsrFrameGeneration*>(user);
            return self.library.dispatch(&self.generator, &params->header);
        };
        c.frameGenerationCallbackUserContext = this;
        c.frameGenerationEnabled = generate;
        c.HUDLessColor   = hudless;
        c.generationRect = { 0, 0, static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height) };
        c.frameID        = frameId;
        const bool ok = Ok(library.configure(&generator, &c.header), "configuring");
        enabled = generate && ok;
        return ok;
    }

    bool Ok(ffxReturnCode_t code, const char* what)
    {
        if (code != FFX_API_RETURN_OK && code != lastError)
            SE_LOG_ERROR("FSR frame generation: %s failed (%u)", what, code);
        lastError = code;
        return code == FFX_API_RETURN_OK;
    }

public:
    const FidelityFX& library;
    VulkanNative      native;

private:
    ffxContext      context = nullptr;   // the swap chain
    ffxContext      generator = nullptr;
    VkExtent2D      extent = {};
    uint64_t        frameId = 1;
    bool            prepared = false; // this frame
    bool            enabled = false;
    ffxReturnCode_t lastError = FFX_API_RETURN_OK; // logged once, not every frame
    PFN_vkDestroySwapchainFFXAPI destroySwapchain = nullptr;
    PFN_vkQueuePresentKHR        present = nullptr;
    PFN_getLastPresentCountFFXAPI presentCount = nullptr;

    // How the generator was made; the library may point into these as long as it lives.
    ffxCreateContextDescFrameGeneration        desc = {};
    ffxCreateContextDescFrameGenerationVersion version = {};
    ffxCreateBackendVKDesc                     backend = {};
};

} // namespace

std::unique_ptr<FrameGeneration> FrameGeneration::Create(const VulkanNative& native, const VkQueue (&queues)[k_queues],
                                                         uint32_t family, const VkSwapchainCreateInfoKHR& info, Format format)
{
    const FidelityFX* library = FidelityFX::Get();
    if (!library)
    {
        SE_LOG_WARN("Frame generation is not available (no FidelityFX library)");
        return nullptr;
    }
    auto generation = std::make_unique<FsrFrameGeneration>(*library);
    generation->native = native;
    if (!generation->Init(queues, family, info, format))
        return nullptr;
    return generation;
}

} // namespace SE::Rhi
