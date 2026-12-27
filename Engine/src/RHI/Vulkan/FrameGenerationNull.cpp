#include "RHI/Vulkan/FrameGeneration.h"
#include "Engine/Core/Logger.h"

namespace SE::Rhi {

// AMD publishes it for Windows only.
std::unique_ptr<FrameGeneration> FrameGeneration::Create(const VulkanNative&, const VkQueue (&)[k_queues], uint32_t,
                                                         const VkSwapchainCreateInfoKHR&, Format)
{
    SE_LOG_WARN("Frame generation is not available in this build");
    return nullptr;
}

} // namespace SE::Rhi
