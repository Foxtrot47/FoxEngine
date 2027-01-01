#include "Engine/Renderer/SpirvCompiler.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"
#include "Engine/Core/CacheFile.h"
#include <slang-com-ptr.h>
#include <slang.h>
#include <cstring>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <string>

namespace SE {

namespace {

// Raise it when the options in CompileSource or the entry layout change.
constexpr int k_cacheVersion = 2;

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

// A cache entry is a sequence of 32-bit words and length-prefixed blobs.
struct EntryWriter
{
    std::string bytes;
    void Word(uint32_t value) { bytes.append(reinterpret_cast<const char*>(&value), sizeof(value)); }
    void Blob(const void* data, size_t size)
    {
        Word(static_cast<uint32_t>(size));
        bytes.append(static_cast<const char*>(data), size);
    }
    void Text(const std::string& text) { Blob(text.data(), text.size()); }
};

struct EntryReader // the checksum vouches for the contents
{
    const std::string& bytes;
    size_t             at = 0;
    uint32_t Word()
    {
        uint32_t value = 0;
        std::memcpy(&value, bytes.data() + at, sizeof(value));
        at += sizeof(value);
        return value;
    }
    std::string Text()
    {
        const uint32_t size = Word();
        at += size;
        return bytes.substr(at - size, size);
    }
};

std::string HashOf(const std::string& bytes)
{
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(HashBytes(bytes.data(), bytes.size())));
    return text;
}

// False when there is no entry or a source changed since.
bool ReadEntry(const std::filesystem::path& file, const std::string& key, SpirvShader& out)
{
    std::string bytes, source;
    if (!ReadCacheFile(file, bytes))
        return false;
    EntryReader in{ bytes };
    if (in.Text() != key)
        return false;
    out = {};
    for (uint32_t i = in.Word(); i > 0; --i)
    {
        out.sources.push_back(std::filesystem::u8path(in.Text()));
        if (const std::string hash = in.Text(); !ReadWholeFile(out.sources.back(), source) || HashOf(source) != hash)
            return false;
    }
    for (uint32_t i = in.Word(); i > 0; --i)
    {
        SpirvInput input;
        input.semantic = in.Text();
        input.semanticIndex = in.Word();
        input.location = in.Word();
        out.inputs.push_back(std::move(input));
    }
    const std::string code = in.Text();
    out.code.resize(code.size() / sizeof(uint32_t));
    std::memcpy(out.code.data(), code.data(), code.size());
    return true;
}

void WriteEntry(const std::filesystem::path& file, const std::string& key, const SpirvShader& shader,
                std::filesystem::file_time_type compiledAt)
{
    EntryWriter out;
    out.Text(key);
    out.Word(static_cast<uint32_t>(shader.sources.size()));
    std::string source;
    for (const std::filesystem::path& path : shader.sources)
    {
        // Edited while it compiled: the hash might not be of what the code came from. File times
        // can lag behind the clock, hence the margin.
        std::error_code ec;
        if (!ReadWholeFile(path, source) ||
            std::filesystem::last_write_time(path, ec) >= compiledAt - std::chrono::seconds(1) || ec)
            return;
        out.Text(path.u8string());
        out.Text(HashOf(source));
    }
    out.Word(static_cast<uint32_t>(shader.inputs.size()));
    for (const SpirvInput& input : shader.inputs)
    {
        out.Text(input.semantic);
        out.Word(input.semanticIndex);
        out.Word(input.location);
    }
    out.Blob(shader.code.data(), shader.code.size() * sizeof(uint32_t));
    WriteCacheFile(file, out.bytes);
}

// Passes that test depth with EQUAL need the same position from every shader built from this code.
// Slang drops `precise` and has no spelling for this in HLSL.
void MarkPositionInvariant(std::vector<uint32_t>& code)
{
    enum : uint32_t { Decorate = 71, MemberDecorate = 72, BuiltIn = 11, Position = 0, Invariant = 18 };
    for (size_t i = 5; i < code.size(); i += code[i] >> 16)
    {
        const uint32_t op = code[i] & 0xFFFF, words = code[i] >> 16;
        if (words == 0)
            return;
        if (op == Decorate && code[i + 2] == BuiltIn && code[i + 3] == Position)
        {
            const uint32_t mark[] = { (3u << 16) | Decorate, code[i + 1], Invariant };
            code.insert(code.begin() + i, std::begin(mark), std::end(mark));
            return;
        }
        if (op == MemberDecorate && code[i + 3] == BuiltIn && code[i + 4] == Position)
        {
            const uint32_t mark[] = { (4u << 16) | MemberDecorate, code[i + 1], code[i + 2], Invariant };
            code.insert(code.begin() + i, std::begin(mark), std::end(mark));
            return;
        }
    }
}

} // namespace

struct SpirvCompiler::Impl
{
    std::filesystem::path                cacheDirectory;
    Slang::ComPtr<slang::IGlobalSession> global; // created by the first shader the cache does not have
};

SpirvCompiler::SpirvCompiler(std::filesystem::path cacheDirectory) : m_impl(std::make_unique<Impl>())
{
    m_impl->cacheDirectory = std::move(cacheDirectory);
}

SpirvCompiler::~SpirvCompiler() = default;

bool SpirvCompiler::Compile(const std::filesystem::path& file, const char* entryPoint, ShaderStage stage,
                            const std::vector<ShaderDefine>& defines, SpirvShader& out, const SpirvOptions& options)
{
    const std::filesystem::path path = EnginePath(file);
    std::filesystem::path entry;
    std::string key;
    if (!m_impl->cacheDirectory.empty())
    {
        key = std::to_string(k_cacheVersion) + '|' + spGetBuildTagString() + '|' + path.u8string() + '|' + entryPoint + '|' +
              std::to_string(static_cast<int>(stage));
        for (const ShaderDefine& define : defines)
            key += '|' + define.name + '=' + define.value;
        key += '|' + std::to_string(options.samplerShift);
        for (const std::filesystem::path& directory : options.includeDirectories)
            key += '|' + directory.u8string();
        entry = m_impl->cacheDirectory / (HashOf(key) + ".spv");
        if (ReadEntry(entry, key, out))
            return true;
    }
    const auto now = std::filesystem::file_time_type::clock::now();
    std::string source;
    if (!ReadWholeFile(path, source))
    {
        SE_LOG_ERROR("SpirvCompiler: cannot read %s", path.u8string().c_str());
        return false;
    }
    if (!CompileSource(path, source, entryPoint, stage, defines, options, out))
        return false;
    if (!entry.empty())
        WriteEntry(entry, key, out, now);
    return true;
}

bool SpirvCompiler::CompileSource(const std::filesystem::path& path, const std::string& source, const char* entryPoint,
                                  ShaderStage stage, const std::vector<ShaderDefine>& defines, const SpirvOptions& options, SpirvShader& out)
{
    if (!m_impl->global && SLANG_FAILED(slang::createGlobalSession(m_impl->global.writeRef())))
    {
        SE_LOG_ERROR("SpirvCompiler: creating the Slang session failed");
        return false;
    }
    const std::string name = path.u8string();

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
    const slang::CompilerOptionEntry entries[] = {
        flag(slang::CompilerOptionName::ForceDXLayout),
        flag(slang::CompilerOptionName::VulkanUseDxPositionW),
        shift(Cbv, k_vulkanCbvShift),
        shift(Srv, k_vulkanSrvShift),
        shift(Sampler, options.samplerShift),
        shift(Uav, k_vulkanUavShift),
    };
    slang::TargetDesc target;
    target.format                   = SLANG_SPIRV;
    target.profile                  = m_impl->global->findProfile("spirv_1_6");
    target.compilerOptionEntries    = entries;
    target.compilerOptionEntryCount = static_cast<uint32_t>(std::size(entries));

    std::vector<slang::PreprocessorMacroDesc> macros;
    for (const ShaderDefine& define : defines)
        macros.push_back({ define.name.c_str(), define.value.c_str() });

    std::vector<std::string> directories;
    std::vector<const char*> searchPaths;
    for (const std::filesystem::path& directory : options.includeDirectories)
        directories.push_back(EnginePath(directory).u8string());
    directories.push_back(EnginePath("Engine/Shaders").u8string()); // for the shaders of games
    for (const std::string& directory : directories)
        searchPaths.push_back(directory.c_str());

    slang::SessionDesc desc;
    desc.searchPaths             = searchPaths.data();
    desc.searchPathCount         = static_cast<SlangInt>(searchPaths.size());
    desc.targets                 = &target;
    desc.targetCount             = 1;
    // Slang 2026.5 ignores row_major on matrix arrays, so it has to be the default.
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
        MarkPositionInvariant(out.code);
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
