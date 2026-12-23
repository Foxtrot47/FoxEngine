#pragma once
#include <d3dcompiler.h>
#include <filesystem>
#include <string>
#include <vector>
#include <wrl/client.h>
#include "Engine/Renderer/ShaderTypes.h"

namespace SE {

// Compiles an HLSL file (engine-relative) with FXC. Errors are logged. `outSources`
// receives the file and everything it includes, for hot reload.
bool CompileDxbc(const std::string& file, const char* entryPoint, const char* target,
                 const std::vector<ShaderDefine>& defines, Microsoft::WRL::ComPtr<ID3DBlob>& outBlob,
                 std::vector<std::filesystem::path>* outSources = nullptr);

} // namespace SE
