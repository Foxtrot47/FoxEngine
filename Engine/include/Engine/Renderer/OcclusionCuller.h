#pragma once
#include <DirectXMath.h>
#include <array>
#include <cstdint>
#include <vector>
#include "Engine/Physics/AABB.h"
#include "Engine/RHI/Rhi.h"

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
    // Blocks that show something in one of the `moving` boxes hide nothing: it may be gone.
    void Build(const View& view, const void* rows, uint32_t rowPitch, const std::vector<AABB>& moving = {});
    void Clear() { m_mips.clear(); }

    // The camera this frame's IsOccluded calls are for; proj without jitter.
    void SetCurrentCamera(DirectX::FXMMATRIX view, DirectX::CXMMATRIX proj, const DirectX::XMFLOAT3& eye);

    // True when the box was hidden in the captured frame and the camera's movement since
    // cannot have brought it out from behind the surfaces that covered it.
    bool IsOccluded(const AABB& world) const;

private:
    struct Mip
    {
        int width, height;
        std::vector<Range> texels;
    };

    // A box as the captured camera sees it: view depths, and pixels unless it reaches the camera.
    struct Footprint
    {
        float nearest, farthest;
        float minX, minY, maxX, maxY;
    };

    Footprint Project(const AABB& world) const;
    void      Uncover(const AABB& moving);
    Range     RangeOver(float minX, float minY, float maxX, float maxY) const; // pixels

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
    bool Init(Rhi::Device& device);

    // Forgets every captured frame (new level).
    void Reset();

    // Takes the newest depth the GPU has finished. Call before the forward pass.
    void BeginFrame(DirectX::FXMMATRIX view, DirectX::CXMMATRIX proj, const DirectX::XMFLOAT3& eye);

    // Queues this frame's depth, in State::ShaderRead, for later frames; outside render passes.
    // `moving` bounds what was drawn and does not stand still.
    void Capture(Rhi::Device& device, const Rhi::TexturePtr& depth, const OcclusionGrid::View& view,
                 const std::vector<AABB>& moving);

    bool IsOccluded(const AABB& world) const { return m_grid.IsOccluded(world); }

    bool enabled = true;

private:
    static constexpr size_t k_slots = 4;

    struct Slot
    {
        Rhi::ReadbackPtr    readback; // null = free
        OcclusionGrid::View view;
        std::vector<AABB>   moving;
        uint64_t            frame = 0;
    };

    struct CBData
    {
        float    depthScale, depthBias;
        uint32_t width, height;
    };

    Rhi::PipelinePtr          m_reduce;
    Rhi::TexturePtr           m_reduced; // R32F, two texels per block
    std::array<Slot, k_slots> m_slots;
    uint64_t                  m_frame = 0;
    OcclusionGrid             m_grid;
};

} // namespace SE
