#pragma once
#include <d3d11.h>
#include <cstddef>
#include "Engine/Renderer/Mesh.h"

namespace SE {

static_assert(offsetof(MeshVertexAttrs, color) == 60, "MeshVertexAttrs::color offset must match k_meshInputLayout");

// Split-stream mesh input layout:
//   Slot 0 (12 B): POSITION only (also bound standalone by opaque shadow passes)
//   Slot 1 (64 B): NORMAL, TEXCOORD0..2, TANGENT, BINORMAL, COLOR0
inline constexpr D3D11_INPUT_ELEMENT_DESC k_meshInputLayout[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 1,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    1, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TANGENT",  0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "BINORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    1, 44, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    1, 52, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,  1, 60, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

} // namespace SE
