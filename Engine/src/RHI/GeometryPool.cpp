#include "Engine/RHI/GeometryPool.h"
#include <algorithm>
#include <cassert>
#include <iterator>

namespace SE::Rhi {

namespace {
// About 48 MB per chunk; a larger mesh part gets a chunk of its own size.
constexpr uint32_t k_chunkVertices = 512 * 1024;
constexpr uint32_t k_chunkIndices  = 2 * 1024 * 1024;
} // namespace

uint32_t RangeAllocator::Allocate(uint32_t count)
{
    for (auto gap = m_free.begin(); gap != m_free.end(); ++gap)
    {
        const auto [first, size] = *gap;
        if (size < count)
            continue;
        m_free.erase(gap);
        if (size > count)
            m_free[first + count] = size - count;
        return first;
    }
    return k_none;
}

void RangeAllocator::Free(uint32_t first, uint32_t count)
{
    auto next = m_free.lower_bound(first);
    if (next != m_free.end() && next->first == first + count)
    {
        count += next->second;
        next = m_free.erase(next);
    }
    if (next != m_free.begin())
        if (const auto previous = std::prev(next); previous->first + previous->second == first)
        {
            previous->second += count;
            return;
        }
    m_free[first] = count;
}

void GeometryChunk::Bind(CommandList& commands, bool positionOnly) const
{
    commands.SetVertexBuffer(0, { positions.get(), 0, positions->Desc().size });
    if (!positionOnly)
        commands.SetVertexBuffer(1, { attributes.get(), 0, attributes->Desc().size });
    commands.SetIndexBuffer({ indices.get(), 0, indices->Desc().size }, Format::R32_UInt);
}

Geometry::~Geometry()
{
    const std::shared_ptr<Device*> device = m_device.lock();
    if (!device)
        return;
    (*device)->WhenGpuIsDone([chunk = std::weak_ptr<GeometryChunk>(m_chunk), firstVertex = m_firstVertex,
                              vertexCount = m_vertexCount, firstIndex = m_firstIndex, indexCount = m_indexCount] {
        if (const std::shared_ptr<GeometryChunk> c = chunk.lock())
        {
            c->vertices.Free(firstVertex, vertexCount);
            c->indexRange.Free(firstIndex, indexCount);
        }
    });
}

BufferSlice Geometry::Attributes() const
{
    return { m_chunk->attributes.get(), uint64_t(m_firstVertex) * GeometryPool::k_attributeStride,
             uint64_t(m_vertexCount) * GeometryPool::k_attributeStride };
}

RayTriangles Geometry::Triangles(bool opaque) const
{
    RayTriangles triangles;
    triangles.positions = { m_chunk->positions.get(), uint64_t(m_firstVertex) * GeometryPool::k_positionStride,
                            uint64_t(m_vertexCount) * GeometryPool::k_positionStride };
    triangles.stride = GeometryPool::k_positionStride;
    triangles.indices = { m_chunk->indices.get(), uint64_t(m_firstIndex) * sizeof(uint32_t),
                          uint64_t(m_indexCount) * sizeof(uint32_t) };
    triangles.opaque = opaque;
    return triangles;
}

void Geometry::Draw(CommandList& commands, uint32_t indexCount, uint32_t instanceCount, uint32_t firstInstance,
                    bool positionOnly) const
{
    m_chunk->Bind(commands, positionOnly);
    commands.DrawIndexed(indexCount, instanceCount, m_firstIndex, static_cast<int32_t>(m_firstVertex), firstInstance);
}

void Geometry::Update(Device& device, uint32_t first, const void* positions, const void* attributes, uint32_t count) const
{
    assert(first + count <= m_vertexCount);
    if (count == 0)
        return;
    CommandList& commands = device.Commands();
    const auto copy = [&](Buffer& buffer, const void* data, uint32_t stride) {
        const BufferSlice staged = device.Upload(data, uint64_t(count) * stride, Usage::CopySource);
        if (!staged.buffer) // logged
            return;
        const Barrier write = { nullptr, &buffer, State::VertexIndex, State::CopyDest };
        const Barrier read  = { nullptr, &buffer, State::CopyDest, State::VertexIndex };
        commands.Barriers(&write, 1);
        commands.CopyBuffer(buffer, uint64_t(m_firstVertex + first) * stride, staged);
        commands.Barriers(&read, 1);
    };
    copy(*m_chunk->positions, positions, GeometryPool::k_positionStride);
    copy(*m_chunk->attributes, attributes, GeometryPool::k_attributeStride);
}

GeometryPtr GeometryPool::Create(const void* positions, const void* attributes, uint32_t vertexCount,
                                 const uint32_t* indices, uint32_t indexCount)
{
    if (vertexCount == 0 || indexCount == 0 || !indices)
        return nullptr;
    // Memory of an unloaded level goes when the next mesh arrives.
    m_chunks.erase(std::remove_if(m_chunks.begin(), m_chunks.end(), [](const std::shared_ptr<GeometryChunk>& chunk) {
                       return chunk->vertices.IsEmpty() && chunk->indexRange.IsEmpty();
                   }), m_chunks.end());

    Device& device = **m_device;
    GeometryPtr geometry(new Geometry);
    const auto place = [&](const std::shared_ptr<GeometryChunk>& chunk) {
        const uint32_t firstVertex = chunk->vertices.Allocate(vertexCount);
        if (firstVertex == RangeAllocator::k_none)
            return false;
        const uint32_t firstIndex = chunk->indexRange.Allocate(indexCount);
        if (firstIndex == RangeAllocator::k_none)
        {
            chunk->vertices.Free(firstVertex, vertexCount);
            return false;
        }
        geometry->m_chunk       = chunk;
        geometry->m_firstVertex = firstVertex;
        geometry->m_vertexCount = vertexCount;
        geometry->m_firstIndex  = firstIndex;
        geometry->m_indexCount  = indexCount;
        return true;
    };
    if (!std::any_of(m_chunks.begin(), m_chunks.end(), place))
    {
        const uint32_t vertices = (std::max)(vertexCount, k_chunkVertices), count = (std::max)(indexCount, k_chunkIndices);
        auto chunk = std::make_shared<GeometryChunk>(vertices, count);
        chunk->positions  = device.CreateBuffer({ uint64_t(vertices) * k_positionStride, 0, Usage::Vertex | Usage::CopyDest | Usage::RayTracing, "positions" });
        chunk->attributes = device.CreateBuffer({ uint64_t(vertices) * k_attributeStride, 0, Usage::Vertex | Usage::CopyDest | Usage::RayTracing, "attributes" });
        chunk->indices    = device.CreateBuffer({ uint64_t(count) * sizeof(uint32_t), 0, Usage::Index | Usage::CopyDest | Usage::RayTracing, "indices" });
        if (!chunk->positions || !chunk->attributes || !chunk->indices)
            return nullptr;
        m_chunks.push_back(chunk);
        place(chunk);
    }
    geometry->m_device = m_device;

    const GeometryChunk& chunk = *geometry->m_chunk;
    const auto fill = [&](Buffer& buffer, uint32_t first, const void* data, uint32_t count, uint32_t stride) {
        return !data || device.FillBuffer(buffer, uint64_t(first) * stride, data, uint64_t(count) * stride);
    };
    if (!fill(*chunk.positions, geometry->m_firstVertex, positions, vertexCount, k_positionStride) ||
        !fill(*chunk.attributes, geometry->m_firstVertex, attributes, vertexCount, k_attributeStride) ||
        !fill(*chunk.indices, geometry->m_firstIndex, indices, indexCount, sizeof(uint32_t)))
        return nullptr;
    return geometry;
}

} // namespace SE::Rhi
