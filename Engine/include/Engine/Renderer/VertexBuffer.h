#pragma once
#include <cstdint>
#include "Engine/RHI/Rhi.h"

namespace SE {

class VertexBuffer
{
public:
    // byteSize: total size, stride: size of one vertex, both in bytes. Without data the
    // contents come from Update.
    bool Create(Rhi::Device& device, const void* data, uint32_t byteSize, uint32_t stride);
    // Replaces byteSize bytes from byteOffset on; outside render passes.
    void Update(Rhi::Device& device, uint32_t byteOffset, const void* data, uint32_t byteSize);

    Rhi::BufferSlice Slice() const { return { m_buffer.get(), 0, m_buffer ? m_buffer->Desc().size : 0 }; }
    uint32_t GetStride() const { return m_stride; }

private:
    Rhi::BufferPtr m_buffer;
    uint32_t       m_stride = 0;
};

} // namespace SE
