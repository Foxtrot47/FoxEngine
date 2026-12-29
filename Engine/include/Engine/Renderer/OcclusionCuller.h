#pragma once
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <vector>
#include "Engine/Physics/AABB.h"
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/ShaderLibrary.h"

namespace SE {

// Nearest and farthest view depth of a past frame per block of pixels, with a mip
// chain, and the camera that saw it. Answers whether a box was behind everything.
class OcclusionGrid
{
public:
    static constexpr uint32_t k_blockSize = 8; // pixels per texel, as in DepthMinMax.hlsl

    struct Range { float nearest, farthest; }; // view depth, metres

    struct View
    {
        DirectX::XMFLOAT4X4 view;
        DirectX::XMFLOAT4X4 proj; // perspective, without jitter
        DirectX::XMFLOAT3   eye;
        uint32_t            width = 0, height = 0; // pixels
    };

    static uint32_t BlockCount(uint32_t pixels) { return (pixels + k_blockSize - 1) / k_blockSize; }

    // `rows` holds BlockCount(height) rows of BlockCount(width) ranges, rowPitch bytes apart.
    void Build(const View& view, const void* rows, uint32_t rowPitch);
    void Clear() { m_mips.clear(); }

    // The camera this frame's IsOccluded calls are for.
    void SetCurrentCamera(DirectX::FXMMATRIX view, const DirectX::XMFLOAT3& eye);

    // True when the box was hidden in the captured frame and the camera's movement since
    // cannot have brought it out from behind the surfaces that covered it.
    bool IsOccluded(const AABB& world) const;

private:
    struct Mip
    {
        int width, height;
        std::vector<Range> texels;
    };

    Range RangeOver(float minX, float minY, float maxX, float maxY) const; // pixels

    std::vector<Mip> m_mips;
    View             m_view;
    float            m_moved      = 0.0f;  // metres between the captured and the current eye
    bool             m_sameView   = false; // nothing has entered the screen since the capture
    bool             m_usable     = false;
};

// Skips meshes hidden behind others in the main view. Each frame's depth is reduced on
// the GPU, read back without stalling (one to three frames later) and tested on the CPU,
// so a hidden submesh costs no draw call.
class OcclusionCuller
{
public:
    bool Init(ID3D11Device* device, ShaderLibrary& shaders);

    // Forgets every captured frame (new level).
    void Reset();

    // Takes the newest depth the GPU has finished. Call before the forward pass.
    void BeginFrame(ID3D11DeviceContext* ctx, DirectX::FXMMATRIX view, const DirectX::XMFLOAT3& eye);

    // Queues this frame's depth for later frames. The depth must not be bound as a target.
    void Capture(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depthSRV,
                 const OcclusionGrid::View& view);

    bool IsOccluded(const AABB& world) const { return m_grid.IsOccluded(world); }

    bool enabled = true;

private:
    static constexpr size_t k_slots = 4;

    struct Slot
    {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        OcclusionGrid::View view;
        uint64_t            frame = 0; // 0 = free
    };

    struct CBData
    {
        float    depthScale, depthBias;
        uint32_t width, height;
    };

    bool CreateTargets(ID3D11DeviceContext* ctx, uint32_t blocksX, uint32_t blocksY);

    const ComputeShader*                              m_shader = nullptr;
    ConstantBuffer<CBData>                            m_cb;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>           m_reduced;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_reducedUAV;
    std::array<Slot, k_slots>                         m_slots;
    uint32_t                                          m_blocksX = 0;
    uint32_t                                          m_blocksY = 0;
    uint64_t                                          m_frame   = 0;
    OcclusionGrid                                     m_grid;
};

} // namespace SE
