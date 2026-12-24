#pragma once
#include "Engine/Renderer/ShaderTypes.h"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace SE {

// Vulkan has one binding range per descriptor set where D3D11 has a register file
// per resource kind, so each kind is shifted: b3 is binding 3, t3 is 103, s3 is
// 203 and u3 is 303, all in set 0.
constexpr uint32_t k_vulkanCbvShift     = 0;
constexpr uint32_t k_vulkanSrvShift     = 100;
constexpr uint32_t k_vulkanSamplerShift = 200;
constexpr uint32_t k_vulkanUavShift     = 300;

struct SpirvInput
{
    std::string semantic;
    uint32_t    semanticIndex = 0;
    uint32_t    location = 0;
};

struct SpirvShader
{
    std::vector<uint32_t>              code;    // entry point is named "main"
    std::vector<std::filesystem::path> sources; // the file and everything it includes
    std::vector<SpirvInput>            inputs;  // of a vertex shader, without system values
};

struct SpirvOptions
{
    std::vector<std::filesystem::path> includeDirectories; // besides the including file's own
    uint32_t                           samplerShift = k_vulkanSamplerShift;
};

// Compiles the engine's HLSL to SPIR-V 1.6 (Vulkan 1.3) through Slang. Use one
// instance per thread. The shaders keep their D3D11 conventions, so the device needs
// - scalarBlockLayout (buffers keep the D3D11 layout),
// - shaderDemoteToHelperInvocation (clip() keeps derivatives alive),
// - shaderDrawParameters (SV_InstanceID and SV_VertexID start at 0),
// and every pass a negative-height viewport (clip space is Y up).
// Vertex input locations equal the D3D11 input registers.
class SpirvCompiler
{
public:
    // Compiled shaders are kept in `cacheDirectory` and reused while their sources stay the same.
    explicit SpirvCompiler(std::filesystem::path cacheDirectory = {}); // empty = no cache
    ~SpirvCompiler();
    SpirvCompiler(const SpirvCompiler&) = delete;
    SpirvCompiler& operator=(const SpirvCompiler&) = delete;

    // Relative files resolve from the engine root. Logs and returns false on failure.
    bool Compile(const std::filesystem::path& file, const char* entryPoint, ShaderStage stage,
                 const std::vector<ShaderDefine>& defines, SpirvShader& out, const SpirvOptions& options = {});

private:
    bool CompileSource(const std::filesystem::path& path, const std::string& source, const char* entryPoint,
                       ShaderStage stage, const std::vector<ShaderDefine>& defines, const SpirvOptions& options, SpirvShader& out);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace SE
