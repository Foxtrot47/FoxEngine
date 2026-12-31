#include "Engine/Renderer/CabinOcclusion.h"

#include <filesystem>
#include <vector>
#include <DirectXTex.h>
#include "Engine/Core/Logger.h"

using namespace DirectX;

namespace SE {

void CabinOcclusion::Load(Rhi::Device& device, const Desc& desc)
{
    m_desc = desc;
    m_volume.reset();
    ScratchImage image;
    TexMetadata meta = {};
    if (FAILED(LoadFromDDSFile(std::filesystem::path(desc.volume).wstring().c_str(), DDS_FLAGS_NONE, &meta, image)) ||
        !meta.IsVolumemap() || meta.format != DXGI_FORMAT_R8_UNORM)
    {
        SE_LOG_ERROR("%s is not an R8 volume DDS", desc.volume.c_str());
        return;
    }
    Rhi::TextureDesc texture;
    texture.width  = static_cast<uint32_t>(meta.width);
    texture.height = static_cast<uint32_t>(meta.height);
    texture.layers = static_cast<uint32_t>(meta.depth);
    texture.format = Rhi::Format::R8_UNorm;
    texture.name   = "cabin distance";
    std::vector<Rhi::TextureData> slices;
    for (size_t z = 0; z < meta.depth; ++z)
    {
        const Image& slice = *image.GetImage(0, 0, z);
        slices.push_back({ slice.pixels, static_cast<uint32_t>(slice.rowPitch), static_cast<uint32_t>(slice.slicePitch) });
    }
    m_volume = device.CreateTexture(texture, slices);
}

void CabinOcclusion::SetVehicle(FXMMATRIX vehicleWorld)
{
    m_active = m_volume != nullptr;
    XMStoreFloat4x4(&m_constants.worldToCabin,
        XMMatrixInverse(nullptr, vehicleWorld) *
        XMMatrixTranslation(-m_desc.center.x, -m_desc.center.y, -m_desc.center.z) *
        XMMatrixScaling(1.0f / m_desc.size.x, 1.0f / m_desc.size.y, 1.0f / m_desc.size.z) *
        XMMatrixTranslation(0.5f, 0.5f, 0.5f));
    m_constants.range = m_desc.range;
}

void CabinOcclusion::Bind(Rhi::Device& device, Rhi::Bindings& bindings) const
{
    if (!m_active)
        return; // the slots read as zero: every point lies outside the volume
    Rhi::TextureView view(m_volume);
    view.type       = Rhi::ViewType::Texture2DArray;
    view.layerCount = Rhi::k_all;
    bindings.Constants(11, device.Constants(m_constants)).Texture(20, view);
}

} // namespace SE
