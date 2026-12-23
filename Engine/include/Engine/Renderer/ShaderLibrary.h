#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Renderer/ShaderTypes.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <unordered_map>

namespace SE {

// Cached shaders keep their address for the library's lifetime; hot reload swaps
// the D3D objects inside, so hold the pointer and read vs/ps/cs at bind time
// (never copy them out).
struct ShaderPermutation
{
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader>  ps;
    Microsoft::WRL::ComPtr<ID3DBlob>           vsBlob;
};

struct ComputeShader
{
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs;
    ID3D11ComputeShader* Get() const { return cs.Get(); }
};

class ShaderLibrary
{
public:
    void Init(Rhi::Device& device);

    // Compile and cache a VS+PS permutation keyed by (file + defines).
    // Relative files resolve from the engine root, not the project cwd.
    // Returns nullptr on compilation failure.
    const ShaderPermutation* Get(const std::string& hlslFile,
                                  const std::vector<ShaderDefine>& defines = {});

    // Compile and cache a compute shader. Returns nullptr on failure.
    const ComputeShader* GetCS(const std::string& hlslFile,
                               const char* entryPoint = "CS_Main",
                               const std::vector<ShaderDefine>& defines = {});

    // Hot reload: call once per frame. Twice a second it checks the source and
    // every #include of each cached shader, and recompiles those that changed in
    // place. A failed compile logs the error and keeps the previous shader. A
    // vertex shader whose input signature changes needs a restart (input layouts
    // are built once from the original blob).
    void PollHotReload(float deltaTime);
    bool hotReload = true;

private:
    struct Entry
    {
        std::string              file;
        std::vector<ShaderDefine> defines;
        std::string               entryPoint; // compute only
        std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> sources;
    };

    std::string MakeKey(const std::string& file,
                        const std::vector<ShaderDefine>& defines) const;
    bool Compile(const Entry& entry, const char* entryPoint, const char* target,
                 Microsoft::WRL::ComPtr<ID3DBlob>& outBlob,
                 std::vector<std::filesystem::path>* outSources) const;
    static void StampSources(Entry& entry, const std::vector<std::filesystem::path>& files);
    static bool SourcesChanged(const Entry& entry);
    bool ReloadPermutation(Entry& entry, ShaderPermutation& perm);
    bool ReloadCompute(Entry& entry, ComputeShader& cs);

    ID3D11Device* m_device = nullptr;
    // unique_ptr keeps returned addresses stable.
    std::unordered_map<std::string, std::pair<Entry, std::unique_ptr<ShaderPermutation>>> m_cache;
    std::unordered_map<std::string, std::pair<Entry, std::unique_ptr<ComputeShader>>>     m_csCache;
    float m_pollTimer = 0.0f;
};

} // namespace SE
