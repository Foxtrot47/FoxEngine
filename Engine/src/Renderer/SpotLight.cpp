#include "Engine/Renderer/SpotLight.h"
#include "Engine/RHI/D3D11Interop.h"
#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace SE {

bool SpotLight::Init(Rhi::Device& device)
{
    return m_lightCB.Create(device);
}

void SpotLight::BindMany(ID3D11DeviceContext* ctx, const SpotLight* lights,
                         const int* shadowTileIndices, int count)
{
    SpotLightCBData data = {};
    const int n = (std::min)(count, k_maxSpotLights);
    for (int i = 0; i < n; ++i)
    {
        const SpotLight& src = lights[i];
        if (!src.enabled)
            continue;
        SpotLightEntryData& dst = data.lights[data.numSpotLights];
        dst.position   = src.position;
        dst.range      = src.range;
        dst.direction  = src.direction;
        dst.outerCos   = cosf(XMConvertToRadians(src.outerAngle));
        dst.color      = { src.color.x * src.intensity, src.color.y * src.intensity, src.color.z * src.intensity };
        dst.innerCos   = cosf(XMConvertToRadians(src.innerAngle));
        dst.shadowBias = src.shadowBias;
        dst.shadowTile = shadowTileIndices ? shadowTileIndices[i] : -1;
        ++data.numSpotLights;
    }
    m_lightCB.Update(ctx, data);
    m_lightCB.BindPS(ctx, 5);
}

} // namespace SE
