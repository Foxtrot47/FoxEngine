#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <cstdint>
#include <vector>
#include <wrl/client.h>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/RenderStateCache.h"
#include "Engine/Renderer/ShaderLibrary.h"

namespace SE {

// Most corners a mirror's glass outline can have.
constexpr uint32_t k_maxMirrorOutline = 32;

// A flat rectangular mirror in world space. `normal` faces the viewer, `up` lies
// in the plane and `right` = normal x up is the viewer's right. `aim` is the normal
// of the plane the reflection is computed on: the glass is a rectangle on `normal`'s
// plane, but a driver adjusts a mirror to look where they want, so the image is
// what that tilted plane would show (equal to `normal` for an unadjusted mirror).
struct MirrorFrame
{
    DirectX::XMFLOAT3 center;
    DirectX::XMFLOAT3 normal;
    DirectX::XMFLOAT3 aim;
    DirectX::XMFLOAT3 up;
    DirectX::XMFLOAT3 right;
    float             width  = 0.0f;
    float             height = 0.0f;
};

// Places a mirror authored in vehicle space (normal facing the driver, up is
// the vehicle's up made perpendicular to the normal) with the vehicle's world matrix.
// `aim` is in vehicle space too.
MirrorFrame MakeMirrorFrame(const DirectX::XMFLOAT3& position, const DirectX::XMFLOAT3& normal,
                            const DirectX::XMFLOAT3& aim, const DirectX::XMFLOAT2& size,
                            DirectX::FXMMATRIX world);

// The view that shows what `eye` sees in the mirror: the camera sits at the eye's
// reflection in the `aim` plane and looks through the glass rectangle (as the eye
// sees it through that plane), with the near plane on the aim plane so nothing
// between the reflected eye and the mirror is drawn. The image runs along -right
// (a mirror reverses left and right); MirrorUV maps a point of the glass back to it.
// False when `eye` is not in front of the aim plane or sees a corner edge-on.
struct MirrorView
{
    DirectX::XMMATRIX view;
    DirectX::XMMATRIX proj;
    DirectX::XMFLOAT3 eye;    // reflected eye
    DirectX::XMFLOAT3 viewer; // the eye the view was made for
};
bool MakeMirrorView(const MirrorFrame& frame, const DirectX::XMFLOAT3& eye, float farZ, MirrorView& out);

// Texture coordinate, in the image MakeMirrorView renders, of a point on the glass
// (what the mirror's pixel shader computes per pixel).
DirectX::XMFLOAT2 MirrorUV(const MirrorFrame& frame, const MirrorView& view, const DirectX::XMFLOAT3& glassPoint);

class MirrorRenderer
{
public:
    bool Init(Rhi::Device& device, RenderStateCache& cache, ShaderLibrary& shaders);

    // Draws the mirror's rectangle, lifted a few millimetres toward the viewer so it
    // wins the depth test against the glass mesh it covers. Depth-tested and
    // depth-writing, so draw it before the transparent geometry. Leaves the pipeline's
    // input assembler state as it found it for the caller to rebind. `outline` is the
    // glass's shape as corners (right, up) in metres from the frame's centre, at most
    // k_maxMirrorOutline of them; pixels outside it are not drawn, so the body's own
    // bezel shows. Empty: the whole rectangle.
    void Draw(ID3D11DeviceContext* ctx, DirectX::XMMATRIX viewProj, const MirrorFrame& frame,
              const MirrorView& view, ID3D11ShaderResourceView* image, float reflectivity,
              const std::vector<DirectX::XMFLOAT2>& outline);

private:
    struct MirrorCB
    {
        DirectX::XMFLOAT4X4 viewProj;
        DirectX::XMFLOAT4X4 imageViewProj;
        DirectX::XMFLOAT4   corner[4];
        DirectX::XMFLOAT4   viewer;
        DirectX::XMFLOAT4   aimPlane;
        DirectX::XMFLOAT4   params;   // x reflectivity, y outline corner count, zw half width and height
        DirectX::XMFLOAT4   outline[k_maxMirrorOutline / 2]; // two corners (xy, zw) each
    };

    const ShaderPermutation* m_shaderPerm = nullptr; // vs/ps read at bind time (hot reload)
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    ConstantBuffer<MirrorCB>                   m_cb;
    ID3D11DepthStencilState* m_depthState = nullptr; // non-owning; owned by RenderStateCache
    ID3D11RasterizerState*   m_rsState    = nullptr;
};

} // namespace SE
