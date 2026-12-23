#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <cstdint>
#include <memory>
#include <d3d11.h>
#include <imgui.h>
#include "EditorSelection.h"

namespace SE {
class SceneRuntime;
class ShaderLibrary;
}

namespace Editor {

// Viewport show flags (UE "Show" menu). Editor-only helpers; none of them is
// saved with the level. Mesh/actor collision wireframes stay on the scene's
// own SceneRuntime::showColliders, which picking also reads.
struct ShowFlags
{
    bool grid             = true;  // ground grid (perspective) / drafting grid (axis-aligned ortho)
    bool icons            = true;  // billboard icons: lights, sun, emitters, probes, empties, mesh-less actors
    bool selectionOutline = true;  // outline around selected meshes, actors and shapes
    bool lightRadius      = true;  // point light attenuation sphere (selected lights)
    bool lightCones       = true;  // spot light inner/outer cones (selected lights), sun direction
    bool reflectionProbes = true;  // probe influence and blend boxes
    bool particleShapes   = true;  // emitter spawn volume and velocity range (selected emitters)
    bool actorComponents  = true;  // actor box/sphere/light/emitter parts (selected actors)
    bool empties          = true;  // empty-entity axis tripods
    bool characterSpawn   = true;  // physics.characterSpawn marker
    bool physicsFloor     = false; // the level's physics floor box
    bool bounds           = false; // world AABBs of every mesh and actor
    bool pivot            = true;  // pivot cross at the primary selection
};

// World-space editor primitives (lines, wire shapes, grid, selection
// outline) rendered into the final viewport image after post-processing:
// no TAA smear, bloom or tone mapping. Lines are anti-aliased screen-space
// quads, depth-tested against the scene depth, with occluded parts drawn
// faded (UE hidden-line style).
class ViewportRenderer
{
public:
    ViewportRenderer();
    ~ViewportRenderer();
    ViewportRenderer(const ViewportRenderer&) = delete;
    ViewportRenderer& operator=(const ViewportRenderer&) = delete;

    // False when the shaders or GPU resources could not be created (logged);
    // Render is then a no-op.
    bool Init(SE::Rhi::Device& device, SE::ShaderLibrary& shaders);

    // Call after SceneRuntime::PostProcess, with rtv the viewport image
    // (Renderer::k_displayFormat) of width x height. Uses the scene camera's
    // unjittered matrices, so helpers match ImGuizmo and the icon overlay.
    void Render(ID3D11DeviceContext* ctx, SE::SceneRuntime& scene, const SelectionSet& selection,
                const ShowFlags& show, ID3D11RenderTargetView* rtv,
                uint32_t width, uint32_t height);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Result of the icon overlay: the entity whose icon is under the mouse.
struct ViewportIconHit
{
    Selection hovered; // None when no icon is under the mouse
};

// Draws the billboard icons (show.icons) into the current window's draw list,
// projected through the scene camera onto the viewport image rect, with the
// selected entities highlighted. Picking stays with the caller: it selects
// hit.hovered on click (applying Ctrl/Shift) and skips scene picking.
ViewportIconHit DrawViewportIcons(SE::SceneRuntime& scene, const SelectionSet& selection,
                                  const ShowFlags& show, ImVec2 imageMin, ImVec2 imageMax);

} // namespace Editor
