#pragma once
#include <DirectXMath.h>
#include <vector>
#include <algorithm>
#include <cstdint>

namespace SE {

struct RenderItem
{
    DirectX::XMMATRIX  model;
    DirectX::XMMATRIX  prevModel;      // last frame's model matrix (motion vectors)
    uint32_t           meshIndex;     // index into an external mesh/material array
    uint32_t           subMeshIndex;
    float              sortDepth;     // camera-space Z for sorting
    bool               transparent;
    bool               decal;         // mesh decal: after opaque, before transparent
    int8_t             decalOrder;    // overlapping mesh decals: higher draws later
    uint64_t           decalMask;     // projected decals touching the item (DecalRenderer order)
    uint32_t           firstInstance; // visible placements of an instanced submesh, whose
    uint32_t           instanceCount; // matrices replace the two above; 0 = drawn once
};

class RenderQueue
{
public:
    void Clear() { m_items.clear(); }

    void Push(const RenderItem& item) { m_items.push_back(item); }

    // Sort: opaque front-to-back (lower depth first), then mesh decals by order and
    // back-to-front, then transparent back-to-front (higher depth first).
    void Sort()
    {
        std::sort(m_items.begin(), m_items.end(),
            [](const RenderItem& a, const RenderItem& b)
            {
                const int layerA = a.transparent ? 2 : (a.decal ? 1 : 0);
                const int layerB = b.transparent ? 2 : (b.decal ? 1 : 0);
                if (layerA != layerB)
                    return layerA < layerB;
                if (layerA == 1 && a.decalOrder != b.decalOrder)
                    return a.decalOrder < b.decalOrder;
                if (layerA != 0)
                    return a.sortDepth > b.sortDepth; // back-to-front
                return a.sortDepth < b.sortDepth;     // front-to-back
            });
    }

    const std::vector<RenderItem>& Items() const { return m_items; }
    size_t Size() const { return m_items.size(); }

private:
    std::vector<RenderItem> m_items;
};

} // namespace SE
