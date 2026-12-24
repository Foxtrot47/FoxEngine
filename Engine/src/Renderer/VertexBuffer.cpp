#include "Engine/Renderer/VertexBuffer.h"

namespace SE {

bool VertexBuffer::Create(Rhi::Device& device, const void* data, uint32_t byteSize, uint32_t stride)
{
    m_stride = stride;
    m_buffer = device.CreateBuffer({ byteSize, 0, Rhi::Usage::Vertex, "vertices" }, data);
    return m_buffer != nullptr;
}

} // namespace SE
