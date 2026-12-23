#include "Engine/Renderer/Material.h"
#include "Engine/RHI/D3D11Interop.h"

namespace SE {

bool Material::Create(Rhi::Device& device)
{
    return m_cb.Create(device);
}

void Material::Bind(ID3D11DeviceContext* ctx)
{
    MaterialData d;
    d.albedoTint     = { albedoTint[0], albedoTint[1], albedoTint[2] };
    d.roughnessScale = roughnessScale;
    d.metallic       = metallic;
    d._pad           = {};
    m_cb.Update(ctx, d);
    m_cb.BindPS(ctx, 3);

    m_albedo.BindPS(ctx, 0);
    m_roughness.BindPS(ctx, 1);
    m_normal.BindPS(ctx, 2);
}

} // namespace SE
