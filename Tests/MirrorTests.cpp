#include "Engine/Renderer/MirrorRenderer.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace DirectX;
using namespace SE;

namespace {
void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

bool Near(float a, float b, float tolerance = 1e-4f) { return std::fabs(a - b) < tolerance; }

float Dot(const XMFLOAT3& a, const XMFLOAT3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
XMFLOAT3 Sub(const XMFLOAT3& a, const XMFLOAT3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
XMFLOAT3 Mad(const XMFLOAT3& a, const XMFLOAT3& d, float t) { return { a.x + t * d.x, a.y + t * d.y, a.z + t * d.z }; }

// The point on `plane`'s plane (through the frame's centre) that the line from `eye`
// through `through` crosses.
XMFLOAT3 Cross(const XMFLOAT3& center, const XMFLOAT3& plane, const XMFLOAT3& eye, const XMFLOAT3& through)
{
    const XMFLOAT3 ray = Sub(through, eye);
    return Mad(eye, ray, Dot(Sub(center, eye), plane) / Dot(ray, plane));
}

// Where `eye` sees `world` on the glass, found geometrically: the image of the point is
// its reflection in the aim plane, the eye looks at it along a straight line that crosses
// the aim plane, and that line crosses the glass plane at the point where it is drawn.
XMFLOAT3 GlassHit(const MirrorFrame& frame, const XMFLOAT3& eye, const XMFLOAT3& world)
{
    const float height = Dot(Sub(world, frame.center), frame.aim);
    const XMFLOAT3 image = Mad(world, frame.aim, -2.0f * height);
    const XMFLOAT3 onAim = Cross(frame.center, frame.aim, eye, image);
    return Cross(frame.center, frame.normal, eye, onAim);
}

// The reflected camera must show `world` where the glass mapping says the eye sees it.
void RequireImageMatchesReflection(const MirrorFrame& frame, const XMFLOAT3& eye, const XMFLOAT3& world,
                                   float tolerance, const char* message)
{
    MirrorView view;
    Require(MakeMirrorView(frame, eye, 500.0f, view), "the eye is in front of the mirror");
    const XMVECTOR clip = XMVector4Transform(XMVectorSet(world.x, world.y, world.z, 1.0f),
                                             XMMatrixMultiply(view.view, view.proj));
    const float w = XMVectorGetW(clip);
    Require(w > 0.0f, "the point is in front of the reflected camera");
    const float u = 0.5f + 0.5f * XMVectorGetX(clip) / w;
    const float v = 0.5f - 0.5f * XMVectorGetY(clip) / w;
    const XMFLOAT2 expected = MirrorUV(frame, view, GlassHit(frame, eye, world));
    Require(Near(u, expected.x, tolerance) && Near(v, expected.y, tolerance), message);
}

MirrorFrame Plain()
{
    return MakeMirrorFrame({ 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, -1 }, { 1.0f, 0.5f }, XMMatrixIdentity());
}

void TestFrameFollowsTheVehicle()
{
    // Normal facing the rear (-Z), as authored for a driver looking forward.
    const MirrorFrame plain = Plain();
    Require(Near(plain.right.x, 1.0f) && Near(plain.right.y, 0.0f) && Near(plain.right.z, 0.0f),
            "a mirror facing the driver has the driver's right as its right");
    Require(Near(plain.up.y, 1.0f), "the frame's up is the vehicle's up");

    // A tilted normal keeps up perpendicular to it; a turned vehicle turns the frame.
    const XMMATRIX world = XMMatrixRotationY(XMConvertToRadians(90.0f)) * XMMatrixTranslation(10, 0, 5);
    const MirrorFrame turned = MakeMirrorFrame({ 0.058f, 1.053f, 0.231f }, { -0.173f, 0.038f, -0.984f },
                                               { -0.328f, -0.112f, -0.939f }, { 0.334f, 0.052f }, world);
    Require(Near(Dot(turned.normal, turned.up), 0.0f) && Near(Dot(turned.normal, turned.right), 0.0f) &&
            Near(Dot(turned.up, turned.right), 0.0f), "frame axes are orthogonal");
    Require(Near(turned.center.x, 10.231f) && Near(turned.center.z, 5.0f - 0.058f),
            "the centre is placed by the vehicle's world matrix");
    // The aim turns with the vehicle: -Z (rear) becomes -X after a 90 degree yaw.
    Require(turned.aim.x < -0.9f, "the aim plane's normal is placed by the vehicle's world matrix");
}

XMFLOAT3 GlassCorner(const MirrorFrame& frame, float right, float up)
{
    return Mad(Mad(frame.center, frame.right, right * 0.5f * frame.width), frame.up, up * 0.5f * frame.height);
}

void RequireCornerUV(const MirrorFrame& frame, const MirrorView& view, float right, float up, float u, float v,
                     const char* message)
{
    const XMFLOAT2 uv = MirrorUV(frame, view, GlassCorner(frame, right, up));
    Require(Near(uv.x, u, 1e-3f) && Near(uv.y, v, 1e-3f), message);
}

void TestCornersMapToImageCorners()
{
    const MirrorFrame frame = Plain();
    MirrorView view;
    Require(MakeMirrorView(frame, { 0.2f, 1.1f, -1.0f }, 500.0f, view), "the eye is in front of the mirror");
    // The image is mirrored: the viewer's right edge is the image's left edge.
    RequireCornerUV(frame, view,  1.0f,  1.0f, 0.0f, 0.0f, "the viewer's top-right corner is the image's top-left");
    RequireCornerUV(frame, view, -1.0f,  1.0f, 1.0f, 0.0f, "the viewer's top-left corner is the image's top-right");
    RequireCornerUV(frame, view, -1.0f, -1.0f, 1.0f, 1.0f, "the viewer's bottom-left corner is the image's bottom-right");
    RequireCornerUV(frame, view,  1.0f, -1.0f, 0.0f, 1.0f, "the viewer's bottom-right corner is the image's bottom-left");
}

void TestReflectedCameraShowsTheMirroredWorld()
{
    const MirrorFrame plain = Plain();
    // Behind and beside the viewer, who looks toward +Z at the mirror from z = -1.
    RequireImageMatchesReflection(plain, { 0.3f, 1.1f, -1.0f }, { 0.5f, 1.2f, -3.0f }, 2e-3f,
                                  "an upright mirror shows a point behind the viewer where it reflects");
    RequireImageMatchesReflection(plain, { -0.2f, 0.9f, -0.6f }, { -2.0f, 3.0f, -20.0f }, 2e-3f,
                                  "an off-axis eye sees distant objects where they reflect");

    const XMMATRIX world = XMMatrixRotationY(XMConvertToRadians(35.0f)) * XMMatrixTranslation(120, 3, -40);
    const MirrorFrame turned = MakeMirrorFrame({ 0.058f, 1.053f, 0.231f }, { -0.173f, 0.038f, -0.984f },
                                               { -0.173f, 0.038f, -0.984f }, { 0.334f, 0.052f }, world);
    XMFLOAT3 eye;
    XMStoreFloat3(&eye, XMVector3Transform(XMVectorSet(-0.30f, 0.95f, -0.22f, 1.0f), world));
    XMFLOAT3 rear;
    XMStoreFloat3(&rear, XMVector3Transform(XMVectorSet(1.5f, 0.8f, -25.0f, 1.0f), world));
    RequireImageMatchesReflection(turned, eye, rear, 2e-3f, "a tilted mirror on a turned vehicle shows what is behind it");
}

void TestAimedMirrorShowsWhereItIsAimed()
{
    // The authored glass looks up at the roof; the aim plane turns it to look straight back.
    const XMFLOAT3 glass = { -0.173f, 0.038f, -0.984f };
    const XMFLOAT3 aim   = { -0.328f, -0.112f, -0.939f };
    const MirrorFrame adjusted = MakeMirrorFrame({ 0.055f, 1.054f, 0.215f }, glass, aim, { 0.334f, 0.052f },
                                                 XMMatrixIdentity());
    const MirrorFrame fixedGlass = MakeMirrorFrame({ 0.055f, 1.054f, 0.215f }, glass, glass, { 0.334f, 0.052f },
                                                   XMMatrixIdentity());
    const XMFLOAT3 eye = { -0.30f, 0.95f, -0.22f };
    const XMFLOAT3 behind = { 0.055f, 1.0f, -30.0f };

    // The adjusted mirror shows the car straight behind where the glass plane alone would not.
    MirrorView view;
    Require(MakeMirrorView(adjusted, eye, 500.0f, view), "the eye is in front of the adjusted mirror");
    const XMVECTOR clip = XMVector4Transform(XMVectorSet(behind.x, behind.y, behind.z, 1.0f),
                                             XMMatrixMultiply(view.view, view.proj));
    const float u = 0.5f + 0.5f * XMVectorGetX(clip) / XMVectorGetW(clip);
    Require(u > 0.0f && u < 1.0f, "a point straight behind is inside the adjusted mirror's image");

    MirrorView plainView;
    Require(MakeMirrorView(fixedGlass, eye, 500.0f, plainView), "the eye is in front of the unadjusted mirror");
    const XMVECTOR plainClip = XMVector4Transform(XMVectorSet(behind.x, behind.y, behind.z, 1.0f),
                                                  XMMatrixMultiply(plainView.view, plainView.proj));
    const float plainU = 0.5f + 0.5f * XMVectorGetX(plainClip) / XMVectorGetW(plainClip);
    Require(plainU < 0.0f || plainU > 1.0f, "without the adjustment the same point is outside the image");

    // The image is the tight bounding box of the glass as seen through the aim plane: every
    // corner lies inside it and the extremes touch its edges.
    float minU = 2.0f, maxU = -1.0f, minV = 2.0f, maxV = -1.0f;
    for (const float sx : { -1.0f, 1.0f })
        for (const float sy : { -1.0f, 1.0f })
        {
            const XMFLOAT2 uv = MirrorUV(adjusted, view, GlassCorner(adjusted, sx, sy));
            minU = (std::min)(minU, uv.x); maxU = (std::max)(maxU, uv.x);
            minV = (std::min)(minV, uv.y); maxV = (std::max)(maxV, uv.y);
        }
    Require(Near(minU, 0.0f, 1e-3f) && Near(maxU, 1.0f, 1e-3f) && Near(minV, 0.0f, 1e-3f) && Near(maxV, 1.0f, 1e-3f),
            "the glass fills the adjusted mirror's image edge to edge");
    RequireImageMatchesReflection(adjusted, eye, { 3.0f, 1.2f, -40.0f }, 2e-3f,
                                  "an adjusted mirror still shows a point where the eye sees it on the glass");
}

void TestBehindTheMirrorHasNoView()
{
    const MirrorFrame frame = Plain();
    MirrorView view;
    Require(!MakeMirrorView(frame, { 0.0f, 1.0f, 2.0f }, 500.0f, view), "a viewer behind the glass sees no image");
    Require(!MakeMirrorView(frame, { 0.0f, 1.0f, -0.001f }, 500.0f, view), "a viewer on the plane sees no image");
}
} // namespace

int main()
{
    TestFrameFollowsTheVehicle();
    TestCornersMapToImageCorners();
    TestReflectedCameraShowsTheMirroredWorld();
    TestAimedMirrorShowsWhereItIsAimed();
    TestBehindTheMirrorHasNoView();
    std::puts("MirrorTests passed");
    return 0;
}
