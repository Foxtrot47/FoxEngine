#pragma once
#include "Engine/RHI/Rhi.h"

namespace SE::Rhi {

std::unique_ptr<Device> CreateD3D11Device(const DeviceDesc& desc); // Windows only
std::unique_ptr<Device> CreateVulkanDevice(const DeviceDesc& desc);

} // namespace SE::Rhi
