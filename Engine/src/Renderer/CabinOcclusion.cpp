#include "Engine/Renderer/CabinOcclusion.h"

#include <filesystem>
#include <DirectXTex.h>

using namespace DirectX;

namespace SE {

bool CabinOcclusion::Init(ID3D11Device* device)
{
    return m_cb.Create(device);
}

void CabinOcclusion::Load(ID3D11Device* device, const Desc& desc)
{
    m_desc = desc;
    m_volume.Reset();
    ScratchImage image;
    TexMetadata meta = {};
    if (FAILED(LoadFromDDSFile(std::filesystem::path(desc.volume).wstring().c_str(), DDS_FLAGS_NONE, &meta, image)) ||
        !meta.IsVolumemap() ||
        FAILED(CreateShaderResourceView(device, image.GetImages(), image.GetImageCount(), meta, &m_volume)))
        SE_LOG_ERROR("%s is not a volume DDS", desc.volume.c_str());
}

void CabinOcclusion::Bind(ID3D11DeviceContext* ctx, FXMMATRIX vehicleWorld)
{
    if (!m_volume)
        return Unbind(ctx);
    CabinCBData data = {};
    XMStoreFloat4x4(&data.worldToCabin,
        XMMatrixInverse(nullptr, vehicleWorld) *
        XMMatrixTranslation(-m_desc.center.x, -m_desc.center.y, -m_desc.center.z) *
        XMMatrixScaling(1.0f / m_desc.size.x, 1.0f / m_desc.size.y, 1.0f / m_desc.size.z) *
        XMMatrixTranslation(0.5f, 0.5f, 0.5f));
    data.range = m_desc.range;
    m_cb.Update(ctx, data);
    m_cb.BindPS(ctx, 10);
    ctx->PSSetShaderResources(33, 1, m_volume.GetAddressOf());
}

void CabinOcclusion::Unbind(ID3D11DeviceContext* ctx)
{
    m_cb.Update(ctx, {});
    m_cb.BindPS(ctx, 10);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(33, 1, &none);
}

} // namespace SE
