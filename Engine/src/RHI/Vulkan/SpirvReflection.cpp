#include "RHI/Vulkan/SpirvReflection.h"
#include <map>
#include <utility>

namespace SE::Rhi {

std::vector<ShaderBinding> ReflectBindings(const std::vector<uint32_t>& code)
{
    enum : uint32_t { Name = 5, TypeImage = 25, TypeSampler = 26, TypeArray = 28, TypeRuntimeArray = 29, TypePointer = 32,
                      Variable = 59, Decorate = 71,
                      TypeAccelerationStructure = 5341,
                      DecorationBinding = 33, DecorationDescriptorSet = 34, UniformConstant = 0, Uniform = 2, StorageBuffer = 12 };
    std::map<uint32_t, std::string> names;
    std::map<uint32_t, uint32_t> bindings, sets;                // by variable
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> pointers; // type -> storage class, pointee
    std::map<uint32_t, VkDescriptorType> opaque;                // image and sampler types
    std::map<uint32_t, uint32_t> arrays;                        // type -> element
    std::vector<ShaderBinding> out;
    for (size_t i = 5; i < code.size();)
    {
        const uint32_t op = code[i] & 0xFFFF, words = code[i] >> 16;
        if (words == 0 || words > code.size() - i)
            break;
        const uint32_t* w = &code[i];
        if (op == Name)
            names[w[1]] = reinterpret_cast<const char*>(w + 2);
        else if (op == Decorate && w[2] == DecorationBinding)
            bindings[w[1]] = w[3];
        else if (op == Decorate && w[2] == DecorationDescriptorSet)
            sets[w[1]] = w[3];
        else if (op == TypePointer)
            pointers[w[1]] = { w[2], w[3] };
        else if (op == TypeArray || op == TypeRuntimeArray)
            arrays[w[1]] = w[2];
        else if (op == TypeSampler)
            opaque[w[1]] = VK_DESCRIPTOR_TYPE_SAMPLER;
        else if (op == TypeImage)
            opaque[w[1]] = w[7] == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        else if (op == TypeAccelerationStructure)
            opaque[w[1]] = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        else if (op == Variable)
            if (const auto bound = bindings.find(w[2]); bound != bindings.end())
            {
                const auto [storage, pointee] = pointers[w[1]];
                const auto element = arrays.find(pointee);
                ShaderBinding b;
                b.array = element != arrays.end();
                b.binding = bound->second;
                b.set = sets[w[2]];
                b.type = storage == Uniform ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                       : storage == StorageBuffer ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                       : opaque[b.array ? element->second : pointee];
                b.name = names[w[2]];
                out.push_back(b);
            }
        i += words;
    }
    return out;
}

} // namespace SE::Rhi
