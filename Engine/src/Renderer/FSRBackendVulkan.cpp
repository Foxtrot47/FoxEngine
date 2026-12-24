#include "Renderer/FSRBackend.h"
#include "Engine/Core/Logger.h"
#include "RHI/Vulkan/VulkanNative.h"
#include <array>
#include <cstdlib>
#include <string>
#include <vector>
#include <SDL3/SDL_loadso.h>
#include <api/include/ffx_api.h>
#include <api/include/vk/ffx_api_vk.h>
#include <upscalers/include/ffx_upscale.h>

namespace SE {

namespace {

// AMD's loader, which finds the upscaler library beside it. Loaded at the first use, so a
// program runs without the libraries as long as it does not use FSR.
struct Library
{
    PfnFfxCreateContext  create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxConfigure      configure = nullptr;
    PfnFfxQuery          query = nullptr;
    PfnFfxDispatch       dispatch = nullptr;

    static const Library* Get()
    {
        static const Library library = Load();
        const bool complete = library.create && library.destroy && library.configure && library.query && library.dispatch;
        return complete ? &library : nullptr;
    }

private:
    static Library Load()
    {
        Library library;
        SDL_SharedObject* object = SDL_LoadObject("amd_fidelityfx_loader_vk.dll"); // kept until the process ends
        if (!object)
            return library;
        library.create    = reinterpret_cast<PfnFfxCreateContext>(SDL_LoadFunction(object, "ffxCreateContext"));
        library.destroy   = reinterpret_cast<PfnFfxDestroyContext>(SDL_LoadFunction(object, "ffxDestroyContext"));
        library.configure = reinterpret_cast<PfnFfxConfigure>(SDL_LoadFunction(object, "ffxConfigure"));
        library.query     = reinterpret_cast<PfnFfxQuery>(SDL_LoadFunction(object, "ffxQuery"));
        library.dispatch  = reinterpret_cast<PfnFfxDispatch>(SDL_LoadFunction(object, "ffxDispatch"));
        return library;
    }
};

void OnMessage(uint32_t type, const wchar_t* message)
{
    std::string text;
    for (; *message; ++message)
        text += *message < 128 ? static_cast<char>(*message) : '?';
    if (type == FFX_API_MESSAGE_TYPE_ERROR)
        SE_LOG_ERROR("[FSR] %s", text.c_str());
    else
        SE_LOG_WARN("[FSR] %s", text.c_str());
}

FfxApiResource Resource(const Rhi::Texture* texture, uint32_t state, uint32_t usage)
{
    const Rhi::TextureDesc& desc = texture->Desc();
    FfxApiResource resource = {};
    resource.resource = texture->Native();
    resource.state = state;
    resource.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    resource.description.format = desc.format == Rhi::Format::RGBA16_Float ? FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT
                                : desc.format == Rhi::Format::RG16_Float   ? FFX_API_SURFACE_FORMAT_R16G16_FLOAT
                                                                           : FFX_API_SURFACE_FORMAT_R32_FLOAT;
    resource.description.width = desc.width;
    resource.description.height = desc.height;
    resource.description.depth = 1;
    resource.description.mipCount = 1;
    resource.description.usage = usage;
    return resource;
}

// The newest version before FSR 4, whose networks need a recent GPU and more time; 0 = none.
uint64_t AnalyticVersion(const Library& library, VkDeviceContext& device)
{
    uint64_t count = 0;
    ffxQueryDescGetVersions query = {};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    query.device = &device;
    query.outputCount = &count;
    library.query(nullptr, &query.header);
    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    query.versionIds = ids.data();
    query.versionNames = names.data();
    library.query(nullptr, &query.header);
    uint64_t best = 0;
    std::array<unsigned long, 3> newest = {};
    for (size_t i = 0; i < count; ++i)
    {
        std::array<unsigned long, 3> version = {}; // "3.1.6"
        char* rest = const_cast<char*>(names[i]);
        for (unsigned long& part : version)
        {
            part = std::strtoul(rest, &rest, 10);
            rest += *rest == '.';
        }
        if (version[0] < 4 && version > newest)
        {
            newest = version;
            best = ids[i];
        }
    }
    return best;
}

struct Backend final : FSRUpscaler::Impl
{
    explicit Backend(const Library& l) : library(l) {}
    ~Backend() override
    {
        if (!context)
            return;
        device->WaitIdle(); // it frees its objects at once
        library.destroy(&context, nullptr);
    }

    void SetVelocityFactor(float factor) override
    {
        ffxConfigureDescUpscaleKeyValue value = {};
        value.header.type = FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE;
        value.key = FFX_API_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR;
        value.ptr = &factor;
        library.configure(&context, &value.header);
    }

    void Dispatch(Rhi::CommandList& commands, const FSRUpscaler::DispatchParams& params, DirectX::XMFLOAT2 jitter,
                  bool reset) override
    {
        const auto native = static_cast<VkCommandBuffer>(commands.Native());
        // FSR expects the layout of colour textures; the engine reads depth in another one.
        const VkImage depth = (VkImage)params.depth->Native();
        MoveDepth(native, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        ffxDispatchDescUpscale d = {};
        d.header.type   = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        d.commandList   = native;
        d.color         = Resource(params.color, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_READ_ONLY);
        d.depth         = Resource(params.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_DEPTHTARGET);
        d.motionVectors = Resource(params.motionVectors, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_READ_ONLY);
        d.output        = Resource(params.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS, FFX_API_RESOURCE_USAGE_UAV);
        d.jitterOffset  = { jitter.x, jitter.y };
        // Velocity buffer stores (currUV - prevUV); FSR wants pixels pointing
        // from current to previous, so scale by the negated render size.
        d.motionVectorScale = { -static_cast<float>(renderWidth), -static_cast<float>(renderHeight) };
        d.renderSize        = { renderWidth, renderHeight };
        d.upscaleSize       = { displayWidth, displayHeight };
        d.enableSharpening  = params.sharpen;
        d.sharpness         = params.sharpness;
        d.frameTimeDelta    = params.frameTimeSeconds * 1000.0f;
        d.preExposure       = params.preExposure;
        d.reset             = reset;
        d.cameraNear        = params.cameraNear;
        d.cameraFar         = params.cameraFar;
        d.cameraFovAngleVertical  = params.cameraFovY;
        d.viewSpaceToMetersFactor = 1.0f;
        if (const ffxReturnCode_t code = library.dispatch(&context, &d.header); code != FFX_API_RETURN_OK)
            SE_LOG_ERROR("FSR: dispatch failed (%u)", code);

        MoveDepth(native, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    }

    static void MoveDepth(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to)
    {
        VkImageMemoryBarrier2 barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
        barrier.srcStageMask = barrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.srcAccessMask = barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        barrier.oldLayout = from;
        barrier.newLayout = to;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
        VkDependencyInfo info = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        info.imageMemoryBarrierCount = 1;
        info.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands, &info);
    }

    const Library& library;
    Rhi::Device*   device = nullptr;
    ffxContext     context = nullptr;

    // How the context was made; the library may point into these as long as it lives.
    ffxCreateContextDescUpscale        desc = {};
    ffxCreateContextDescUpscaleVersion version = {};
    ffxCreateBackendVKDesc             backend = {};
    ffxOverrideVersion                 older = {};
};

} // namespace

std::unique_ptr<FSRUpscaler::Impl> FSRUpscaler::Impl::CreateVulkan(Rhi::Device& device, uint32_t renderWidth,
                                                                   uint32_t renderHeight, uint32_t displayWidth,
                                                                   uint32_t displayHeight, bool machineLearning)
{
    const Library* library = Library::Get();
    if (!library)
    {
        SE_LOG_WARN("FSR is not available (no FidelityFX library); rendering at full resolution");
        return nullptr;
    }
    auto impl = std::make_unique<Backend>(*library);
    impl->device        = &device;
    impl->renderWidth   = renderWidth;
    impl->renderHeight  = renderHeight;
    impl->displayWidth  = displayWidth;
    impl->displayHeight = displayHeight;

    const auto& native = *static_cast<const Rhi::VulkanNative*>(device.Native());
    impl->backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    impl->backend.deviceContext = { native.device, native.physicalDevice, vkGetDeviceProcAddr };
    impl->version.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION, &impl->backend.header };
    impl->version.version = FFX_UPSCALER_VERSION;
    impl->desc.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &impl->version.header };
    impl->desc.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
#ifdef SE_DEBUG
    impl->desc.flags |= FFX_UPSCALE_ENABLE_DEBUG_CHECKING;
#endif
    impl->desc.maxRenderSize  = { renderWidth, renderHeight };
    impl->desc.maxUpscaleSize = { displayWidth, displayHeight };
    impl->desc.fpMessage      = OnMessage;

    // Without an override the library picks the newest version the GPU runs.
    ffxReturnCode_t code = FFX_API_RETURN_ERROR;
    if (machineLearning)
        code = library->create(&impl->context, &impl->desc.header, nullptr);
    if (code != FFX_API_RETURN_OK)
    {
        impl->older.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
        impl->older.versionId = AnalyticVersion(*library, impl->backend.deviceContext);
        impl->backend.header.pNext = &impl->older.header;
        impl->context = nullptr;
        if (impl->older.versionId)
            code = library->create(&impl->context, &impl->desc.header, nullptr);
    }
    if (code != FFX_API_RETURN_OK)
    {
        impl->context = nullptr;
        SE_LOG_WARN("FSR is not available (error %u); rendering at full resolution", code);
        return nullptr;
    }
    ffxQueryGetProviderVersion provider = {};
    provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    library->query(&impl->context, &provider.header);
    SE_LOG_INFO("FSR %s upscaler initialized: %ux%u -> %ux%u", provider.versionName ? provider.versionName : "?", renderWidth,
                renderHeight, displayWidth, displayHeight);
    return impl;
}

} // namespace SE
