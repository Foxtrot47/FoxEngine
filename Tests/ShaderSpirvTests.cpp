// Compiles every engine shader permutation to SPIR-V, validates it for Vulkan 1.3 and
// checks what the renderer relies on: HLSL's buffer packing, the binding ranges and matching stages.
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Renderer/SpirvCompiler.h"
#include <spirv-tools/libspirv.hpp>
#include <spirv/unified1/spirv.hpp>
#include <algorithm>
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
    { "Basic", { { "FOX_PREPASS", "1" } }, {} },
    { "Basic", { { "FOX_PREPASS", "1" }, { "FOX_TERRAIN", "1" } }, {} },
    { "Basic", { { "FOX_PREPASSED", "1" } }, {} },
    { "Basic", { { "FOX_PREPASSED", "1" }, { "FOX_TERRAIN", "1" } }, {} },
    { "ShadowDepth", {}, {} },
    { "ShadowDepth", { { "SHADOW_ALPHA_TEST", "1" } }, {} },
    { "DepthClear", {}, {} },
    { "ShadowCacheResolve", {}, {} },
    { "DepthMinMax", {}, { "CS_Main" } },
    { "UI", {}, {} },
    { "DecalBlit", {}, {} },
    { "Mirror", {}, {} },
    { "Skybox", {}, {} },
    { "ProceduralSky", {}, {} },
    { "ProceduralSky", { { "FOX_SKY_MS_LUT", "1" } }, {} },
    { "EnvironmentFilter", {}, {} },
    { "CubeToEquirect", {}, {} },
    { "ContactShadows", {}, {} },
    { "RaySceneView", {}, {} },
    { "PathTrace", { { "PATH_RESOLVE", "0" } }, {} },
    { "PathTrace", { { "PATH_RESOLVE", "1" } }, {} },
    { "SSAO", {}, {} },
    { "SSAOBlur", {}, {} },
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
    { "RTAO", { { "RTAO_PASS", "0" } }, { "CS_Main" } },
    { "RTAO", { { "RTAO_PASS", "1" } }, { "CS_Main" } },
    { "RayReflections", {}, { "CS_Main" } },
    { "GlobalIllumination", { { "GI_PASS", "0" } }, { "CS_Main" } },
    { "GlobalIllumination", { { "GI_PASS", "1" } }, { "CS_Main" } },
    { "GlobalIllumination", { { "GI_PASS", "2" } }, { "CS_Main" } },
    { "GlobalIllumination", { { "GI_PASS", "3" } }, { "CS_Main" } },
    { "GlobalIllumination", { { "GI_PASS", "4" } }, { "CS_Main" } },
};

// The files that declare their matrices column_major; the others declare row_major.
const std::set<std::string> k_columnMajor = { "Mirror", "Skybox" };

// One vector or scalar in memory: byte offset, component count, 'f'/'i'/'u', and
// whether it is a row or a column when it is part of a matrix ('-' otherwise).
using Leaf = std::tuple<uint32_t, uint32_t, char, char>;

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
            case spv::OpVariable: variables.push_back({ w[2], w[1], w[3] }); break;
            case spv::OpDecorate: decorations[w[1]].values[w[2]] = length > 3 ? w[3] : 0; break;
            case spv::OpMemberDecorate: members[{ w[1], w[2] }].values[w[3]] = length > 4 ? w[4] : 0; break;
            case spv::OpTypeInt:
            case spv::OpTypeFloat:
            case spv::OpTypeVector:
            case spv::OpTypeMatrix:
            case spv::OpTypeImage:
            case spv::OpTypeSampler:
            case spv::OpTypeAccelerationStructureKHR:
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

    bool PositionIsInvariant() const
    {
        const auto marked = [](const Decorations& d) {
            const auto builtIn = d.values.find(spv::DecorationBuiltIn);
            return builtIn != d.values.end() && builtIn->second == spv::BuiltInPosition && d.values.count(spv::DecorationInvariant);
        };
        return std::any_of(decorations.begin(), decorations.end(), [&](const auto& d) { return marked(d.second); }) ||
               std::any_of(members.begin(), members.end(), [&](const auto& m) { return marked(m.second); });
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

// ---- HLSL packing ----------------------------------------------------------

// Where HLSL puts a value of this type that follows `offset`, which moves past it. Constant buffers
// keep vectors inside 16-byte registers and start arrays, matrices and structs on one; structured
// buffers are packed tightly. `rows`: matrices are declared row_major.
void Pack(const Module& module, uint32_t id, bool constantBuffer, bool rows, uint32_t& offset, std::vector<Leaf>& out)
{
    const auto align = [&] { if (constantBuffer) offset = (offset + 15) & ~15u; };
    const Module::Type& type = module.types.at(id);
    switch (type.op)
    {
    case spv::OpTypeInt:
    case spv::OpTypeFloat:
        out.emplace_back(offset, 1, module.ScalarKind(id), '-');
        offset += 4;
        break;
    case spv::OpTypeVector:
        if (constantBuffer && offset % 16 + type.operands[1] * 4 > 16)
            align();
        out.emplace_back(offset, type.operands[1], module.ScalarKind(type.operands[0]), '-');
        offset += type.operands[1] * 4;
        break;
    case spv::OpTypeMatrix:
    {
        const Module::Type& column = module.types.at(type.operands[0]);
        const uint32_t vectors = rows ? type.operands[1] : column.operands[1];
        const uint32_t width   = rows ? column.operands[1] : type.operands[1];
        for (uint32_t i = 0; i < vectors; ++i)
        {
            align();
            out.emplace_back(offset, width, module.ScalarKind(column.operands[0]), rows ? 'r' : 'c');
            offset += width * 4;
        }
        break;
    }
    case spv::OpTypeArray:
        for (uint32_t i = 0; i < module.constants.at(type.operands[1]); ++i)
        {
            align();
            Pack(module, type.operands[0], constantBuffer, rows, offset, out);
        }
        break;
    case spv::OpTypeStruct:
        align();
        for (const uint32_t member : type.operands)
            Pack(module, member, constantBuffer, rows, offset, out);
        break;
    default: Fail("unexpected type in a buffer (op %d)", type.op); break;
    }
}

// ---- Checks ----------------------------------------------------------------

int g_resourcesChecked = 0;
int g_buffersChecked = 0;

std::string Kind(const Module& module, const Module::Variable& variable)
{
    const Module::Type& type = module.types.at(module.types.at(variable.pointerType).operands[1]);
    uint32_t unused = 0;
    if (type.op == spv::OpTypeSampler)
        return "sampler";
    if (type.op == spv::OpTypeAccelerationStructureKHR)
        return "ray scene";
    if (type.op == spv::OpTypeImage)
    {
        if (type.operands[5] == 2) // Sampled: used without a sampler
            return "storage texture";
        const std::string dimension = type.operands[1] == spv::Dim2D ? "2D" : type.operands[1] == spv::DimCube ? "Cube" : "?";
        return "texture " + dimension + (type.operands[3] ? "Array" : "");
    }
    if (variable.storage == spv::StorageClassUniform)
        return "cbuffer";
    return module.Find(variable.id, spv::DecorationNonWritable, unused) ? "srv buffer" : "uav buffer";
}

// `bindings` spans the permutation's stages: a pipeline shares one descriptor set.
void CheckResources(const std::string& label, const Module& module, bool rowMajor, std::map<uint32_t, std::string>& bindings)
{
    std::set<uint32_t> used;
    for (const Module::Variable& variable : module.variables)
    {
        uint32_t binding = 0, set = 0;
        if (!module.Find(variable.id, spv::DecorationBinding, binding))
            continue;
        const std::string name = module.names.count(variable.id) ? module.names.at(variable.id) : "?";
        module.Find(variable.id, spv::DecorationDescriptorSet, set);
        if (set == 1 && name == "g_textures" && binding == 0)
            continue; // the bindless textures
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
        const uint32_t      shift   = kind == "cbuffer" ? k_vulkanCbvShift
                                    : kind == "sampler" ? k_vulkanSamplerShift
                                    : kind == "uav buffer" || kind == "storage texture" ? k_vulkanUavShift : k_vulkanSrvShift;
        if (binding < shift || binding >= shift + 100)
            Fail("%s: %s (%s) has binding %u", label.c_str(), name.c_str(), kind.c_str(), binding);
        ++g_resourcesChecked;
        if (type.op != spv::OpTypeStruct)
            continue;

        const bool        constantBuffer = variable.storage == spv::StorageClassUniform;
        std::vector<Leaf> leaves, expected;
        uint32_t          size = 0;
        if (constantBuffer)
        {
            module.Flatten(pointee, 0, {}, leaves);
            Pack(module, pointee, true, rowMajor, size, expected);
        }
        else
        {
            const uint32_t runtimeArray = type.operands[0];
            const uint32_t element      = module.types.at(runtimeArray).operands[0];
            const auto&    member       = module.members.at({ pointee, 0 });
            module.Flatten(element, 0, member, leaves);
            Pack(module, element, false, rowMajor, size, expected);
            const uint32_t stride = module.decorations.at(runtimeArray).values.at(spv::DecorationArrayStride);
            if (stride != size)
                Fail("%s: %s has stride %u instead of %u", label.c_str(), name.c_str(), stride, size);
        }
        if (leaves != expected)
            Fail("%s: layout of %s differs\n  SPIR-V %s\n  HLSL   %s", label.c_str(), name.c_str(),
                 Describe(leaves).c_str(), Describe(expected).c_str());
        ++g_buffersChecked;
    }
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
    struct Stage { const char* entry; ShaderStage stage; };
    std::vector<Stage> stages;
    for (const char* entry : permutation.compute)
        stages.push_back({ entry, ShaderStage::Compute });
    if (stages.empty())
        stages = { { "VS_Main", ShaderStage::Vertex }, { "PS_Main", ShaderStage::Pixel } };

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

        const Module module(shader.code);
        if (stage.stage == ShaderStage::Compute)
            bindings.clear(); // every compute entry point is its own pipeline
        CheckResources(label, module, !k_columnMajor.count(permutation.file), bindings);

        // The device features SpirvCompiler.h asks for; anything else needs a decision there.
        const bool rays = module.capabilities.count(spv::CapabilityRayQueryKHR) != 0 || permutation.file == std::string("RTAO") ||
                          permutation.file == std::string("GlobalIllumination");
        for (const uint32_t capability : module.capabilities)
        {
            if (rays && (capability == spv::CapabilityRayQueryKHR || capability == spv::CapabilityInt64 ||
                         capability == spv::CapabilityPhysicalStorageBufferAddresses || capability == spv::CapabilityShaderNonUniform ||
                         capability == spv::CapabilitySampledImageArrayNonUniformIndexing ||
                         capability == spv::CapabilityStorageImageReadWithoutFormat ||
                         capability == spv::CapabilityStorageImageWriteWithoutFormat))
                continue; // Device::RayTracing includes them
            if (capability != spv::CapabilityShader && capability != spv::CapabilityImageQuery &&
                capability != spv::CapabilityDemoteToHelperInvocation && capability != spv::CapabilityDrawParameters &&
                capability != spv::CapabilityRuntimeDescriptorArray && capability != spv::CapabilitySampledImageArrayDynamicIndexing)
                Fail("%s: needs SPIR-V capability %u", label.c_str(), capability);
        }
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
        {
            // The backend finds attributes by the semantics the compiler reports.
            std::set<uint32_t> reported;
            for (const SpirvInput& input : shader.inputs)
                reported.insert(input.location);
            for (const auto& [location, type] : inputs)
                if (!reported.count(location))
                    Fail("%s: vertex attribute %u has no semantic", label.c_str(), location);
            vertexOutputs = outputs;
            // Passes that test depth with EQUAL rely on it.
            if (!module.PositionIsInvariant())
                Fail("%s: SV_Position is not invariant", label.c_str());
            vertexFlat    = FlatLocations(module, spv::StorageClassOutput);
            break;
        }
        case ShaderStage::Pixel:
        {
            for (const auto& [location, type] : inputs)
                if (const auto it = vertexOutputs.find(location); it == vertexOutputs.end() || it->second != type)
                    Fail("%s: input location %u does not match the vertex shader", label.c_str(), location);
            const std::set<uint32_t> flat = FlatLocations(module, spv::StorageClassInput);
            for (const uint32_t location : vertexFlat)
                if (inputs.count(location) && !flat.count(location))
                    Fail("%s: input location %u lost nointerpolation", label.c_str(), location);
            if (!outputs.empty() && outputs.rbegin()->first + 1 != outputs.size())
                Fail("%s: leaves out a render target below %u", label.c_str(), outputs.rbegin()->first);
            break;
        }
        case ShaderStage::Compute: break;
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

// The packing cases the engine's own buffers avoid today, and a matrix array: Slang ignores row_major there.
void TestPacking()
{
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "fox_spirv_packing.hlsl";
    std::ofstream(file) << "struct S { float3 e; };\n"
                           "cbuffer Packing : register(b0) { float3 a; float2 b; float c[2]; float d; S s; float f; row_major float4x4 m[2]; };\n"
                           "float4 VS_Main() : SV_Position { return float4(a, d) + b.xyxy + c[1] + s.e.xyzx + f + m[1][2]; }\n";
    SpirvShader shader;
    const bool compiled = SpirvCompiler().Compile(file, "VS_Main", ShaderStage::Vertex, {}, shader);
    fs::remove(file);
    if (!compiled)
        return Fail("the packing test shader does not compile");
    const Module module(shader.code);
    std::map<uint32_t, std::string> bindings;
    CheckResources("packing", module, true, bindings);
    for (const Module::Variable& variable : module.variables)
        if (variable.storage == spv::StorageClassUniform)
        {
            std::vector<Leaf> leaves;
            module.Flatten(module.types.at(variable.pointerType).operands[1], 0, {}, leaves);
            if (Describe(leaves) != "0:f3 16:f2 32:f1 48:f1 52:f1 64:f3 76:f1 "
                                    "80:f4r 96:f4r 112:f4r 128:f4r 144:f4r 160:f4r 176:f4r 192:f4r ")
                Fail("HLSL packs the test buffer differently: %s", Describe(leaves).c_str());
        }
    if (bindings.size() != 1)
        Fail("the packing test has one buffer");
}

// A game's shader, outside Engine/Shaders, finds the engine's includes.
void TestGameShader()
{
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "fox_spirv_game.hlsl";
    std::ofstream(file) << "#include \"Fullscreen.hlsli\"\n";
    SpirvShader shader;
    const bool compiled = SpirvCompiler().Compile(file, "VS_Main", ShaderStage::Vertex, {}, shader);
    fs::remove(file);
    if (!compiled)
        Fail("a shader outside Engine/Shaders cannot include Fullscreen.hlsli");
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
    TestPacking();
    TestGameShader();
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
        if (sources != std::set<std::string>{ "Basic.hlsl", "Billboard.hlsli", "Brdf.hlsli", "Cabin.hlsli", "Decals.hlsli", "Environment.hlsli",
                                                 "Equirect.hlsli", "FarSunShadow.hlsli", "Frame.hlsli", "GlobalIllumination.hlsli", "Lights.hlsli", "Material.hlsli" })
            Fail("Basic.hlsl reports %zu sources instead of itself and its eleven includes", sources.size());
    }
    SpirvShader missing;
    if (compiler.Compile("Engine/Shaders/DoesNotExist.hlsl", "VS_Main", ShaderStage::Vertex, {}, missing) ||
        compiler.Compile("Engine/Shaders/Basic.hlsl", "NoSuchEntry", ShaderStage::Vertex, {}, missing))
        Fail("a missing file or entry point must not compile");

    std::printf("%zu permutations, %d resources and %d buffer layouts checked, %d failure(s)\n",
                k_permutations.size(), g_resourcesChecked, g_buffersChecked, g_failures);
    return g_failures ? 1 : 0;
}
