// Stands in for AMD's ffx_fsr3upscaler_shaderblobs.cpp, whose tables come from a tool AMD does not
// publish: compiles the FSR 3.1 passes with the engine's own compiler when a context is created.
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/SpirvCompiler.h"
#include "RHI/Vulkan/SpirvReflection.h"
#include <map>
#include <memory>
#include <utility>
#include <upscalers/fsr3/internal/ffx_fsr3upscaler_shaderblobs.h> // first: the private header needs it
#include <upscalers/fsr3/internal/ffx_fsr3upscaler_private.h>

namespace {

using namespace SE;

constexpr uint32_t k_samplerShift = 320; // SAMPLER_BINDING_SHIFT in ffx_vk.cpp

struct Table
{
    std::vector<const char*> names;
    std::vector<uint32_t>    slots, counts, spaces;

    void Add(const Rhi::ShaderBinding& binding)
    {
        names.push_back(binding.name.c_str());
        slots.push_back(binding.binding);
        counts.push_back(1);
        spaces.push_back(0);
    }
};

struct Pass
{
    SpirvShader                     shader;
    std::vector<Rhi::ShaderBinding> bindings; // owns the names in the tables
    Table constants, textures, storageTextures, buffers, storageBuffers;
};

const char* FileOf(FfxFsr3UpscalerPass pass)
{
    switch (pass)
    {
    case FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS: return "prepare_inputs";
    case FFX_FSR3UPSCALER_PASS_PREPARE_REACTIVITY: return "prepare_reactivity";
    case FFX_FSR3UPSCALER_PASS_SHADING_CHANGE: return "shading_change";
    case FFX_FSR3UPSCALER_PASS_ACCUMULATE:
    case FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN: return "accumulate";
    case FFX_FSR3UPSCALER_PASS_RCAS: return "rcas";
    case FFX_FSR3UPSCALER_PASS_LUMA_PYRAMID: return "luma_pyramid";
    case FFX_FSR3UPSCALER_PASS_GENERATE_REACTIVE: return "autogen_reactive";
    case FFX_FSR3UPSCALER_PASS_SHADING_CHANGE_PYRAMID: return "shading_change_pyramid";
    case FFX_FSR3UPSCALER_PASS_LUMA_INSTABILITY: return "luma_instability";
    case FFX_FSR3UPSCALER_PASS_DEBUG_VIEW: return "debug_view";
    default: return nullptr;
    }
}

const Pass* GetPass(FfxFsr3UpscalerPass id, uint32_t options)
{
    // The 16-bit and wave64 variants only save time on some GPUs.
    options &= ~(FSR3UPSCALER_SHADER_PERMUTATION_FORCE_WAVE64 | FSR3UPSCALER_SHADER_PERMUTATION_ALLOW_FP16);
    static std::map<std::pair<int, uint32_t>, std::unique_ptr<Pass>> passes; // FSR keeps pointers into them
    std::unique_ptr<Pass>& cached = passes[{ id, options }];
    if (cached)
        return cached.get();
    const char* name = FileOf(id);
    if (!name)
        return nullptr;
    const auto flag = [options](uint32_t bit) { return std::string((options & bit) ? "1" : "0"); };
    const std::vector<ShaderDefine> defines = {
        { "FFX_GPU", "1" }, { "FFX_HLSL", "1" }, { "FFX_HLSL_SM", "62" }, { "FFX_HALF", "0" },
        { "FFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE", flag(FSR3UPSCALER_SHADER_PERMUTATION_USE_LANCZOS_TYPE) },
        { "FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT", flag(FSR3UPSCALER_SHADER_PERMUTATION_HDR_COLOR_INPUT) },
        { "FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS", flag(FSR3UPSCALER_SHADER_PERMUTATION_LOW_RES_MOTION_VECTORS) },
        { "FFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS", flag(FSR3UPSCALER_SHADER_PERMUTATION_JITTER_MOTION_VECTORS) },
        { "FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH", flag(FSR3UPSCALER_SHADER_PERMUTATION_DEPTH_INVERTED) },
        { "FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING", flag(FSR3UPSCALER_SHADER_PERMUTATION_ENABLE_SHARPENING) },
    };
    const std::filesystem::path root = "ThirdParty/fsr/upscalers/fsr3";
    SpirvOptions compile;
    compile.includeDirectories = { root / "include/gpu" };
    compile.samplerShift = k_samplerShift;
    static SpirvCompiler compiler("Cache/Shaders");
    auto pass = std::make_unique<Pass>();
    if (!compiler.Compile(root / ("internal/shaders/ffx_fsr3upscaler_" + std::string(name) + "_pass.hlsl"), "CS",
                          ShaderStage::Compute, defines, pass->shader, compile))
        return nullptr;
    pass->bindings = Rhi::ReflectBindings(pass->shader.code);
    for (const Rhi::ShaderBinding& binding : pass->bindings)
        switch (binding.type)
        {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: pass->constants.Add(binding); break;
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: pass->textures.Add(binding); break;
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: pass->storageTextures.Add(binding); break;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
            (binding.binding >= k_vulkanUavShift ? pass->storageBuffers : pass->buffers).Add(binding);
            break;
        default: break; // samplers have fixed slots
        }
    cached = std::move(pass);
    return cached.get();
}

} // namespace

FfxErrorCode fsr3UpscalerGetPermutationBlobByIndex(FfxFsr3UpscalerPass passId, uint32_t permutationOptions, FfxShaderBlob* outBlob)
{
    *outBlob = {};
    const Pass* pass = GetPass(passId, permutationOptions);
    if (!pass)
        return FFX_ERROR_BACKEND_API_ERROR;
    outBlob->data = reinterpret_cast<const uint8_t*>(pass->shader.code.data());
    outBlob->size = static_cast<uint32_t>(pass->shader.code.size() * sizeof(uint32_t));
    outBlob->entryName = "main";
    const auto fill = [](const Table& table, uint32_t& count, const char**& names, const uint32_t*& slots, const uint32_t*& counts,
                         const uint32_t*& spaces) {
        count  = static_cast<uint32_t>(table.names.size());
        names  = const_cast<const char**>(table.names.data());
        slots  = table.slots.data();
        counts = table.counts.data();
        spaces = table.spaces.data();
    };
    fill(pass->constants, outBlob->cbvCount, outBlob->boundConstantBufferNames, outBlob->boundConstantBuffers,
         outBlob->boundConstantBufferCounts, outBlob->boundConstantBufferSpaces);
    fill(pass->textures, outBlob->srvTextureCount, outBlob->boundSRVTextureNames, outBlob->boundSRVTextures,
         outBlob->boundSRVTextureCounts, outBlob->boundSRVTextureSpaces);
    fill(pass->storageTextures, outBlob->uavTextureCount, outBlob->boundUAVTextureNames, outBlob->boundUAVTextures,
         outBlob->boundUAVTextureCounts, outBlob->boundUAVTextureSpaces);
    fill(pass->buffers, outBlob->srvBufferCount, outBlob->boundSRVBufferNames, outBlob->boundSRVBuffers,
         outBlob->boundSRVBufferCounts, outBlob->boundSRVBufferSpaces);
    fill(pass->storageBuffers, outBlob->uavBufferCount, outBlob->boundUAVBufferNames, outBlob->boundUAVBuffers,
         outBlob->boundUAVBufferCounts, outBlob->boundUAVBufferSpaces);
    return FFX_OK;
}

FfxErrorCode fsr3UpscalerIsWave64(uint32_t, bool& isWave64)
{
    isWave64 = false;
    return FFX_OK;
}
