#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <vulkan/vulkan.h>

namespace SE::Rhi {

struct ShaderBinding
{
    uint32_t         binding = 0; // shifted by kind, see SpirvCompiler.h
    uint32_t         set = 0;
    VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
    std::string      name;
    bool             array = false;
};

// The resources a module declares; Slang leaves out the ones the entry point does not use.
std::vector<ShaderBinding> ReflectBindings(const std::vector<uint32_t>& code);

} // namespace SE::Rhi
