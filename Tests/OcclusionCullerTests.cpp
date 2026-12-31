#include "Engine/Renderer/OcclusionCuller.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace DirectX;
using namespace SE;

namespace {

void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

constexpr uint32_t k_width = 640, k_height = 480;
constexpr float    k_far   = 1000.0f;

XMMATRIX LookFrom(const XMFLOAT3& eye, float yaw)
{
    return XMMatrixTranslation(-eye.x, -eye.y, -eye.z) * XMMatrixRotationY(-yaw);
}

XMMATRIX Projection(float fov = XM_PIDIV2)
{
    return XMMatrixPerspectiveFovLH(fov, float(k_width) / k_height, 0.1f, k_far);
}

// A camera at the origin looking along +Z at a wall 10 m away that covers the columns
// left of `wallEnd` (0..1 of the screen), open sky right of it.
OcclusionGrid WallGrid(float wallEnd, const std::vector<AABB>& moving = {})
{
    const uint32_t columns = OcclusionGrid::BlockCount(k_width), rows = OcclusionGrid::BlockCount(k_height);
    std::vector<OcclusionGrid::Range> texels(static_cast<size_t>(columns) * rows, { k_far, k_far });
    for (uint32_t y = 0; y < rows; ++y)
        for (uint32_t x = 0; x < static_cast<uint32_t>(wallEnd * columns); ++x)
            texels[static_cast<size_t>(y) * columns + x] = { 10.0f, 10.0f };

    OcclusionGrid::View view;
    XMStoreFloat4x4(&view.view, XMMatrixIdentity());
    XMStoreFloat4x4(&view.proj, Projection());
    view.eye    = { 0.0f, 0.0f, 0.0f };
    view.width  = k_width;
    view.height = k_height;
    OcclusionGrid grid;
    grid.Build(view, texels.data(), columns * sizeof(OcclusionGrid::Range), moving);
    grid.SetCurrentCamera(XMMatrixIdentity(), Projection(), view.eye);
    return grid;
}

AABB Box(float x, float y, float z, float half)
{
    return AABB::FromCenterExtents({ x, y, z }, { half, half, half });
}

void TestStillCamera()
{
    const OcclusionGrid grid = WallGrid(0.5f);
    Require(grid.IsOccluded(Box(-10, 0, 20, 1)), "box behind the wall is hidden");
    Require(!grid.IsOccluded(Box(-3, 0, 5, 1)), "box in front of the wall is visible");
    Require(!grid.IsOccluded(Box(10, 0, 20, 1)), "box against the sky is visible");
    Require(!grid.IsOccluded(Box(0, 0, 20, 1)), "box straddling the wall's edge is visible");
    Require(!grid.IsOccluded(Box(-4, 0, 11, 1)), "box touching the wall's surface is visible");
    Require(!grid.IsOccluded(Box(0, 0, 0, 1)), "box around the camera is visible");
    Require(!grid.IsOccluded(AABB{}), "box without bounds is visible");
    Require(grid.IsOccluded(Box(-26, 0, 20, 2)), "box over the screen's edge is hidden while nothing moves");
}

void TestMovingCamera()
{
    OcclusionGrid grid = WallGrid(0.5f);
    const AABB nearEdge = Box(-3, 0, 20, 1), deep = Box(-12, 0, 20, 1);
    Require(grid.IsOccluded(nearEdge) && grid.IsOccluded(deep), "both hidden before the camera moves");

    // Moving right 2 m: the ray to the first box now passes the wall's edge at x = 0.
    const XMFLOAT3 right = { 2.0f, 0.0f, 0.0f };
    grid.SetCurrentCamera(LookFrom(right, 0.0f), Projection(), right);
    Require(!grid.IsOccluded(nearEdge), "box the movement may uncover is drawn");
    Require(grid.IsOccluded(deep), "box far behind the wall stays hidden");

    const XMFLOAT3 cut = { 50.0f, 0.0f, 0.0f };
    grid.SetCurrentCamera(LookFrom(cut, 0.0f), Projection(), cut);
    Require(!grid.IsOccluded(deep), "a camera cut hides nothing");
}

void TestTurningCamera()
{
    OcclusionGrid grid = WallGrid(1.0f);
    const XMFLOAT3 eye = { 0.0f, 0.0f, 0.0f };
    grid.SetCurrentCamera(LookFrom(eye, -0.3f), Projection(), eye);
    Require(grid.IsOccluded(Box(-10, 0, 20, 1)), "box inside the captured screen stays hidden");
    Require(!grid.IsOccluded(Box(-26, 0, 20, 2)), "box partly off the captured screen is drawn");
}

void TestZoomingCamera()
{
    OcclusionGrid grid = WallGrid(1.0f);
    grid.SetCurrentCamera(XMMatrixIdentity(), Projection(XM_PIDIV2 * 1.2f), { 0.0f, 0.0f, 0.0f });
    Require(grid.IsOccluded(Box(-10, 0, 20, 1)), "box inside the captured screen stays hidden while zooming");
    Require(!grid.IsOccluded(Box(-26, 0, 20, 2)), "box a wider view may show more of is drawn");
}

void TestMovingOccluder()
{
    // The wall's part around x = -5 is a car.
    const OcclusionGrid grid = WallGrid(1.0f, { Box(-5, 0, 11, 1) });
    Require(!grid.IsOccluded(Box(-10, 0, 20, 0.5f)), "box behind something that moves is drawn");
    Require(grid.IsOccluded(Box(10, 0, 20, 1)), "box behind the rest stays hidden");

    // The camera's own car, around it: what lies beyond its reach still hides.
    const OcclusionGrid inside = WallGrid(1.0f, { Box(0, 0, 0, 2) });
    Require(inside.IsOccluded(Box(-10, 0, 20, 1)), "box behind the wall is hidden from inside a moving car");
}

void TestNoCapture()
{
    OcclusionGrid grid;
    grid.SetCurrentCamera(XMMatrixIdentity(), Projection(), { 0.0f, 0.0f, 0.0f });
    Require(!grid.IsOccluded(Box(0, 0, 20, 1)), "nothing is hidden before the first capture");
}

} // namespace

int main()
{
    TestStillCamera();
    TestMovingCamera();
    TestTurningCamera();
    TestZoomingCamera();
    TestMovingOccluder();
    TestNoCapture();
    std::puts("OcclusionCullerTests passed");
    return 0;
}
