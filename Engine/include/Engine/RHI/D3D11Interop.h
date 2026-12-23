#pragma once
#include <d3d11.h>
#include "Engine/RHI/Rhi.h"

namespace SE {

// The native device, for code not yet on the RHI. Every use is work left to do.
inline ID3D11Device* D3D11(Rhi::Device& device) { return static_cast<ID3D11Device*>(device.Native()); }

} // namespace SE
