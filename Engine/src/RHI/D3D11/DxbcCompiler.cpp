#include "RHI/D3D11/DxbcCompiler.h"

#include <fstream>
#include <iterator>
#include <memory>
#include <system_error>
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"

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

    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR fileName, LPCVOID, LPCVOID* data, UINT* bytes) noexcept override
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

    HRESULT __stdcall Close(LPCVOID data) noexcept override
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

bool CompileDxbc(const std::string& file, const char* entryPoint, const char* target,
                 const std::vector<ShaderDefine>& defines, Microsoft::WRL::ComPtr<ID3DBlob>& outBlob,
                 std::vector<std::filesystem::path>* outSources)
{
    const auto sourcePath = EnginePath(file);

    std::vector<D3D_SHADER_MACRO> macros;
    for (auto& d : defines)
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
        SE_LOG_ERROR("ShaderLibrary %s [%s@%s]: %s", target, file.c_str(), entryPoint,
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

} // namespace SE
