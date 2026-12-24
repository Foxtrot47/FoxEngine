#include "Engine/Renderer/VertexBuffer.h"

namespace SE {

bool VertexBuffer::Create(Rhi::Device& device, const void* data, uint32_t byteSize, uint32_t stride)
{
    m_stride = stride;
    m_buffer = device.CreateBuffer({ byteSize, 0, Rhi::Usage::Vertex | Rhi::Usage::CopyDest, "vertices" }, data);
    return m_buffer != nullptr;
}

void VertexBuffer::Update(Rhi::Device& device, uint32_t byteOffset, const void* data, uint32_t byteSize)
{
    if (!m_buffer || byteSize == 0)
        return;
    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const Rhi::Barrier write = { nullptr, m_buffer.get(), State::VertexIndex, State::CopyDest };
    const Rhi::Barrier read  = { nullptr, m_buffer.get(), State::CopyDest, State::VertexIndex };
    commands.Barriers(&write, 1);
    commands.CopyBuffer(*m_buffer, byteOffset, device.Upload(data, byteSize, Rhi::Usage::CopySource));
    commands.Barriers(&read, 1);
}

} // namespace SE
