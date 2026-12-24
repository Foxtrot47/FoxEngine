#include "Engine/Renderer/IndexBuffer.h"

namespace SE {

bool IndexBuffer::Create(Rhi::Device& device, const uint32_t* indices, uint32_t count)
{
    m_count  = count;
    m_buffer = device.CreateBuffer({ sizeof(uint32_t) * static_cast<uint64_t>(count), 0, Rhi::Usage::Index, "indices" }, indices);
    return m_buffer != nullptr;
}

} // namespace SE
