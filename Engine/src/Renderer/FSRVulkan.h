#pragma once
// Shared by the two FSR backends for Vulkan: AMD's libraries, and FSR 3.1 from source.
#include "Engine/RHI/Rhi.h"
#include <vulkan/vulkan.h>
#include <api/include/ffx_api_types.h>

namespace SE {

inline FfxApiResource Resource(const Rhi::Texture* texture, uint32_t state, uint32_t usage)
{
    const Rhi::TextureDesc& desc = texture->Desc();
    FfxApiResource resource = {};
    resource.resource = texture->Native();
    resource.state = state;
    resource.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    resource.description.format = desc.format == Rhi::Format::RGBA16_Float ? FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT
                                : desc.format == Rhi::Format::RG16_Float   ? FFX_API_SURFACE_FORMAT_R16G16_FLOAT
                                : desc.format == Rhi::Format::R32_UInt     ? FFX_API_SURFACE_FORMAT_R32_UINT
                                : desc.format == Rhi::Format::RGBA8_UNorm  ? FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM
                                : desc.format == Rhi::Format::BGRA8_UNorm  ? FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM
                                                                           : FFX_API_SURFACE_FORMAT_R32_FLOAT;
    resource.description.width = desc.width;
    resource.description.height = desc.height;
    resource.description.depth = 1;
    resource.description.mipCount = 1;
    resource.description.usage = usage;
    return resource;
}

// FSR expects the layout of colour textures; the engine reads depth in another one.
inline void MoveDepth(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to)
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

} // namespace SE
