#pragma once
#include <DirectXMath.h>
#include <string>
#include "Engine/RHI/Rhi.h"

namespace SE {

// Distance field of a vehicle's cabin shell with its windows open. Cabin.hlsli marches
// it for materials flagged `cabin`, so the interior reflects the sky only through the
// windows (CabinCB b11, t20).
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

    // A volume that fails to load is logged and leaves every cabin material open to the sky.
    void Load(Rhi::Device& device, const Desc& desc);
    // For the following Bind calls.
    void SetVehicle(DirectX::FXMMATRIX vehicleWorld);
    void ClearVehicle() { m_active = false; }
    // Without a vehicle every cabin material is open to the sky.
    void Bind(Rhi::Device& device, Rhi::Bindings& bindings) const;

private:
    // Mirrors Cabin.hlsli CabinCB (b11).
    struct CabinCBData
    {
        DirectX::XMFLOAT4X4 worldToCabin;
        float               range;
        float               pad[3];
    };
    static_assert(sizeof(CabinCBData) == 80, "CabinCBData must match Cabin.hlsli CabinCB");

    Desc            m_desc;
    Rhi::TexturePtr m_volume; // a layer per depth slice
    CabinCBData     m_constants = {};
    bool            m_active = false;
};

} // namespace SE
