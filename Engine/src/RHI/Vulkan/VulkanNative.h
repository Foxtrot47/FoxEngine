#pragma once
#include <vulkan/vulkan.h>

namespace SE::Rhi {

// What Device::Native() points at on Vulkan, for libraries that record commands themselves.
struct VulkanNative
{
    VkInstance       instance = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice         device = VK_NULL_HANDLE;
};

} // namespace SE::Rhi
