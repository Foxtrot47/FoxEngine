#include "Engine/Renderer/SpotLight.h"
#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace SE {

void SpotLight::BindMany(Rhi::Device& device, Rhi::Bindings& bindings, const SpotLight* lights,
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
    bindings.Constants(5, device.Constants(data));
}

} // namespace SE
