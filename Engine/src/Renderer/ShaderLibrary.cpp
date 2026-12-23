#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"
#include "RHI/D3D11/DxbcCompiler.h"
#include <algorithm>
#include <system_error>

namespace SE {

void ShaderLibrary::Init(Rhi::Device& device)
{
    m_device = D3D11(device);
}

std::string ShaderLibrary::MakeKey(const std::string& file,
                                    const std::vector<ShaderDefine>& defines) const
{
    std::string key = file;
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
    return CompileDxbc(entry.file, entryPoint, target, entry.defines, outBlob, outSources);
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

const ShaderPermutation* ShaderLibrary::Get(const std::string& hlslFile,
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

const ComputeShader* ShaderLibrary::GetCS(const std::string& hlslFile,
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
        SE_LOG_ERROR("ShaderLibrary: creating shaders for %s failed", entry.file.c_str());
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
