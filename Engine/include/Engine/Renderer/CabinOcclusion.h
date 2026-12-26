#pragma once
#include <d3d11.h>
#include <DirectXMath.h>
#include <string>
#include <wrl/client.h>
#include "Engine/Renderer/ConstantBuffer.h"

namespace SE {

// Distance field of a vehicle's cabin shell with its windows open. Basic.hlsl marches
// it for materials flagged `cabin`, so the interior reflects the sky only through the
// windows (CabinCB b10, t33).
class CabinOcclusion
{
public:
    // "visual"/"cockpit"/"occlusion" of a vehicle definition.
    struct Desc
    {
        std::string       volume;             // R8 volume DDS: distance / range
        DirectX::XMFLOAT3 center = {}, size = {}; // m, vehicle space
        float             range  = 1.0f;      // m at the texel value 1
    };

    bool Init(ID3D11Device* device);
    // A volume that fails to load is logged; Bind then acts as Unbind.
    void Load(ID3D11Device* device, const Desc& desc);
    void Bind(ID3D11DeviceContext* ctx, DirectX::FXMMATRIX vehicleWorld);
    // Leaves every cabin material open to the sky.
    void Unbind(ID3D11DeviceContext* ctx);

private:
    // Mirrors Basic.hlsl CabinCB (b10).
    struct CabinCBData
    {
        DirectX::XMFLOAT4X4 worldToCabin;
        float               range;
        float               pad[3];
    };
    static_assert(sizeof(CabinCBData) == 80, "CabinCBData must match Basic.hlsl CabinCB");

    Desc                                             m_desc;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_volume;
    ConstantBuffer<CabinCBData>                      m_cb;
};

} // namespace SE
