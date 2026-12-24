// Compiles every engine shader permutation to SPIR-V, validates it for Vulkan 1.3 and
// checks it against FXC's reflection: the renderer fills buffers in the D3D11 layout.
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Renderer/SpirvCompiler.h"
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <spirv-tools/libspirv.hpp>
#include <spirv/unified1/spirv.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace SE;

namespace {

int g_failures = 0;

void Fail(const char* format, ...)
{
    ++g_failures;
    std::fputs("FAIL: ", stderr);
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}

struct Permutation
{
    const char*               file;
    std::vector<ShaderDefine> defines;
    std::vector<const char*>  compute; // empty: VS_Main + PS_Main
};

const std::vector<Permutation> k_permutations = {
    { "Basic", {}, {} },
    { "Basic", { { "FOX_TERRAIN", "1" } }, {} },
    { "ShadowDepth", {}, {} },
    { "ShadowDepth", { { "SHADOW_ALPHA_TEST", "1" } }, {} },
    { "DepthClear", {}, {} },
    { "DecalBlit", {}, {} },
    { "Mirror", {}, {} },
    { "Skybox", {}, {} },
    { "ProceduralSky", {}, {} },
    { "ProceduralSky", { { "FOX_SKY_MS_LUT", "1" } }, {} },
    { "EnvironmentFilter", {}, {} },
    { "CubeToEquirect", {}, {} },
    { "ContactShadows", {}, {} },
    { "SSAO", {}, {} },
    { "SSAOBlur", {}, {} },
    { "SSAOApply", {}, {} },
    { "GTAO", { { "GTAO_PASS", "0" } }, {} },
    { "GTAO", { { "GTAO_PASS", "1" } }, {} },
    { "GTAO", { { "GTAO_PASS", "2" } }, {} },
    { "GTAO", { { "GTAO_PASS", "3" } }, {} },
    { "GTAO", { { "GTAO_PASS", "4" } }, {} },
    { "GTAO", { { "GTAO_PASS", "5" } }, {} },
    { "VolumetricFog", {}, {} },
    { "VolumetricFogUpsample", {}, {} },
    { "TAA", {}, {} },
    { "MotionBlur", { { "MB_PASS", "0" } }, {} },
    { "MotionBlur", { { "MB_PASS", "1" } }, {} },
    { "MotionBlur", { { "MB_PASS", "2" } }, {} },
    { "Bloom", { { "BLOOM_THRESHOLD", "1" } }, {} },
    { "Bloom", { { "BLOOM_DOWNSAMPLE", "1" } }, {} },
    { "Bloom", { { "BLOOM_UPSAMPLE", "1" } }, {} },
    { "Bloom", { { "BLOOM_COMPOSITE", "1" } }, {} },
    { "FXAA", {}, {} },
    { "ToneMap", {}, {} },
    { "Particle", {}, {} },
    { "EditorLines", {}, {} },
    { "EditorGrid", {}, {} },
    { "EditorOutlineMask", {}, {} },
    { "EditorOutline", {}, {} },
    { "ParticleCompute", {}, { "CS_Emit", "CS_Update", "CS_ResetArgs" } },
    { "AutoExposure", {}, { "CS_Histogram", "CS_Adapt" } },
};

// One vector or scalar in memory: byte offset, component count, 'f'/'i'/'u', and
// whether it is a row or a column when it is part of a matrix ('-' otherwise).
using Leaf = std::tuple<uint32_t, uint32_t, char, char>;

uint32_t End(const std::vector<Leaf>& leaves, size_t first, uint32_t base)
{
    uint32_t end = base;
    for (size_t i = first; i < leaves.size(); ++i)
        end = std::max(end, std::get<0>(leaves[i]) + std::get<1>(leaves[i]) * 4);
    return end;
}

std::string Describe(const std::vector<Leaf>& leaves)
{
    std::string text;
    for (const auto& [offset, count, kind, major] : leaves)
        text += std::to_string(offset) + ":" + kind + std::to_string(count) + (major == '-' ? "" : std::string(1, major)) + " ";
    return text;
}

// ---- SPIR-V ----------------------------------------------------------------

struct Module
{
    struct Type
    {
        spv::Op               op;
        std::vector<uint32_t> operands;
    };
    struct Decorations
    {
        std::map<uint32_t, uint32_t> values;
    };
    struct Variable
    {
        uint32_t id, pointerType, storage;
    };

    std::map<uint32_t, Type>                             types;
    std::map<uint32_t, uint32_t>                         constants;
    std::map<uint32_t, std::string>                      names;
    std::map<uint32_t, Decorations>                      decorations;
    std::map<std::pair<uint32_t, uint32_t>, Decorations> members;
    std::vector<Variable>                                variables;
    std::set<uint32_t>                                   capabilities;
    std::string                                          entryPoint;
    uint32_t                                             model = ~0u;
    std::array<uint32_t, 3>                              localSize{};

    explicit Module(const std::vector<uint32_t>& code)
    {
        for (size_t at = 5; at < code.size();)
        {
            const uint32_t length = code[at] >> 16;
            const auto     op     = static_cast<spv::Op>(code[at] & 0xffff);
            const uint32_t* w     = &code[at];
            switch (op)
            {
            case spv::OpName: names[w[1]] = reinterpret_cast<const char*>(w + 2); break;
            case spv::OpConstant: constants[w[2]] = w[3]; break;
            case spv::OpCapability: capabilities.insert(w[1]); break;
            case spv::OpEntryPoint:
                model = w[1];
                entryPoint = reinterpret_cast<const char*>(w + 3);
                break;
            case spv::OpExecutionMode:
                if (w[2] == spv::ExecutionModeLocalSize)
                    localSize = { w[3], w[4], w[5] };
                break;
            case spv::OpVariable: variables.push_back({ w[2], w[1], w[3] }); break;
            case spv::OpDecorate: decorations[w[1]].values[w[2]] = length > 3 ? w[3] : 0; break;
            case spv::OpMemberDecorate: members[{ w[1], w[2] }].values[w[3]] = length > 4 ? w[4] : 0; break;
            case spv::OpTypeInt:
            case spv::OpTypeFloat:
            case spv::OpTypeVector:
            case spv::OpTypeMatrix:
            case spv::OpTypeImage:
            case spv::OpTypeSampler:
            case spv::OpTypeArray:
            case spv::OpTypeRuntimeArray:
            case spv::OpTypeStruct:
            case spv::OpTypePointer: types[w[1]] = { op, { w + 2, w + length } }; break;
            default: break;
            }
            at += length;
        }
    }

    bool Find(uint32_t id, spv::Decoration decoration, uint32_t& value) const
    {
        const auto it = decorations.find(id);
        if (it == decorations.end() || !it->second.values.count(decoration))
            return false;
        value = it->second.values.at(decoration);
        return true;
    }

    char ScalarKind(uint32_t id) const
    {
        const Type& type = types.at(id);
        if (type.operands[0] != 32)
            return '?'; // the engine's shaders use 32-bit types only
        return type.op == spv::OpTypeFloat ? 'f' : type.operands[1] ? 'i' : 'u';
    }

    void Flatten(uint32_t id, uint32_t base, const Decorations& member, std::vector<Leaf>& out) const
    {
        const Type& type = types.at(id);
        switch (type.op)
        {
        case spv::OpTypeInt:
        case spv::OpTypeFloat: out.emplace_back(base, 1, ScalarKind(id), '-'); break;
        case spv::OpTypeVector: out.emplace_back(base, type.operands[1], ScalarKind(type.operands[0]), '-'); break;
        case spv::OpTypeMatrix:
        {
            // SPIR-V columns are HLSL rows, so ColMajor stores HLSL rows contiguously.
            const Type&    column   = types.at(type.operands[0]);
            const bool     hlslRows = member.values.count(spv::DecorationColMajor) != 0;
            if (hlslRows == (member.values.count(spv::DecorationRowMajor) != 0))
                Fail("a buffer matrix needs exactly one of ColMajor and RowMajor");
            const uint32_t vectors  = hlslRows ? type.operands[1] : column.operands[1];
            const uint32_t width    = hlslRows ? column.operands[1] : type.operands[1];
            const uint32_t stride   = member.values.at(spv::DecorationMatrixStride);
            for (uint32_t i = 0; i < vectors; ++i)
                out.emplace_back(base + i * stride, width, ScalarKind(column.operands[0]), hlslRows ? 'r' : 'c');
            break;
        }
        case spv::OpTypeArray:
        {
            const uint32_t stride = decorations.at(id).values.at(spv::DecorationArrayStride);
            for (uint32_t i = 0; i < constants.at(type.operands[1]); ++i)
                Flatten(type.operands[0], base + i * stride, member, out);
            break;
        }
        case spv::OpTypeStruct:
            for (uint32_t i = 0; i < type.operands.size(); ++i)
            {
                const Decorations& m = members.at({ id, i });
                Decorations inherited = m;
                // A matrix array is wrapped in a struct that carries the matrix layout itself.
                for (const auto& [key, value] : member.values)
                    if (key != spv::DecorationOffset)
                        inherited.values.emplace(key, value);
                Flatten(type.operands[i], base + m.values.at(spv::DecorationOffset), inherited, out);
            }
            break;
        default: Fail("unexpected type in a buffer (op %d)", type.op); break;
        }
    }
};

// ---- FXC -------------------------------------------------------------------

void FlattenFxc(ID3D11ShaderReflectionType* type, uint32_t base, bool constantBuffer, std::vector<Leaf>& out)
{
    D3D11_SHADER_TYPE_DESC desc;
    type->GetDesc(&desc);
    const char kind = desc.Type == D3D_SVT_FLOAT ? 'f' : desc.Type == D3D_SVT_INT ? 'i' : 'u';
    uint32_t stride = 0;
    for (uint32_t element = 0; element < std::max(desc.Elements, 1u); ++element)
    {
        const uint32_t start = base + element * stride;
        const size_t   first = out.size();
        switch (desc.Class)
        {
        case D3D_SVC_STRUCT:
            for (uint32_t i = 0; i < desc.Members; ++i)
            {
                ID3D11ShaderReflectionType* member = type->GetMemberTypeByIndex(i);
                D3D11_SHADER_TYPE_DESC memberDesc;
                member->GetDesc(&memberDesc);
                FlattenFxc(member, start + memberDesc.Offset, constantBuffer, out);
            }
            break;
        case D3D_SVC_MATRIX_ROWS:
        case D3D_SVC_MATRIX_COLUMNS:
        {
            const bool rows = desc.Class == D3D_SVC_MATRIX_ROWS;
            const uint32_t width = rows ? desc.Columns : desc.Rows;
            for (uint32_t i = 0; i < (rows ? desc.Rows : desc.Columns); ++i)
                out.emplace_back(start + i * (constantBuffer ? 16 : width * 4), width, kind, rows ? 'r' : 'c');
            break;
        }
        default: out.emplace_back(start, desc.Columns, kind, '-'); break;
        }
        if (element == 0)
        {
            stride = End(out, first, start) - start;
            if (constantBuffer)
                stride = (stride + 15) & ~15u;
        }
    }
}

struct FxcResource
{
    std::string       name;
    std::string       kind;   // as Kind() names SPIR-V variables
    bool              layout; // constant and structured buffers
    std::vector<Leaf> leaves;
    uint32_t          size;
};

struct FxcShader
{
    std::map<uint32_t, FxcResource>               resources; // by Vulkan binding
    std::map<uint32_t, std::pair<uint32_t, char>> inputs;    // vertex attributes by register
    std::set<uint32_t>                            targets;   // SV_Target indices
    std::array<uint32_t, 3>                       localSize{};
};

bool ReflectFxc(const std::filesystem::path& path, const Permutation& permutation, const char* entry,
                const char* target, FxcShader& out)
{
    std::vector<D3D_SHADER_MACRO> macros;
    for (const ShaderDefine& define : permutation.defines)
        macros.push_back({ define.name.c_str(), define.value.c_str() });
    macros.push_back({});
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompileFromFile(path.c_str(), macros.data(), D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                  entry, target,
                                  D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_SKIP_OPTIMIZATION |
                                      D3DCOMPILE_PACK_MATRIX_ROW_MAJOR,
                                  0, &code, &errors)))
    {
        Fail("FXC %s@%s: %s", path.string().c_str(), entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return false;
    }
    ComPtr<ID3D11ShaderReflection> reflection;
    D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection));
    D3D11_SHADER_DESC shader;
    reflection->GetDesc(&shader);
    for (UINT i = 0; i < shader.BoundResources; ++i)
    {
        D3D11_SHADER_INPUT_BIND_DESC bind;
        reflection->GetResourceBindingDesc(i, &bind);
        const bool constantBuffer = bind.Type == D3D_SIT_CBUFFER;
        uint32_t    shift = k_vulkanSrvShift;
        FxcResource result{ bind.Name, "srv buffer", false, {}, 0 };
        switch (bind.Type)
        {
        case D3D_SIT_CBUFFER: shift = k_vulkanCbvShift; result.kind = "cbuffer"; break;
        case D3D_SIT_SAMPLER: shift = k_vulkanSamplerShift; result.kind = "sampler"; break;
        case D3D_SIT_TEXTURE:
            result.kind = bind.Dimension == D3D_SRV_DIMENSION_TEXTURE2D ? "texture 2D"
                        : bind.Dimension == D3D_SRV_DIMENSION_TEXTURE2DARRAY ? "texture 2DArray"
                        : bind.Dimension == D3D_SRV_DIMENSION_TEXTURECUBE ? "texture Cube" : "unknown texture";
            break;
        case D3D_SIT_STRUCTURED:
        case D3D_SIT_BYTEADDRESS: break;
        case D3D_SIT_UAV_RWSTRUCTURED:
        case D3D_SIT_UAV_RWBYTEADDRESS: shift = k_vulkanUavShift; result.kind = "uav buffer"; break;
        default: result.kind = "unknown"; break;
        }
        result.layout = constantBuffer || bind.Type == D3D_SIT_STRUCTURED || bind.Type == D3D_SIT_UAV_RWSTRUCTURED;
        if (!result.layout)
        {
            out.resources[shift + bind.BindPoint] = std::move(result);
            continue;
        }
        ID3D11ShaderReflectionConstantBuffer* buffer = reflection->GetConstantBufferByName(bind.Name);
        D3D11_SHADER_BUFFER_DESC desc;
        buffer->GetDesc(&desc);
        result.size = desc.Size;
        for (UINT v = 0; v < desc.Variables; ++v)
        {
            ID3D11ShaderReflectionVariable* variable = buffer->GetVariableByIndex(v);
            D3D11_SHADER_VARIABLE_DESC variableDesc;
            variable->GetDesc(&variableDesc);
            FlattenFxc(variable->GetType(), variableDesc.StartOffset, constantBuffer, result.leaves);
        }
        std::sort(result.leaves.begin(), result.leaves.end());
        out.resources[shift + bind.BindPoint] = std::move(result);
    }

    for (UINT i = 0; i < shader.InputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC input;
        reflection->GetInputParameterDesc(i, &input);
        if (input.SystemValueType != D3D_NAME_UNDEFINED)
            continue;
        uint32_t components = 0;
        for (uint32_t mask = input.Mask; mask; mask >>= 1)
            components += mask & 1;
        out.inputs[input.Register] = { components, input.ComponentType == D3D_REGISTER_COMPONENT_FLOAT32 ? 'f'
                                                 : input.ComponentType == D3D_REGISTER_COMPONENT_SINT32 ? 'i' : 'u' };
    }
    for (UINT i = 0; i < shader.OutputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC output;
        reflection->GetOutputParameterDesc(i, &output);
        if (output.SystemValueType == D3D_NAME_TARGET)
            out.targets.insert(output.SemanticIndex);
    }
    reflection->GetThreadGroupSize(&out.localSize[0], &out.localSize[1], &out.localSize[2]);
    return true;
}

// ---- Checks ----------------------------------------------------------------

int g_resourcesCompared = 0;
int g_buffersCompared = 0;

std::string Kind(const Module& module, const Module::Variable& variable)
{
    const Module::Type& type = module.types.at(module.types.at(variable.pointerType).operands[1]);
    uint32_t unused = 0;
    if (type.op == spv::OpTypeSampler)
        return "sampler";
    if (type.op == spv::OpTypeImage)
    {
        const std::string dimension = type.operands[1] == spv::Dim2D ? "2D" : type.operands[1] == spv::DimCube ? "Cube" : "?";
        return "texture " + dimension + (type.operands[3] ? "Array" : "");
    }
    if (variable.storage == spv::StorageClassUniform)
        return "cbuffer";
    return module.Find(variable.id, spv::DecorationNonWritable, unused) ? "srv buffer" : "uav buffer";
}

// `bindings` spans the permutation's stages: a pipeline shares one descriptor set.
void CheckResources(const std::string& label, const Module& module, const std::map<uint32_t, FxcResource>& fxc,
                    std::map<uint32_t, std::string>& bindings)
{
    std::set<uint32_t> used;
    for (const Module::Variable& variable : module.variables)
    {
        uint32_t binding = 0, set = 0;
        if (!module.Find(variable.id, spv::DecorationBinding, binding))
            continue;
        const std::string name = module.names.count(variable.id) ? module.names.at(variable.id) : "?";
        module.Find(variable.id, spv::DecorationDescriptorSet, set);
        if (set != 0)
            Fail("%s: %s is in descriptor set %u", label.c_str(), name.c_str(), set);
        if (!used.insert(binding).second)
            Fail("%s: two resources use binding %u (%s)", label.c_str(), binding, name.c_str());
        const auto [shared, added] = bindings.emplace(binding, name);
        if (!added && shared->second != name)
            Fail("%s: binding %u is %s here and %s in the other stage", label.c_str(), binding, name.c_str(),
                 shared->second.c_str());

        const uint32_t      pointee = module.types.at(variable.pointerType).operands[1];
        const Module::Type& type    = module.types.at(pointee);
        const std::string   kind    = Kind(module, variable);
        const auto expected = fxc.find(binding);
        if (expected == fxc.end() || expected->second.name != name || expected->second.kind != kind)
        {
            Fail("%s: binding %u is %s (%s), D3D11 has %s (%s)", label.c_str(), binding, name.c_str(), kind.c_str(),
                 expected == fxc.end() ? "nothing" : expected->second.name.c_str(),
                 expected == fxc.end() ? "-" : expected->second.kind.c_str());
            continue;
        }
        ++g_resourcesCompared;
        if (!expected->second.layout)
            continue;
        std::vector<Leaf> leaves;
        if (variable.storage == spv::StorageClassUniform)
            module.Flatten(pointee, 0, {}, leaves);
        else
        {
            const uint32_t runtimeArray = type.operands[0];
            module.Flatten(module.types.at(runtimeArray).operands[0], 0, module.members.at({ pointee, 0 }), leaves);
            const uint32_t stride = module.decorations.at(runtimeArray).values.at(spv::DecorationArrayStride);
            if (stride != expected->second.size)
                Fail("%s: %s has stride %u, D3D11 has %u", label.c_str(), name.c_str(), stride, expected->second.size);
        }
        std::sort(leaves.begin(), leaves.end());
        if (leaves != expected->second.leaves)
            Fail("%s: layout of %s differs\n  SPIR-V %s\n  D3D11  %s", label.c_str(), name.c_str(),
                 Describe(leaves).c_str(), Describe(expected->second.leaves).c_str());
        ++g_buffersCompared;
    }
    for (const auto& [binding, resource] : fxc)
        if (!used.count(binding))
            Fail("%s: SPIR-V lost %s (binding %u)", label.c_str(), resource.name.c_str(), binding);
}

std::map<uint32_t, std::pair<uint32_t, char>> Interface(const Module& module, spv::StorageClass storage)
{
    std::map<uint32_t, std::pair<uint32_t, char>> result;
    for (const Module::Variable& variable : module.variables)
    {
        uint32_t location = 0;
        if (variable.storage != static_cast<uint32_t>(storage) ||
            !module.Find(variable.id, spv::DecorationLocation, location))
            continue;
        const uint32_t      id   = module.types.at(variable.pointerType).operands[1];
        const Module::Type& type = module.types.at(id);
        result[location] = type.op == spv::OpTypeVector
            ? std::make_pair(type.operands[1], module.ScalarKind(type.operands[0]))
            : std::make_pair(1u, module.ScalarKind(id));
    }
    return result;
}

std::set<uint32_t> FlatLocations(const Module& module, spv::StorageClass storage)
{
    std::set<uint32_t> result;
    for (const Module::Variable& variable : module.variables)
    {
        uint32_t location = 0, unused = 0;
        if (variable.storage == static_cast<uint32_t>(storage) &&
            module.Find(variable.id, spv::DecorationLocation, location) &&
            module.Find(variable.id, spv::DecorationFlat, unused))
            result.insert(location);
    }
    return result;
}

void TestPermutation(SpirvCompiler& compiler, const Permutation& permutation)
{
    struct Stage { const char* entry; ShaderStage stage; const char* target; };
    std::vector<Stage> stages;
    for (const char* entry : permutation.compute)
        stages.push_back({ entry, ShaderStage::Compute, "cs_5_0" });
    if (stages.empty())
        stages = { { "VS_Main", ShaderStage::Vertex, "vs_5_0" }, { "PS_Main", ShaderStage::Pixel, "ps_5_0" } };

    const std::filesystem::path file = std::string("Engine/Shaders/") + permutation.file + ".hlsl";
    std::map<uint32_t, std::string> bindings;
    std::map<uint32_t, std::pair<uint32_t, char>> vertexOutputs;
    std::set<uint32_t> vertexFlat;
    for (const Stage& stage : stages)
    {
        std::string label = permutation.file;
        for (const ShaderDefine& define : permutation.defines)
            label += "[" + define.name + "=" + define.value + "]";
        label += std::string("@") + stage.entry;

        SpirvShader shader;
        if (!compiler.Compile(file, stage.entry, stage.stage, permutation.defines, shader))
        {
            Fail("%s does not compile to SPIR-V", label.c_str());
            continue;
        }
        spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_3);
        tools.SetMessageConsumer([&](spv_message_level_t, const char*, const spv_position_t&, const char* message) {
            std::fprintf(stderr, "spirv-val %s: %s\n", label.c_str(), message);
        });
        spvtools::ValidatorOptions options;
        options.SetScalarBlockLayout(true);
        if (!tools.Validate(shader.code.data(), shader.code.size(), options))
        {
            Fail("%s is not valid SPIR-V", label.c_str());
            continue;
        }

        FxcShader fxc;
        if (!ReflectFxc(EnginePath(file), permutation, stage.entry, stage.target, fxc))
            continue;
        const Module module(shader.code);
        if (stage.stage == ShaderStage::Compute)
            bindings.clear(); // every compute entry point is its own pipeline
        CheckResources(label, module, fxc.resources, bindings);

        // The device features SpirvCompiler.h asks for; anything else needs a decision there.
        for (const uint32_t capability : module.capabilities)
            if (capability != spv::CapabilityShader && capability != spv::CapabilityImageQuery &&
                capability != spv::CapabilityDemoteToHelperInvocation && capability != spv::CapabilityDrawParameters)
                Fail("%s: needs SPIR-V capability %u", label.c_str(), capability);
        const uint32_t model = stage.stage == ShaderStage::Vertex ? spv::ExecutionModelVertex
                             : stage.stage == ShaderStage::Pixel ? spv::ExecutionModelFragment
                                                                 : spv::ExecutionModelGLCompute;
        if (module.entryPoint != "main" || module.model != model)
            Fail("%s: entry point is %s (model %u)", label.c_str(), module.entryPoint.c_str(), module.model);

        const auto inputs  = Interface(module, spv::StorageClassInput);
        const auto outputs = Interface(module, spv::StorageClassOutput);
        switch (stage.stage)
        {
        case ShaderStage::Vertex:
            for (const auto& [location, type] : inputs)
                if (const auto it = fxc.inputs.find(location); it == fxc.inputs.end() || it->second != type)
                    Fail("%s: vertex attribute %u does not match D3D11's register", label.c_str(), location);
            vertexOutputs = outputs;
            vertexFlat    = FlatLocations(module, spv::StorageClassOutput);
            break;
        case ShaderStage::Pixel:
        {
            for (const auto& [location, type] : inputs)
                if (const auto it = vertexOutputs.find(location); it == vertexOutputs.end() || it->second != type)
                    Fail("%s: input location %u does not match the vertex shader", label.c_str(), location);
            const std::set<uint32_t> flat = FlatLocations(module, spv::StorageClassInput);
            for (const uint32_t location : vertexFlat)
                if (inputs.count(location) && !flat.count(location))
                    Fail("%s: input location %u lost nointerpolation", label.c_str(), location);
            std::set<uint32_t> targets;
            for (const auto& [location, type] : outputs)
                targets.insert(location);
            if (targets != fxc.targets)
                Fail("%s: writes %zu render targets, D3D11 writes %zu", label.c_str(), targets.size(), fxc.targets.size());
            break;
        }
        case ShaderStage::Compute:
            if (module.localSize != fxc.localSize)
                Fail("%s: thread group size differs from D3D11", label.c_str());
            break;
        }
    }
}

// An entry is reused only while every source, include and define is the same.
void TestCache()
{
    namespace fs = std::filesystem;
    const fs::path directory = fs::temp_directory_path() / "fox_spirv_cache_test";
    fs::remove_all(directory);
    fs::create_directories(directory);
    const fs::path shader = directory / "shader.hlsl", include = directory / "value.hlsli", cache = directory / "cache";
    int age = 1000;
    const auto write = [&](const fs::path& file, const char* text) {
        std::ofstream(file) << text;
        fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::seconds(--age));
    };
    write(shader, "#include \"value.hlsli\"\n#ifndef SCALE\n#define SCALE 1\n#endif\n"
                  "struct In { float4 position : POSITION; float2 uv : TEXCOORD1; };\n"
                  "float4 VS_Main(In i) : SV_Position { return i.position * VALUE * SCALE + i.uv.xyxy; }\n");
    write(include, "#define VALUE 2\n");
    const auto compile = [&](const std::vector<ShaderDefine>& defines = {}) {
        SpirvShader out;
        if (!SpirvCompiler(cache).Compile(shader, "VS_Main", ShaderStage::Vertex, defines, out))
            Fail("the cache test shader does not compile");
        return out;
    };
    const auto entries = [&] { return std::distance(fs::directory_iterator(cache), fs::directory_iterator()); };
    const auto stamp = [&] { return fs::last_write_time(fs::directory_iterator(cache)->path()); };

    const SpirvShader first = compile();
    if (entries() != 1)
        return Fail("compiling leaves one cache entry");
    const fs::path entry = fs::directory_iterator(cache)->path();
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(1);
    fs::last_write_time(entry, old);
    const SpirvShader again = compile();
    if (stamp() != old || again.code != first.code || again.sources != first.sources || again.inputs.size() != 2 ||
        again.inputs[1].semantic != first.inputs[1].semantic || again.inputs[1].semanticIndex != 1 || again.inputs[1].location != 1)
        Fail("an unchanged shader comes from the cache, complete");
    write(include, "#define VALUE 3\n");
    const SpirvShader edited = compile();
    if (edited.code == first.code || entries() != 1)
        Fail("an edited include compiles again and replaces the entry");
    if (compile({ { "SCALE", "5" } }).code == edited.code || entries() != 2)
        Fail("defines have entries of their own");
    fs::resize_file(entry, fs::file_size(entry) / 2);
    if (compile().code != edited.code)
        Fail("a damaged entry compiles again");
    fs::remove_all(directory);
}

} // namespace

int main()
{
    std::set<std::string> covered;
    for (const Permutation& permutation : k_permutations)
        covered.insert(permutation.file);
    for (const auto& entry : std::filesystem::directory_iterator(EnginePath("Engine/Shaders")))
        if (entry.path().extension() == ".hlsl" && !covered.count(entry.path().stem().string()))
            Fail("%s is missing from k_permutations", entry.path().filename().string().c_str());

    TestCache();
    SpirvCompiler compiler;
    for (const Permutation& permutation : k_permutations)
        TestPermutation(compiler, permutation);

    // Hot reload watches the sources, so includes must be reported.
    SpirvShader basic;
    if (compiler.Compile("Engine/Shaders/Basic.hlsl", "VS_Main", ShaderStage::Vertex, {}, basic))
    {
        std::set<std::string> sources;
        for (const auto& source : basic.sources)
            sources.insert(source.filename().string());
        if (sources != std::set<std::string>{ "Basic.hlsl", "Billboard.hlsli", "Equirect.hlsli" })
            Fail("Basic.hlsl reports %zu sources instead of itself, Billboard.hlsli and Equirect.hlsli", sources.size());
    }
    SpirvShader missing;
    if (compiler.Compile("Engine/Shaders/DoesNotExist.hlsl", "VS_Main", ShaderStage::Vertex, {}, missing) ||
        compiler.Compile("Engine/Shaders/Basic.hlsl", "NoSuchEntry", ShaderStage::Vertex, {}, missing))
        Fail("a missing file or entry point must not compile");

    std::printf("%zu permutations, %d resources and %d buffer layouts compared, %d failure(s)\n",
                k_permutations.size(), g_resourcesCompared, g_buffersCompared, g_failures);
    return g_failures ? 1 : 0;
}
