#pragma once
#include <d3d11.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"

namespace SE {

class VertexBuffer
{
public:
    // byteSize: total size, stride: size of one vertex, both in bytes. Without data the
    // contents come from Update.
    bool Create(Rhi::Device& device, const void* data, uint32_t byteSize, uint32_t stride);
    // Replaces the first byteSize bytes; outside render passes.
    void Update(Rhi::Device& device, const void* data, uint32_t byteSize);

    Rhi::BufferSlice Slice() const { return { m_buffer.get(), 0, m_buffer ? m_buffer->Desc().size : 0 }; }
    uint32_t GetStride() const { return m_stride; }

    // For passes not yet on the RHI.
    void Bind(ID3D11DeviceContext* ctx, uint32_t slot = 0) const;

private:
    Rhi::BufferPtr m_buffer;
    uint32_t       m_stride = 0;
};

} // namespace SE
