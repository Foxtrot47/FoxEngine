#include "Engine/RHI/Rhi.h"
#include "Engine/Core/Logger.h"
#include "RHI/Backends.h"
#include <cstring>
#include <SDL3/SDL_stdinc.h>

namespace SE::Rhi {

Api SelectedApi()
{
#ifdef _WIN32
    const char* wanted = SDL_getenv("FOX_RHI");
    return wanted && std::strcmp(wanted, "vulkan") == 0 ? Api::Vulkan : Api::D3D11;
#else
    return Api::Vulkan;
#endif
}

std::unique_ptr<Device> CreateDevice(Api api, const DeviceDesc& desc)
{
#ifdef _WIN32
    if (api == Api::D3D11)
        return CreateD3D11Device(desc);
#endif
    if (api == Api::Vulkan)
        return CreateVulkanDevice(desc);
    SE_LOG_ERROR("RHI: D3D11 needs Windows");
    return nullptr;
}

} // namespace SE::Rhi
