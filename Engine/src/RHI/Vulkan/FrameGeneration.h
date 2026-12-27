#pragma once
#include "Engine/RHI/Rhi.h"
#include "RHI/Vulkan/VulkanNative.h"
#include <memory>

namespace SE::Rhi {

// AMD's swap chain in place of the driver's: it shows a generated frame between every two rendered ones,
// presenting from threads of its own.
class FrameGeneration
{
public:
    static constexpr uint32_t k_queues = 4; // ours, and three that only AMD's threads use

    // `queues`: of one family that draws, computes and presents; the first is where the frames are submitted.
    // Null (logged) where it cannot run; the surface is then free for another swap chain.
    static std::unique_ptr<FrameGeneration> Create(const VulkanNative& native, const VkQueue (&queues)[k_queues],
                                                   uint32_t family, const VkSwapchainCreateInfoKHR& info, Format format);
    virtual ~FrameGeneration() = default; // waits for its presents; ours must be off the queue

    // Records what the next generated frame needs. `scene`: the frame without its user interface.
    // The textures are in State::ShaderRead.
    virtual void Prepare(VkCommandBuffer commands, const GenerateFrameDesc& desc, const Texture& scene) = 0;
    // A frame without Prepare is presented alone.
    virtual VkResult Present(VkQueue queue, const VkPresentInfoKHR& info) = 0;

    VkSwapchainKHR              swapchain = VK_NULL_HANDLE;
    PFN_vkGetSwapchainImagesKHR getImages = nullptr;
    PFN_vkAcquireNextImageKHR   acquire = nullptr;
};

} // namespace SE::Rhi
