#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"
#include <windows.h>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

namespace SE {

namespace {

// #include handler that resolves like D3D_COMPILE_STANDARD_FILE_INCLUDE (relative
// to the including file, then the root file's directory) and records every file
// it opens, so hot reload can watch includes too.
class RecordingInclude : public ID3DInclude
{
public:
    explicit RecordingInclude(const std::filesystem::path& root) : m_rootDir(root.parent_path())
    {
        m_dirStack.push_back(m_rootDir);
    }

    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR fileName, LPCVOID, LPCVOID* data, UINT* bytes) override
    {
        const std::filesystem::path name = std::filesystem::u8path(fileName);
        std::filesystem::path path = m_dirStack.back() / name;
        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
            path = m_rootDir / name;
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return E_FAIL;
        auto* buffer = new std::string(std::istreambuf_iterator<char>(in), {});
        m_buffers.emplace_back(buffer);
        m_dirStack.push_back(path.parent_path());
        m_dataDirs.emplace_back(buffer->data(), m_dirStack.size() - 1);
        files.push_back(path.lexically_normal());
        *data  = buffer->data();
        *bytes = static_cast<UINT>(buffer->size());
        return S_OK;
    }

    HRESULT __stdcall Close(LPCVOID data) override
    {
        for (auto it = m_dataDirs.begin(); it != m_dataDirs.end(); ++it)
            if (it->first == data)
            {
                m_dirStack.resize(it->second);
                m_dataDirs.erase(it);
                break;
            }
        return S_OK;
    }

    std::vector<std::filesystem::path> files;

private:
    std::filesystem::path                              m_rootDir;
    std::vector<std::filesystem::path>                 m_dirStack;
    std::vector<std::pair<const void*, size_t>>        m_dataDirs;
    std::vector<std::unique_ptr<std::string>>          m_buffers;
};

} // namespace

void ShaderLibrary::Init(ID3D11Device* device)
{
    m_device = device;
}

std::string ShaderLibrary::MakeKey(const std::wstring& file,
                                    const std::vector<ShaderDefine>& defines) const
{
    // Narrow file path via WideCharToMultiByte + sorted defines → unique cache key.
    int len = WideCharToMultiByte(CP_UTF8, 0, file.c_str(), (int)file.size(), nullptr, 0, nullptr, nullptr);
    std::string key(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, file.c_str(), (int)file.size(), key.data(), len, nullptr, nullptr);
    key += '|';
    // Sort defines by name so order doesn't affect the key.
    auto sorted = defines;
    std::sort(sorted.begin(), sorted.end(),
        [](const ShaderDefine& a, const ShaderDefine& b) { return a.name < b.name; });
    for (auto& d : sorted)
    {
        key += d.name;
        key += '=';
        key += d.value;
        key += ';';
    }
    return key;
}

bool ShaderLibrary::Compile(const Entry& entry, const char* entryPoint, const char* target,
                            Microsoft::WRL::ComPtr<ID3DBlob>& outBlob,
                            std::vector<std::filesystem::path>* outSources) const
{
    const auto sourcePath = EnginePath(entry.file);

    std::vector<D3D_SHADER_MACRO> macros;
    for (auto& d : entry.defines)
        macros.push_back({ d.name.c_str(), d.value.c_str() });
    macros.push_back({ nullptr, nullptr });

    // Row-major by default, as SpirvCompiler must do for Slang.
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_PACK_MATRIX_ROW_MAJOR;
#ifdef SE_DEBUG
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif

    RecordingInclude include(sourcePath);
    Microsoft::WRL::ComPtr<ID3DBlob> errBlob;
    const HRESULT hr = D3DCompileFromFile(sourcePath.c_str(), macros.data(), &include,
                                          entryPoint, target, flags, 0, &outBlob, &errBlob);
    if (FAILED(hr))
    {
        SE_LOG_ERROR("ShaderLibrary %s [%ls@%s]: %s", target, entry.file.c_str(), entryPoint,
                     errBlob ? (const char*)errBlob->GetBufferPointer() : "compile failed");
        return false;
    }
    if (outSources)
    {
        outSources->push_back(sourcePath.lexically_normal());
        outSources->insert(outSources->end(), include.files.begin(), include.files.end());
    }
    return true;
}

void ShaderLibrary::StampSources(Entry& entry, const std::vector<std::filesystem::path>& files)
{
    entry.sources.clear();
    for (const auto& file : files)
    {
        if (std::any_of(entry.sources.begin(), entry.sources.end(),
                        [&](const auto& s) { return s.first == file; }))
            continue;
        std::error_code ec;
        entry.sources.emplace_back(file, std::filesystem::last_write_time(file, ec));
    }
}

bool ShaderLibrary::SourcesChanged(const Entry& entry)
{
    for (const auto& [file, stamp] : entry.sources)
    {
        std::error_code ec;
        const auto now = std::filesystem::last_write_time(file, ec);
        if (!ec && now != stamp)
            return true;
    }
    return false;
}

const ShaderPermutation* ShaderLibrary::Get(const std::wstring& hlslFile,
                                             const std::vector<ShaderDefine>& defines)
{
    std::string key = MakeKey(hlslFile, defines);
    auto it = m_cache.find(key);
    if (it != m_cache.end())
        return it->second.second.get();

    Entry entry{ hlslFile, defines, {}, {} };
    auto perm = std::make_unique<ShaderPermutation>();
    if (!ReloadPermutation(entry, *perm))
        return nullptr;
    auto [insertIt, _] = m_cache.emplace(std::move(key), std::make_pair(std::move(entry), std::move(perm)));
    return insertIt->second.second.get();
}

const ComputeShader* ShaderLibrary::GetCS(const std::wstring& hlslFile,
                                          const char* entryPoint,
                                          const std::vector<ShaderDefine>& defines)
{
    std::string key = MakeKey(hlslFile, defines) + "@" + entryPoint;
    auto it = m_csCache.find(key);
    if (it != m_csCache.end())
        return it->second.second.get();

    Entry entry{ hlslFile, defines, entryPoint, {} };
    auto cs = std::make_unique<ComputeShader>();
    if (!ReloadCompute(entry, *cs))
        return nullptr;
    auto [insertIt, _] = m_csCache.emplace(std::move(key), std::make_pair(std::move(entry), std::move(cs)));
    return insertIt->second.second.get();
}

bool ShaderLibrary::ReloadPermutation(Entry& entry, ShaderPermutation& perm)
{
    std::vector<std::filesystem::path> sources;
    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob, psBlob;
    if (!Compile(entry, "VS_Main", "vs_5_0", vsBlob, &sources) ||
        !Compile(entry, "PS_Main", "ps_5_0", psBlob, &sources))
    {
        StampSources(entry, sources.empty() ? std::vector<std::filesystem::path>{ EnginePath(entry.file) } : sources);
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader>  ps;
    if (FAILED(m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)) ||
        FAILED(m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)))
    {
        SE_LOG_ERROR("ShaderLibrary: creating shaders for %ls failed", entry.file.c_str());
        return false;
    }
    StampSources(entry, sources);
    perm.vs = std::move(vs);
    perm.ps = std::move(ps);
    perm.vsBlob = std::move(vsBlob);
    return true;
}

bool ShaderLibrary::ReloadCompute(Entry& entry, ComputeShader& cs)
{
    std::vector<std::filesystem::path> sources;
    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    if (!Compile(entry, entry.entryPoint.c_str(), "cs_5_0", blob, &sources))
    {
        StampSources(entry, sources.empty() ? std::vector<std::filesystem::path>{ EnginePath(entry.file) } : sources);
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    const HRESULT hr = m_device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader);
    if (FAILED(hr))
    {
        SE_LOG_ERROR("ShaderLibrary: CreateComputeShader failed (0x%08X)", hr);
        return false;
    }
    StampSources(entry, sources);
    cs.cs = std::move(shader);
    return true;
}

void ShaderLibrary::PollHotReload(float deltaTime)
{
    if (!hotReload || !m_device)
        return;
    m_pollTimer += deltaTime;
    if (m_pollTimer < 0.5f)
        return;
    m_pollTimer = 0.0f;

    for (auto& [key, value] : m_cache)
        if (SourcesChanged(value.first))
        {
            // On failure the stamps are refreshed and the old shader stays bound.
            if (ReloadPermutation(value.first, *value.second))
                SE_LOG_INFO("ShaderLibrary: reloaded %s", key.c_str());
        }
    for (auto& [key, value] : m_csCache)
        if (SourcesChanged(value.first))
        {
            if (ReloadCompute(value.first, *value.second))
                SE_LOG_INFO("ShaderLibrary: reloaded %s", key.c_str());
        }
}

} // namespace SE
