#pragma once
#include <DirectXMath.h>
#include <array>
#include <memory>
#include <vector>
#include "Sector4.h"
#include "AI/RacingLine.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Renderer/ForwardPipeline.h"
#include "Engine/Renderer/Mesh.h"

namespace SE {
class PhysicsWorld;
}

namespace Sector4 {

class TrackPath;

// Driving line assist: chevrons painted on the ground along a racing line ahead
// of the car. Each compares the car's speed now with the highest it could have
// there and still make what follows: green with speed to spare, yellow at the
// limit, red over it, blending as the car speeds up and slows down. Drawn as
// lit, alpha-blended meshes just above the ground with a glow so they stay
// readable at night.
class RacingLineAssist
{
public:
    bool Init(Rhi::Device& device, AssetManager& assets);

    // Lays out the chevrons of `line` (one every few metres) on the level's
    // colliders. Rebuilds only when the line set changes.
    void Build(const TrackPath& main, const std::shared_ptr<const RacingLineSet>& set, const PhysicsWorld& physics);
    bool IsBuiltFor(const RacingLineSet* set) const { return m_set.get() == set && !m_arrows.empty(); }
    void Clear();

    // Shows the chevrons ahead of a car at `s` (m along the main loop) moving at
    // `speed` m/s; Hide shows none. Upload before the frame's forward pass.
    void Show(float s, float speed) { m_visible = true; m_carS = s; m_carSpeed = speed; }
    void Hide() { m_visible = false; }
    void Upload(Rhi::Device& device);
    void Submit(ForwardPipeline& pipeline) const;

    // Colour of a chevron: 0 green, 0.5 yellow (at the limit), 1 red.
    static float Urgency(float carSpeed, float ceiling);

private:
    struct Arrow
    {
        float s = 0.0f;
        float ceiling = 0.0f;           // m/s
        DirectX::XMFLOAT3 centre = {};  // on the ground
        DirectX::XMFLOAT3 forward = {}; // along the line, in the ground plane
        DirectX::XMFLOAT3 side = {};    // to the right, in the ground plane
        DirectX::XMFLOAT3 normal = {};  // ground normal
    };
    static constexpr int k_shades = 9; // green .. yellow .. red
    struct Layer
    {
        Mesh mesh;
        std::vector<ForwardPipeline::SubMat> materials;
        std::vector<MeshVertexPos> positions;
        std::vector<MeshVertexAttrs> attrs;
        uint32_t quads = 0;
    };

    void AppendArrow(Layer& layer, const Arrow& arrow, float alpha);

    std::array<Layer, k_shades> m_layers; // by urgency
    std::vector<Arrow> m_arrows;          // by s
    std::shared_ptr<const RacingLineSet> m_set; // what m_arrows were built from
    bool m_ready = false;
    bool m_visible = false;
    float m_carS = 0.0f;
    float m_carSpeed = 0.0f;
    float m_lapLength = 0.0f; // of the main loop the arrows were built on
};

} // namespace Sector4
