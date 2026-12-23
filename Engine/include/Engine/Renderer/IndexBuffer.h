#pragma once
#include <d3d11.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"

namespace SE {

// 32-bit indices.
class IndexBuffer
{
public:
    bool Create(Rhi::Device& device, const uint32_t* indices, uint32_t count);

    Rhi::BufferSlice Slice() const { return { m_buffer.get(), 0, m_buffer ? m_buffer->Desc().size : 0 }; }
    uint32_t GetCount() const { return m_count; }

    // For passes not yet on the RHI.
    void Bind(ID3D11DeviceContext* ctx) const;

private:
    Rhi::BufferPtr m_buffer;
    uint32_t       m_count = 0;
};

} // namespace SE
