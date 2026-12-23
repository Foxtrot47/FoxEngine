#include "Engine/Renderer/VertexBuffer.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/Logger.h"
#include <cstring>

namespace SE {

bool VertexBuffer::Create(Rhi::Device& device, const void* data,
                           uint32_t byteSize, uint32_t stride)
{
    m_stride = stride;

    D3D11_BUFFER_DESC bd = {};
    bd.Usage             = D3D11_USAGE_IMMUTABLE;
    bd.ByteWidth         = byteSize;
    bd.BindFlags         = D3D11_BIND_VERTEX_BUFFER;

    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem = data;

    HRESULT hr = D3D11(device)->CreateBuffer(&bd, &init, &m_buffer);
    if (FAILED(hr))
    {
        SE_LOG_ERROR("VertexBuffer::Create failed: 0x%08X", hr);
        return false;
    }
    return true;
}

bool VertexBuffer::CreateDynamic(Rhi::Device& device, uint32_t byteSize, uint32_t stride)
{
    m_stride = stride;

    D3D11_BUFFER_DESC bd = {};
    bd.Usage             = D3D11_USAGE_DYNAMIC;
    bd.ByteWidth         = byteSize;
    bd.BindFlags         = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags    = D3D11_CPU_ACCESS_WRITE;

    HRESULT hr = D3D11(device)->CreateBuffer(&bd, nullptr, &m_buffer);
    if (FAILED(hr))
    {
        SE_LOG_ERROR("VertexBuffer::CreateDynamic failed: 0x%08X", hr);
        return false;
    }
    return true;
}

void VertexBuffer::Update(ID3D11DeviceContext* ctx, const void* data, uint32_t byteSize)
{
    if (!m_buffer || byteSize == 0)
        return;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(ctx->Map(m_buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        std::memcpy(mapped.pData, data, byteSize);
        ctx->Unmap(m_buffer.Get(), 0);
    }
}

void VertexBuffer::Bind(ID3D11DeviceContext* ctx, uint32_t slot) const
{
    UINT offset = 0;
    ctx->IASetVertexBuffers(slot, 1, m_buffer.GetAddressOf(), &m_stride, &offset);
}

} // namespace SE
