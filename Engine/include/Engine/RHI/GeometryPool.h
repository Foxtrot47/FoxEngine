#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <vector>
#include "Engine/RHI/Rhi.h"

namespace SE::Rhi {

// Hands out ranges of [0, size), lowest first.
class RangeAllocator
{
public:
    static constexpr uint32_t k_none = ~0u;
    explicit RangeAllocator(uint32_t size) : m_size(size) { m_free[0] = size; }
    uint32_t Allocate(uint32_t count); // k_none when no gap is large enough
    void     Free(uint32_t first, uint32_t count);
    bool     IsEmpty() const { return m_free.size() == 1 && m_free.begin()->second == m_size; }

private:
    uint32_t m_size;
    std::map<uint32_t, uint32_t> m_free; // first -> count; never two that touch
};

// Large vertex and index buffers that many meshes share, so that one call can draw them all.
struct GeometryChunk
{
    GeometryChunk(uint32_t vertexCount, uint32_t indexCount) : vertices(vertexCount), indexRange(indexCount) {}
    // Stream 0, stream 1 unless positionOnly, and the index buffer.
    void Bind(CommandList& commands, bool positionOnly) const;

    BufferPtr      positions;  // k_positionStride bytes per vertex
    BufferPtr      attributes; // k_attributeStride bytes per vertex
    BufferPtr      indices;    // 32-bit
    RangeAllocator vertices, indexRange;
};

// The vertices and indices of one mesh part. Its place is reused once the GPU is done with it.
class Geometry
{
public:
    ~Geometry();
    Geometry(const Geometry&) = delete;
    Geometry& operator=(const Geometry&) = delete;

    const GeometryChunk* Chunk() const { return m_chunk.get(); }
    uint32_t IndexCount() const { return m_indexCount; }
    BufferSlice Attributes() const;
    RayTriangles Triangles(bool opaque) const;
    DrawArguments Arguments(uint32_t indexCount, uint32_t instanceCount = 1, uint32_t firstInstance = 0) const
    {
        return { indexCount, instanceCount, m_firstIndex, static_cast<int32_t>(m_firstVertex), firstInstance };
    }
    void Draw(CommandList& commands, uint32_t indexCount, uint32_t instanceCount, uint32_t firstInstance, bool positionOnly) const;
    // Replaces `count` vertices from `first` on; outside render passes.
    void Update(Device& device, uint32_t first, const void* positions, const void* attributes, uint32_t count) const;

private:
    friend class GeometryPool;
    Geometry() = default;
    std::shared_ptr<GeometryChunk> m_chunk;
    std::weak_ptr<Device*>         m_device; // expires with the device
    uint32_t m_firstVertex = 0, m_vertexCount = 0, m_firstIndex = 0, m_indexCount = 0;
};
using GeometryPtr = std::shared_ptr<Geometry>;

// Owned by the device, see Device::Geometries.
class GeometryPool
{
public:
    static constexpr uint32_t k_positionStride  = 12;
    static constexpr uint32_t k_attributeStride = 64;

    explicit GeometryPool(Device& device) : m_device(std::make_shared<Device*>(&device)) {}
    // Without vertex data (null) the contents come from Geometry::Update. Index values start at 0.
    GeometryPtr Create(const void* positions, const void* attributes, uint32_t vertexCount, const uint32_t* indices,
                       uint32_t indexCount);

private:
    std::shared_ptr<Device*>                    m_device;
    std::vector<std::shared_ptr<GeometryChunk>> m_chunks;
};

} // namespace SE::Rhi
