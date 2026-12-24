#include "Engine/Renderer/SpirvCompiler.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"
#include <slang-com-ptr.h>
#include <slang.h>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

namespace SE {

namespace {

SlangStage ToSlang(ShaderStage stage)
{
    switch (stage)
    {
    case ShaderStage::Vertex: return SLANG_STAGE_VERTEX;
    case ShaderStage::Pixel:  return SLANG_STAGE_FRAGMENT;
    case ShaderStage::Compute: break;
    }
    return SLANG_STAGE_COMPUTE;
}

const char* Text(slang::IBlob* diagnostics)
{
    return diagnostics ? static_cast<const char*>(diagnostics->getBufferPointer()) : "no diagnostics";
}

// Vertex inputs of a parameter, following structs down to their fields.
void AddInputs(slang::VariableLayoutReflection* variable, uint32_t location, std::vector<SpirvInput>& inputs)
{
    location += static_cast<uint32_t>(variable->getOffset(slang::ParameterCategory::VaryingInput));
    slang::TypeLayoutReflection* type = variable->getTypeLayout();
    if (type->getKind() == slang::TypeReflection::Kind::Struct)
    {
        for (unsigned i = 0; i < type->getFieldCount(); ++i)
            AddInputs(type->getFieldByIndex(i), location, inputs);
        return;
    }
    const char* semantic = variable->getSemanticName();
    if (semantic && std::strncmp(semantic, "SV_", 3) != 0)
        inputs.push_back({ semantic, static_cast<uint32_t>(variable->getSemanticIndex()), location });
}

} // namespace

struct SpirvCompiler::Impl
{
    Slang::ComPtr<slang::IGlobalSession> global;
};

SpirvCompiler::SpirvCompiler() : m_impl(std::make_unique<Impl>())
{
    if (SLANG_FAILED(slang::createGlobalSession(m_impl->global.writeRef())))
        SE_LOG_ERROR("SpirvCompiler: creating the Slang session failed");
}

SpirvCompiler::~SpirvCompiler() = default;

bool SpirvCompiler::Compile(const std::filesystem::path& file, const char* entryPoint, ShaderStage stage,
                            const std::vector<ShaderDefine>& defines, SpirvShader& out)
{
    if (!m_impl->global)
        return false;

    const std::filesystem::path path = EnginePath(file);
    const std::string name = path.u8string();
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        SE_LOG_ERROR("SpirvCompiler: cannot read %s", name.c_str());
        return false;
    }
    const std::string source(std::istreambuf_iterator<char>(in), {});

    // Mirrors Slang's internal register kinds, which slang.h does not declare;
    // ShaderSpirvTests checks each one. A shift option holds the kind in its top byte
    // and the descriptor set (0) below. Slang 2026.5 misapplies shifts that are also
    // set on the session, so they go on the target only.
    enum RegisterKind { Uav, Sampler, Srv, Cbv };
    const auto flag = [](slang::CompilerOptionName option) {
        slang::CompilerOptionEntry entry{ option, {} };
        entry.value.intValue0 = 1;
        return entry;
    };
    const auto shift = [](RegisterKind kind, uint32_t offset) {
        slang::CompilerOptionEntry entry{ slang::CompilerOptionName::VulkanBindShift, {} };
        entry.value.intValue0 = kind << 24;
        entry.value.intValue1 = static_cast<int32_t>(offset);
        return entry;
    };
    const slang::CompilerOptionEntry options[] = {
        flag(slang::CompilerOptionName::ForceDXLayout),
        flag(slang::CompilerOptionName::VulkanUseDxPositionW),
        shift(Cbv, k_vulkanCbvShift),
        shift(Srv, k_vulkanSrvShift),
        shift(Sampler, k_vulkanSamplerShift),
        shift(Uav, k_vulkanUavShift),
    };
    slang::TargetDesc target;
    target.format                   = SLANG_SPIRV;
    target.profile                  = m_impl->global->findProfile("spirv_1_6");
    target.compilerOptionEntries    = options;
    target.compilerOptionEntryCount = static_cast<uint32_t>(std::size(options));

    std::vector<slang::PreprocessorMacroDesc> macros;
    for (const ShaderDefine& define : defines)
        macros.push_back({ define.name.c_str(), define.value.c_str() });

    slang::SessionDesc desc;
    desc.targets                 = &target;
    desc.targetCount             = 1;
    // Slang 2026.5 ignores row_major on matrix arrays, so it has to be the default;
    // DxbcCompiler gives FXC the same one.
    desc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_ROW_MAJOR;
    desc.preprocessorMacros      = macros.data();
    desc.preprocessorMacroCount  = static_cast<SlangInt>(macros.size());
    Slang::ComPtr<slang::ISession> session;
    if (SLANG_FAILED(m_impl->global->createSession(desc, session.writeRef())))
    {
        SE_LOG_ERROR("SpirvCompiler: Slang rejected the options for %s", name.c_str());
        return false;
    }

    Slang::ComPtr<slang::IBlob> diagnostics;
    const auto fail = [&] {
        SE_LOG_ERROR("SpirvCompiler [%s@%s]: %s", name.c_str(), entryPoint, Text(diagnostics));
        return false;
    };

    // The session owns the module.
    slang::IModule* module = session->loadModuleFromSourceString(
        path.stem().u8string().c_str(), name.c_str(), source.c_str(), diagnostics.writeRef());
    if (!module)
        return fail();
    Slang::ComPtr<slang::IEntryPoint> entry;
    if (SLANG_FAILED(module->findAndCheckEntryPoint(entryPoint, ToSlang(stage), entry.writeRef(),
                                                    diagnostics.writeRef())))
        return fail();
    slang::IComponentType* const parts[] = { module, entry };
    Slang::ComPtr<slang::IComponentType> program, linked;
    if (SLANG_FAILED(session->createCompositeComponentType(parts, 2, program.writeRef(), diagnostics.writeRef())) ||
        SLANG_FAILED(program->link(linked.writeRef(), diagnostics.writeRef())))
        return fail();
    Slang::ComPtr<slang::IBlob> code;
    if (SLANG_FAILED(linked->getEntryPointCode(0, 0, code.writeRef(), diagnostics.writeRef())))
        return fail();

    out.code.resize(code->getBufferSize() / sizeof(uint32_t));
    std::memcpy(out.code.data(), code->getBufferPointer(), out.code.size() * sizeof(uint32_t));
    out.inputs.clear();
    if (stage == ShaderStage::Vertex)
        if (slang::EntryPointReflection* reflection = linked->getLayout()->getEntryPointByIndex(0))
            for (unsigned i = 0; i < reflection->getParameterCount(); ++i)
                AddInputs(reflection->getParameterByIndex(i), 0, out.inputs);
    out.sources.clear();
    for (SlangInt32 i = 0; i < module->getDependencyFileCount(); ++i)
        out.sources.push_back(std::filesystem::u8path(module->getDependencyFilePath(i)).lexically_normal());
    return true;
}

} // namespace SE
