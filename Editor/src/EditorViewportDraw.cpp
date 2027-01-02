#include "EditorViewportDraw.h"

#include "EditorEntityOps.h"
#include "EditorIcons.h"
#include "EditorWidgets.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/ReflectionProbes.h"
#include "Engine/Renderer/Mesh.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/RenderTarget.h"
#include "Engine/Scene/SceneRuntime.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

using namespace DirectX;

namespace Editor {

namespace {

using Kind = Selection::Kind;

constexpr float k_pi            = 3.14159265358979f;
constexpr float k_hiddenAlpha   = 0.3f; // occluded lines and outlines (UE hidden-line look)
constexpr int   k_circleSegments = 48;

constexpr float k_lineWidth         = 1.5f;
constexpr float k_selectedLineWidth = 2.0f;

constexpr ImU32 k_shapeColor    = IM_COL32(51, 204, 255, 255);   // actor box/sphere parts
constexpr ImU32 k_probeColor    = IM_COL32(120, 220, 200, 255);
constexpr ImU32 k_spawnColor    = IM_COL32(110, 220, 130, 230);
constexpr ImU32 k_floorColor    = IM_COL32(255, 215, 30, 220);
constexpr ImU32 k_boundsColor   = IM_COL32(255, 230, 120, 170);
constexpr ImU32 k_velocityColor = IM_COL32(110, 200, 255, 255);

// One world-space segment; mirrors EditorLines.hlsl EditorLine.
struct GpuLine
{
    XMFLOAT3 a;
    float    width; // pixels; negative = always on top
    XMFLOAT3 b;
    uint32_t color; // ImU32: RGBA8, R in the low byte
};
static_assert(sizeof(GpuLine) == 32, "GpuLine must match EditorLines.hlsl EditorLine");

// Mirrors EditorView.hlsli EditorViewCB.
struct ViewCBData
{
    XMFLOAT4X4 viewProj;
    XMFLOAT4X4 invViewProj;
    XMFLOAT3   eye;          float hiddenAlpha;
    XMFLOAT3   forward;      float pad;
    XMFLOAT4   depthParams;
    XMFLOAT2   viewportSize; XMFLOAT2 depthSize;
    XMFLOAT4   gridParams;
    XMFLOAT4   gridColor;
    XMFLOAT4   selectionColor;
};
static_assert(sizeof(ViewCBData) == 240, "ViewCBData must match EditorView.hlsli");

// Mirrors EditorOutlineMask.hlsl OutlineObjectCB.
struct MaskCBData
{
    XMFLOAT4X4 world;
    XMFLOAT4   params;
};
static_assert(sizeof(MaskCBData) == 80, "MaskCBData must match EditorOutlineMask.hlsl");

struct OutlineDraw
{
    const SE::Mesh* mesh = nullptr;
    XMFLOAT4X4      world = {};
    float           id = 0.0f;
    float           primary = 0.0f;
};

// The scene camera's unjittered view, as ImGuizmo and the icon overlay use it.
struct View
{
    XMMATRIX viewProj;
    XMVECTOR eye, forward, right, up;
    float    width = 1.0f, height = 1.0f;
    float    tanHalfFov = 1.0f;
    float    orthoHeight = 1.0f;
    float    farZ = 1000.0f;
    bool     ortho = false;
};

View MakeView(const SE::CameraComponent& camera, float width, float height)
{
    View v;
    v.width       = width;
    v.height      = height;
    v.viewProj    = camera.GetViewMatrix() * camera.GetProjectionMatrix(width / height);
    v.eye         = XMLoadFloat3(&camera.eye);
    v.forward     = XMVector3Normalize(XMLoadFloat3(&camera.target) - v.eye);
    v.right       = XMVector3Normalize(XMVector3Cross(XMLoadFloat3(&camera.up), v.forward));
    v.up          = XMVector3Cross(v.forward, v.right);
    v.tanHalfFov  = std::tan(XMConvertToRadians(camera.fovDeg) * 0.5f);
    v.orthoHeight = camera.orthoHeight;
    v.farZ        = camera.farZ;
    v.ortho       = camera.orthographic;
    return v;
}

// Axis-aligned orthographic views keep the shell's ImGui drafting grid.
bool IsAxisAlignedOrtho(const SE::CameraComponent& camera)
{
    if (!camera.orthographic)
        return false;
    XMFLOAT3 f;
    XMStoreFloat3(&f, XMVectorAbs(XMVector3Normalize(XMLoadFloat3(&camera.target) - XMLoadFloat3(&camera.eye))));
    return (std::max)({ f.x, f.y, f.z }) >= 0.9999f;
}

float ViewDepth(const View& view, const XMVECTOR& p)
{
    return XMVectorGetX(XMVector3Dot(p - view.eye, view.forward));
}

// World size of one viewport pixel at p.
float PixelWorldSize(const View& view, const XMVECTOR& p)
{
    if (view.ortho)
        return view.orthoHeight / view.height;
    return (std::max)(ViewDepth(view, p), 1e-3f) * 2.0f * view.tanHalfFov / view.height;
}

ImU32 Rgba(float r, float g, float b, float a)
{
    auto byte = [](float v) { return static_cast<ImU32>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return (byte(a) << IM_COL32_A_SHIFT) | (byte(b) << IM_COL32_B_SHIFT) |
           (byte(g) << IM_COL32_G_SHIFT) | (byte(r) << IM_COL32_R_SHIFT);
}

ImU32 ScaleAlpha(ImU32 color, float factor)
{
    const float alpha = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(factor, 0.0f, 1.0f);
    return (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::lround(alpha)) << IM_COL32_A_SHIFT);
}

ImU32 Mix(ImU32 a, ImU32 b, float t)
{
    const ImVec4 ca = ImGui::ColorConvertU32ToFloat4(a);
    const ImVec4 cb = ImGui::ColorConvertU32ToFloat4(b);
    return Rgba(ca.x + (cb.x - ca.x) * t, ca.y + (cb.y - ca.y) * t,
                ca.z + (cb.z - ca.z) * t, ca.w + (cb.w - ca.w) * t);
}

// HDR light colour shown at full brightness, keeping its hue.
ImU32 LightDisplayColor(float r, float g, float b, float alpha = 1.0f)
{
    const float peak = (std::max)({ r, g, b });
    if (peak <= 1e-4f)
        return Rgba(1.0f, 1.0f, 1.0f, alpha);
    return Rgba(r / peak, g / peak, b / peak, alpha);
}

XMVECTOR Load3(const std::array<float, 3>& v) { return XMVectorSet(v[0], v[1], v[2], 1.0f); }
XMVECTOR Load3(const XMFLOAT3& v) { return XMVectorSet(v.x, v.y, v.z, 1.0f); }

XMVECTOR TransformPosition(const SE::TransformComponent& transform)
{
    return XMVectorSetW(transform.GetWorldMatrix().r[3], 1.0f);
}

// A unit vector perpendicular to n.
XMVECTOR Perpendicular(const XMVECTOR& n)
{
    const XMVECTOR axis = std::fabs(XMVectorGetY(n)) < 0.9f ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0);
    return XMVector3Normalize(XMVector3Cross(axis, n));
}

bool IsActorPartShown(const SE::SceneRuntime::ActorPart& part)
{
    return part.transform && part.transform->GetOwner() && part.transform->GetOwner()->active;
}

bool IsActorActive(const SE::SceneRuntime::LoadedActor& actor)
{
    return actor.entity && actor.entity->active && actor.transform;
}

bool HasMeshPart(const SE::SceneRuntime::LoadedActor& actor)
{
    return std::any_of(actor.parts.begin(), actor.parts.end(),
                       [](const SE::SceneRuntime::ActorPart& part) { return part.mesh != nullptr; });
}

// World AABB of a mesh-space box under world.
void TransformBounds(const SE::AABB& local, const XMMATRIX& world, XMVECTOR& outMin, XMVECTOR& outMax)
{
    outMin = XMVectorReplicate(FLT_MAX);
    outMax = XMVectorReplicate(-FLT_MAX);
    for (int i = 0; i < 8; ++i)
    {
        const XMVECTOR corner = XMVectorSet((i & 1) ? local.max.x : local.min.x,
                                            (i & 2) ? local.max.y : local.min.y,
                                            (i & 4) ? local.max.z : local.min.z, 1.0f);
        const XMVECTOR p = XMVector3TransformCoord(corner, world);
        outMin = XMVectorMin(outMin, p);
        outMax = XMVectorMax(outMax, p);
    }
}

struct Pen
{
    ImU32 color   = IM_COL32_WHITE;
    float width   = k_lineWidth;
    bool  onTop   = false;
};

// Appends world-space wire primitives as GpuLine segments.
class LineBuilder
{
public:
    LineBuilder(std::vector<GpuLine>& out, const View& view) : m_out(out), m_view(view) {}

    const View& GetView() const { return m_view; }

    void Line(const XMVECTOR& a, const XMVECTOR& b, const Pen& pen)
    {
        GpuLine line;
        XMStoreFloat3(&line.a, a);
        XMStoreFloat3(&line.b, b);
        line.width = pen.onTop ? -pen.width : pen.width;
        line.color = pen.color;
        m_out.push_back(line);
    }

    // Arc of radius in the plane of the unit axes u, v, from angle a0 to a1.
    void Arc(const XMVECTOR& center, const XMVECTOR& u, const XMVECTOR& v, float radius,
             float a0, float a1, int segments, const Pen& pen)
    {
        XMVECTOR prev = center + (u * std::cos(a0) + v * std::sin(a0)) * radius;
        for (int i = 1; i <= segments; ++i)
        {
            const float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(segments);
            const XMVECTOR p = center + (u * std::cos(a) + v * std::sin(a)) * radius;
            Line(prev, p, pen);
            prev = p;
        }
    }

    void Circle(const XMVECTOR& center, const XMVECTOR& u, const XMVECTOR& v, float radius, const Pen& pen)
    {
        Arc(center, u, v, radius, 0.0f, 2.0f * k_pi, k_circleSegments, pen);
    }

    // The sphere's outline as seen from the camera.
    void SilhouetteCircle(const XMVECTOR& center, float radius, const Pen& pen)
    {
        if (m_view.ortho)
        {
            Circle(center, m_view.right, m_view.up, radius, pen);
            return;
        }
        const XMVECTOR toCenter = center - m_view.eye;
        const float distance = XMVectorGetX(XMVector3Length(toCenter));
        if (distance <= radius * 1.001f)
            return; // camera inside the sphere
        const XMVECTOR dir = toCenter / distance;
        const float ratio = radius / distance;
        const XMVECTOR rimCenter = center - dir * (radius * ratio);
        const XMVECTOR u = Perpendicular(dir);
        Circle(rimCenter, u, XMVector3Cross(dir, u), radius * std::sqrt(1.0f - ratio * ratio), pen);
    }

    // UE DrawWireSphere look: three great circles plus the silhouette.
    void WireSphere(const XMVECTOR& center, float radius, const Pen& pen)
    {
        const XMVECTOR x = XMVectorSet(1, 0, 0, 0), y = XMVectorSet(0, 1, 0, 0), z = XMVectorSet(0, 0, 1, 0);
        Circle(center, x, y, radius, pen);
        Circle(center, x, z, radius, pen);
        Circle(center, y, z, radius, pen);
        SilhouetteCircle(center, radius, pen);
    }

    // Box that unitCube maps from [-1, 1]^3.
    void WireBox(const XMMATRIX& unitCube, const Pen& pen)
    {
        XMVECTOR corners[8];
        for (int i = 0; i < 8; ++i)
            corners[i] = XMVector3TransformCoord(XMVectorSet((i & 1) ? 1.0f : -1.0f, (i & 2) ? 1.0f : -1.0f,
                                                             (i & 4) ? 1.0f : -1.0f, 1.0f), unitCube);
        for (int i = 0; i < 8; ++i)
            for (int bit = 1; bit < 8; bit <<= 1)
                if (!(i & bit))
                    Line(corners[i], corners[i | bit], pen);
    }

    void Box(const XMVECTOR& mn, const XMVECTOR& mx, const Pen& pen)
    {
        const XMVECTOR half = (mx - mn) * 0.5f;
        const XMVECTOR mid = (mx + mn) * 0.5f;
        WireBox(XMMatrixScalingFromVector(XMVectorSetW(half, 0.0f)) * XMMatrixTranslationFromVector(mid), pen);
    }

    void Arrow(const XMVECTOR& from, const XMVECTOR& to, const Pen& pen)
    {
        const XMVECTOR dir = to - from;
        const float length = XMVectorGetX(XMVector3Length(dir));
        if (length < 1e-5f)
            return;
        Line(from, to, pen);
        const XMVECTOR d = dir / length;
        XMVECTOR side = XMVector3Cross(d, m_view.forward);
        side = XMVectorGetX(XMVector3LengthSq(side)) > 1e-6f ? XMVector3Normalize(side) : Perpendicular(d);
        const XMVECTOR side2 = XMVector3Cross(d, side);
        const float head = length * 0.2f;
        const XMVECTOR base = to - d * head;
        Line(to, base + side * (head * 0.45f), pen);
        Line(to, base - side * (head * 0.45f), pen);
        Line(to, base + side2 * (head * 0.45f), pen);
        Line(to, base - side2 * (head * 0.45f), pen);
    }

    void Cross(const XMVECTOR& center, float size, const Pen& pen)
    {
        Line(center - XMVectorSet(size, 0, 0, 0), center + XMVectorSet(size, 0, 0, 0), pen);
        Line(center - XMVectorSet(0, size, 0, 0), center + XMVectorSet(0, size, 0, 0), pen);
        Line(center - XMVectorSet(0, 0, size, 0), center + XMVectorSet(0, 0, size, 0), pen);
    }

    // Sphere-capped circular cone from apex along d to range, with generator
    // lines and two cap arcs through the axis (UE spot light visualizer look).
    void CappedCone(const XMVECTOR& apex, const XMVECTOR& d, const XMVECTOR& right, const XMVECTOR& up,
                    float halfAngle, float range, const Pen& pen)
    {
        const float tanHalf = std::tan(halfAngle);
        auto rimPoint = [&](float phi) {
            const XMVECTOR dir = d + (right * std::cos(phi) + up * std::sin(phi)) * tanHalf;
            return apex + XMVector3Normalize(dir) * range;
        };
        XMVECTOR prev = rimPoint(0.0f);
        for (int i = 1; i <= k_circleSegments; ++i)
        {
            const XMVECTOR p = rimPoint(2.0f * k_pi * static_cast<float>(i) / k_circleSegments);
            Line(prev, p, pen);
            prev = p;
        }
        for (int i = 0; i < 8; ++i)
            Line(apex, rimPoint(2.0f * k_pi * static_cast<float>(i) / 8.0f), pen);
        Arc(apex, d, right, range, -halfAngle, halfAngle, 16, pen);
        Arc(apex, d, up, range, -halfAngle, halfAngle, 16, pen);
    }

private:
    std::vector<GpuLine>& m_out;
    const View&           m_view;
};

// --- Visualizers ----------------------------------------------------------------

void DrawSpotLight(LineBuilder& lines, const SE::SpotLight& light, bool selected)
{
    const XMVECTOR apex = Load3(light.position);
    XMVECTOR d = XMLoadFloat3(&light.direction);
    if (XMVectorGetX(XMVector3LengthSq(d)) < 1e-8f)
        return;
    d = XMVector3Normalize(d);
    const ImU32 color = LightDisplayColor(light.color.x, light.color.y, light.color.z);
    if (!selected)
    {
        // Unselected spots keep a short dim arrow, like UE's light arrow component.
        lines.Arrow(apex, apex + d * 1.5f, { ScaleAlpha(color, 0.45f), k_lineWidth, false });
        return;
    }

    const XMVECTOR right = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), d));
    const XMVECTOR up = XMVector3Cross(d, right);
    auto clampRad = [](float degrees) { return XMConvertToRadians(std::clamp(degrees, 0.1f, 89.0f)); };
    const float outerAngle = clampRad(light.outerAngle);
    const float innerAngle = clampRad(light.innerAngle);
    const float range = (std::max)(light.range, 0.01f);

    lines.CappedCone(apex, d, right, up, outerAngle, range, { color, k_selectedLineWidth, false });
    lines.CappedCone(apex, d, right, up, innerAngle, range,
                     { ScaleAlpha(Mix(color, IM_COL32_WHITE, 0.5f), 0.7f), k_lineWidth, false });
    lines.Arrow(apex, apex + d * (std::min)(range, 2.0f), { color, k_selectedLineWidth, false });
}

void DrawEmitterShape(LineBuilder& lines, const SE::ParticleEmitterConfig& config, ImU32 color)
{
    const XMVECTOR position = Load3(config.position);
    const Pen pen = { color, k_selectedLineWidth, false };
    if (config.spawnShape == 1)
    {
        const XMVECTOR extents = XMVectorSet(config.spawnBoxExtents.x, config.spawnBoxExtents.y,
                                             config.spawnBoxExtents.z, 0.0f);
        lines.WireBox(XMMatrixScalingFromVector(extents) * XMMatrixTranslationFromVector(position), pen);
    }
    else if (config.spawnRadius > 0.0f)
        lines.WireSphere(position, config.spawnRadius, pen);
    else
        lines.Cross(position, 0.15f, pen);

    // Initial velocities span the box [velocityMin, velocityMax]: show where
    // a particle starting at the emitter would be after one second.
    const XMVECTOR vMin = XMVectorSet(config.velocityMin.x, config.velocityMin.y, config.velocityMin.z, 0.0f);
    const XMVECTOR vMax = XMVectorSet(config.velocityMax.x, config.velocityMax.y, config.velocityMax.z, 0.0f);
    lines.Arrow(position, position + vMin, { ScaleAlpha(k_velocityColor, 0.7f), k_lineWidth, false });
    lines.Arrow(position, position + vMax, { k_velocityColor, k_lineWidth, false });
    lines.Box(position + XMVectorMin(vMin, vMax), position + XMVectorMax(vMin, vMax),
              { ScaleAlpha(k_velocityColor, 0.35f), 1.0f, false });
}

void DrawProbe(LineBuilder& lines, const SE::SceneDescriptor::ReflectionProbeDesc& probe, bool selected,
               bool captured)
{
    const ImU32 base = captured ? k_probeColor : IM_COL32(150, 150, 150, 255);
    const ImU32 color = selected ? base : ScaleAlpha(base, 0.4f);
    const float width = selected ? k_selectedLineWidth : 1.0f;
    const XMVECTOR center = Load3(probe.position);
    const XMVECTOR extents = XMVectorSet(probe.extents[0], probe.extents[1], probe.extents[2], 0.0f);
    lines.WireBox(XMMatrixScalingFromVector(extents) * XMMatrixTranslationFromVector(center), { color, width, false });

    const XMVECTOR inner = XMVectorMax(extents - XMVectorReplicate(probe.blendDistance), XMVectorZero());
    if (XMVectorGetX(XMVector3LengthSq(inner)) > 1e-8f)
        lines.WireBox(XMMatrixScalingFromVector(XMVectorMax(inner, XMVectorReplicate(1e-4f))) *
                      XMMatrixTranslationFromVector(center), { ScaleAlpha(color, 0.6f), 1.0f, false });

    const float cross = std::clamp((std::min)({ probe.extents[0], probe.extents[1], probe.extents[2] }) * 0.2f,
                                   0.1f, 0.5f);
    lines.Cross(center, cross, { color, width, false });
}

void DrawEmptyTripod(LineBuilder& lines, const SE::TransformComponent& transform, bool selected)
{
    const XMMATRIX world = transform.GetWorldMatrix();
    const XMVECTOR origin = XMVectorSetW(world.r[3], 1.0f);
    const float length = 0.75f;
    const float width = selected ? 2.5f : k_lineWidth;
    const float alpha = selected ? 1.0f : 0.8f;
    lines.Line(origin, origin + world.r[0] * length, { Rgba(0.9f, 0.25f, 0.25f, alpha), width, false });
    lines.Line(origin, origin + world.r[1] * length, { Rgba(0.35f, 0.85f, 0.35f, alpha), width, false });
    lines.Line(origin, origin + world.r[2] * length, { Rgba(0.3f, 0.5f, 1.0f, alpha), width, false });
}

// The projected volume (unit cube [-0.5, 0.5]^3 under the transform) and an
// arrow from its centre to the bottom face along the projection (local -Y).
void DrawDecalVolume(LineBuilder& lines, const SE::TransformComponent& transform)
{
    const XMMATRIX world = transform.GetWorldMatrix();
    const Pen pen = { Widgets::KindColor(Kind::Decal), k_selectedLineWidth, false };
    lines.WireBox(XMMatrixScaling(0.5f, 0.5f, 0.5f) * world, pen);
    const XMVECTOR center = XMVectorSetW(world.r[3], 1.0f);
    lines.Arrow(center, center - world.r[1] * 0.5f, pen);
}

void DrawCharacterSpawn(LineBuilder& lines, const SE::SceneRuntime& scene)
{
    const auto& spawn = scene.currentDesc.physics.characterSpawn;
    const XMVECTOR feet = Load3(spawn);
    const float radius = (std::max)(scene.cc.radius, 0.05f);
    const float height = (std::max)(scene.cc.height, 2.0f * radius);
    const XMVECTOR x = XMVectorSet(1, 0, 0, 0), y = XMVectorSet(0, 1, 0, 0), z = XMVectorSet(0, 0, 1, 0);
    const XMVECTOR bottom = feet + y * radius;
    const XMVECTOR top = feet + y * (height - radius);
    const Pen pen = { k_spawnColor, k_lineWidth, false };
    lines.Circle(bottom, x, z, radius, pen);
    lines.Circle(top, x, z, radius, pen);
    for (const XMVECTOR& side : { x, -x, z, -z })
        lines.Line(bottom + side * radius, top + side * radius, pen);
    lines.Arc(bottom, x, y, radius, k_pi, 2.0f * k_pi, 12, pen);
    lines.Arc(bottom, z, y, radius, k_pi, 2.0f * k_pi, 12, pen);
    lines.Arc(top, x, y, radius, 0.0f, k_pi, 12, pen);
    lines.Arc(top, z, y, radius, 0.0f, k_pi, 12, pen);
    const XMVECTOR head = feet + y * height;
    lines.Arrow(head, head + y * 0.6f, { k_spawnColor, k_selectedLineWidth, false });
}

void DrawSun(LineBuilder& lines, const SE::SceneRuntime& scene)
{
    const View& view = lines.GetView();
    const float elevation = XMConvertToRadians(scene.lights.elevDeg);
    const float azimuth = XMConvertToRadians(scene.lights.azimDeg);
    const XMVECTOR toSun = XMVectorSet(std::cos(elevation) * std::sin(azimuth), std::sin(elevation),
                                       std::cos(elevation) * std::cos(azimuth), 0.0f);
    const XMVECTOR anchor = view.eye + view.forward * 10.0f;
    const float pixel = PixelWorldSize(view, anchor);
    const ImU32 color = LightDisplayColor(scene.lights.lightColor[0], scene.lights.lightColor[1],
                                          scene.lights.lightColor[2]);
    const XMVECTOR start = anchor + toSun * (pixel * 45.0f);
    lines.Arrow(start, anchor - toSun * (pixel * 45.0f), { color, k_selectedLineWidth, true });
    lines.SilhouetteCircle(start, pixel * 8.0f, { color, k_selectedLineWidth, true });
}

void DrawActorPart(LineBuilder& lines, const SE::SceneRuntime::ActorPart& part)
{
    if (!IsActorPartShown(part))
        return;
    const XMMATRIX world = part.transform->GetWorldMatrix();
    switch (part.def.type)
    {
    case SE::ActorComponentType::Box:
    {
        const XMMATRIX half = XMMatrixScaling(part.def.size[0] * 0.5f, part.def.size[1] * 0.5f,
                                              part.def.size[2] * 0.5f);
        lines.WireBox(half * world, { k_shapeColor, k_lineWidth, false });
        break;
    }
    case SE::ActorComponentType::Sphere:
    {
        XMVECTOR scale, rotation, translation;
        XMMatrixDecompose(&scale, &rotation, &translation, world);
        XMFLOAT3 s;
        XMStoreFloat3(&s, XMVectorAbs(scale));
        lines.WireSphere(XMVectorSetW(translation, 1.0f), part.def.radius * (std::max)({ s.x, s.y, s.z }),
                         { k_shapeColor, k_lineWidth, false });
        break;
    }
    case SE::ActorComponentType::PointLight:
        lines.WireSphere(Load3(part.light.position), part.light.radius,
                         { LightDisplayColor(part.light.color.x, part.light.color.y, part.light.color.z),
                           k_lineWidth, false });
        break;
    case SE::ActorComponentType::ParticleEmitter:
        if (part.particles)
            DrawEmitterShape(lines, part.particles->config, Widgets::KindColor(Kind::Emitter));
        break;
    case SE::ActorComponentType::Mesh:
        break; // the selection outline covers meshes
    }
}

void DrawBounds(LineBuilder& lines, const SE::SceneRuntime& scene)
{
    const Pen pen = { k_boundsColor, 1.0f, false };
    for (int i = 0; i < static_cast<int>(scene.loadedMeshes.size()); ++i)
    {
        const auto& loaded = scene.loadedMeshes[i];
        if (!loaded.mesh || !loaded.transform || !IsEntityVisible(scene, { Kind::Mesh, i }))
            continue;
        XMVECTOR mn, mx;
        TransformBounds(loaded.mesh->GetBounds(), loaded.transform->GetWorldMatrix(), mn, mx);
        lines.Box(mn, mx, pen);
    }
    for (const auto& actor : scene.actors)
    {
        if (!IsActorActive(actor))
            continue;
        XMVECTOR mn = XMVectorReplicate(FLT_MAX), mx = XMVectorReplicate(-FLT_MAX);
        bool any = false;
        for (const auto& part : actor.parts)
        {
            if (!part.mesh || !IsActorPartShown(part))
                continue;
            XMVECTOR pmn, pmx;
            TransformBounds(part.mesh->GetBounds(), part.transform->GetWorldMatrix(), pmn, pmx);
            mn = XMVectorMin(mn, pmn);
            mx = XMVectorMax(mx, pmx);
            any = true;
        }
        if (any)
            lines.Box(mn, mx, pen);
    }
}

// World position of an entity with one (icons, pivot).
bool EntityPosition(const SE::SceneRuntime& scene, const Selection& entity, XMVECTOR& out)
{
    const int i = entity.index;
    switch (entity.kind)
    {
    case Kind::PointLight:
        if (i < 0 || i >= scene.lights.numLights) return false;
        out = Load3(scene.lights.lights[i].position);
        return true;
    case Kind::SpotLight:
        if (i < 0 || i >= static_cast<int>(scene.spotLights.size())) return false;
        out = Load3(scene.spotLights[i].position);
        return true;
    case Kind::Emitter:
        if (i < 0 || i >= static_cast<int>(scene.particleSystems.size()) || !scene.particleSystems[i]) return false;
        out = Load3(scene.particleSystems[i]->config.position);
        return true;
    case Kind::ReflectionProbe:
        if (i < 0 || i >= static_cast<int>(scene.ReflectionProbeDescs().size())) return false;
        out = Load3(scene.ReflectionProbeDescs()[i].position);
        return true;
    case Kind::Object:
        if (i < 0 || i >= static_cast<int>(scene.sceneObjects.size())) return false;
        out = Load3(scene.sceneObjects[i].def.position);
        return true;
    case Kind::Mesh:
        if (i < 0 || i >= static_cast<int>(scene.loadedMeshes.size()) || !scene.loadedMeshes[i].transform) return false;
        out = TransformPosition(*scene.loadedMeshes[i].transform);
        return true;
    case Kind::Empty:
        if (i < 0 || i >= static_cast<int>(scene.emptyEntities.size()) || !scene.emptyEntities[i].transform) return false;
        out = TransformPosition(*scene.emptyEntities[i].transform);
        return true;
    case Kind::Decal:
        if (i < 0 || i >= static_cast<int>(scene.decals.size()) || !scene.decals[i].transform) return false;
        out = TransformPosition(*scene.decals[i].transform);
        return true;
    case Kind::Actor:
        if (i < 0 || i >= static_cast<int>(scene.actors.size()) || !scene.actors[i].transform) return false;
        out = TransformPosition(*scene.actors[i].transform);
        return true;
    case Kind::ActorPart:
        if (i < 0 || i >= static_cast<int>(scene.actors.size()) || entity.part < 0 ||
            entity.part >= static_cast<int>(scene.actors[i].parts.size()) ||
            !scene.actors[i].parts[entity.part].transform)
            return false;
        out = TransformPosition(*scene.actors[i].parts[entity.part].transform);
        return true;
    default:
        return false;
    }
}

void BuildLines(LineBuilder& lines, SE::SceneRuntime& scene, const SelectionSet& selection, const ShowFlags& show)
{
    if (show.physicsFloor)
        lines.WireBox(scene.obbFloor.GetWorldMatrix(), { k_floorColor, k_lineWidth, false });

    if (show.bounds)
        DrawBounds(lines, scene);

    if (show.reflectionProbes)
    {
        const auto& probes = scene.ReflectionProbeDescs();
        for (int i = 0; i < static_cast<int>(probes.size()); ++i)
            DrawProbe(lines, probes[i], selection.Contains(Kind::ReflectionProbe, i),
                      i < static_cast<int>(SE::k_maxReflectionProbes));
    }

    if (show.empties)
        for (int i = 0; i < static_cast<int>(scene.emptyEntities.size()); ++i)
            if (scene.emptyEntities[i].transform)
                DrawEmptyTripod(lines, *scene.emptyEntities[i].transform, selection.Contains(Kind::Empty, i));

    if (show.characterSpawn)
        DrawCharacterSpawn(lines, scene);

    if (show.lightCones)
        for (int i = 0; i < static_cast<int>(scene.spotLights.size()); ++i)
            if (IsEntityVisible(scene, { Kind::SpotLight, i }))
                DrawSpotLight(lines, scene.spotLights[i], selection.Contains(Kind::SpotLight, i));

    for (const Selection& entity : selection.Items())
    {
        const int i = entity.index;
        if (i < 0 || (entity.kind != Kind::Sun && !IsEntityVisible(scene, entity)))
            continue;
        switch (entity.kind)
        {
        case Kind::PointLight:
            if (show.lightRadius && i < scene.lights.numLights)
            {
                const auto& light = scene.lights.lights[i];
                lines.WireSphere(Load3(light.position), light.radius,
                                 { LightDisplayColor(light.color.x, light.color.y, light.color.z),
                                   k_lineWidth, false });
            }
            break;
        case Kind::Sun:
            if (show.lightCones)
                DrawSun(lines, scene);
            break;
        case Kind::Emitter:
            if (show.particleShapes && i < static_cast<int>(scene.particleSystems.size()) && scene.particleSystems[i])
                DrawEmitterShape(lines, scene.particleSystems[i]->config, Widgets::KindColor(Kind::Emitter));
            break;
        case Kind::Actor:
            if (show.actorComponents && i < static_cast<int>(scene.actors.size()) && IsActorActive(scene.actors[i]))
                for (const auto& part : scene.actors[i].parts)
                    DrawActorPart(lines, part);
            break;
        case Kind::ActorPart:
            if (i < static_cast<int>(scene.actors.size()) && IsActorActive(scene.actors[i]) &&
                entity.part >= 0 && entity.part < static_cast<int>(scene.actors[i].parts.size()))
                DrawActorPart(lines, scene.actors[i].parts[entity.part]);
            break;
        case Kind::Decal:
            if (i < static_cast<int>(scene.decals.size()) && scene.decals[i].transform)
                DrawDecalVolume(lines, *scene.decals[i].transform);
            break;
        case Kind::Object:
            // Primitives have no Mesh for the outline mask: outline their shape.
            if (show.selectionOutline && i < static_cast<int>(scene.sceneObjects.size()))
            {
                const auto& def = scene.sceneObjects[i].def;
                const XMVECTOR center = Load3(def.position);
                const Pen pen = { entity == selection.Primary() ? Widgets::k_selectionColor
                                                                : Mix(Widgets::k_selectionColor, IM_COL32_BLACK, 0.18f),
                                  k_selectedLineWidth, false };
                if (def.type == SE::SceneDescriptor::SceneObject::Type::Sphere)
                    lines.SilhouetteCircle(center, def.radius, pen);
                else
                {
                    const XMVECTOR x = XMVectorSet(def.halfSizeX, 0, 0, 0), z = XMVectorSet(0, 0, def.halfSizeZ, 0);
                    lines.Line(center - x - z, center + x - z, pen);
                    lines.Line(center + x - z, center + x + z, pen);
                    lines.Line(center + x + z, center - x + z, pen);
                    lines.Line(center - x + z, center - x - z, pen);
                }
            }
            break;
        default:
            break;
        }
    }

    if (show.pivot && !selection.Empty())
    {
        XMVECTOR pivot;
        if (EntityPosition(scene, selection.Primary(), pivot))
        {
            const float size = PixelWorldSize(lines.GetView(), pivot) * 7.0f;
            lines.Cross(pivot, size, { IM_COL32(255, 255, 255, 230), k_lineWidth, true });
        }
    }
}

void CollectOutlines(std::vector<OutlineDraw>& out, const SE::SceneRuntime& scene, const SelectionSet& selection)
{
    const Selection primary = selection.Primary();
    const auto& items = selection.Items();
    for (size_t k = 0; k < items.size(); ++k)
    {
        const Selection& entity = items[k];
        const int i = entity.index;
        OutlineDraw draw;
        draw.id = static_cast<float>(k % 255 + 1) / 255.0f;
        draw.primary = entity == primary ? 1.0f : 0.0f;
        if (entity.kind == Kind::Mesh && i >= 0 && i < static_cast<int>(scene.loadedMeshes.size()))
        {
            const auto& loaded = scene.loadedMeshes[i];
            if (!loaded.mesh || !loaded.transform || !IsEntityVisible(scene, entity) ||
                (!loaded.def.visible && !scene.showColliders))
                continue;
            draw.mesh = loaded.mesh.get();
            XMStoreFloat4x4(&draw.world, loaded.transform->GetWorldMatrix());
            out.push_back(draw);
        }
        else if (entity.kind == Kind::Actor && i >= 0 && i < static_cast<int>(scene.actors.size()))
        {
            const auto& actor = scene.actors[i];
            if (!IsActorActive(actor))
                continue;
            for (const auto& part : actor.parts)
            {
                if (!part.mesh || !IsActorPartShown(part) || (part.def.IsShape() && !part.def.visible))
                    continue;
                draw.mesh = part.mesh.get();
                XMStoreFloat4x4(&draw.world, part.transform->GetWorldMatrix());
                out.push_back(draw);
            }
        }
        else if (entity.kind == Kind::ActorPart && i >= 0 && i < static_cast<int>(scene.actors.size()))
        {
            const auto& actor = scene.actors[i];
            if (!IsActorActive(actor) || entity.part < 0 ||
                entity.part >= static_cast<int>(actor.parts.size()))
                continue;
            const auto& part = actor.parts[entity.part];
            if (!part.mesh || !IsActorPartShown(part) || (part.def.IsShape() && !part.def.visible))
                continue;
            draw.mesh = part.mesh.get();
            XMStoreFloat4x4(&draw.world, part.transform->GetWorldMatrix());
            out.push_back(draw);
        }
    }
}

} // namespace

// --- ViewportRenderer -------------------------------------------------------------

struct ViewportRenderer::Impl
{
    SE::Rhi::PipelinePtr linePipeline;
    SE::Rhi::PipelinePtr gridPipeline;
    SE::Rhi::PipelinePtr maskPipeline;
    SE::Rhi::PipelinePtr outlinePipeline;
    SE::Rhi::SamplerPtr  pointClamp;
    bool                 ready = false;

    SE::RenderTarget mask; // r coverage, g visible, b id, a primary + its own depth

    std::vector<GpuLine>     lines;
    std::vector<OutlineDraw> outlines;

    bool EnsureMask(SE::Rhi::Device& device, uint32_t width, uint32_t height)
    {
        return (mask.IsValid() && mask.GetWidth() == width && mask.GetHeight() == height) ||
               mask.Init(device, width, height, SE::Rhi::Format::RGBA8_UNorm, /*withDepth=*/true);
    }

    // `view` holds what every editor pass reads.
    void RenderOutlineMask(SE::Rhi::Device& device, const SE::Rhi::Bindings& view)
    {
        using namespace SE;
        Rhi::CommandList& commands = device.Commands();
        mask.To(commands, Rhi::State::RenderTarget);
        mask.DepthTo(commands, Rhi::State::DepthWrite);
        Rhi::RenderPassDesc pass;
        pass.colors.Add({ mask.GetTexture(), Rhi::LoadOp::Clear });
        pass.depth.view  = mask.GetDepthTexture();
        pass.depth.load  = Rhi::LoadOp::Clear;
        pass.depth.clear = 0.0f; // the far plane
        pass.depth.store = Rhi::StoreOp::Discard;
        commands.BeginRenderPass(pass);
        commands.SetPipeline(maskPipeline);
        commands.SetPassBindings(view);
        for (const OutlineDraw& draw : outlines)
        {
            const auto drawSubMesh = [&](uint32_t s, const XMFLOAT4X4& world) {
                const MaskCBData object = { world, { draw.id, draw.primary, 0.0f, 0.0f } };
                commands.SetBindings(Rhi::Bindings().Constants(1, device.Constants(object)));
                draw.mesh->DrawSubMesh(commands, s, 1, 0, /*positionOnly=*/true);
            };
            for (uint32_t s = 0; s < draw.mesh->GetSubMeshCount(); ++s)
            {
                if (draw.mesh->GetSubMeshInfo(s).billboard) // card vertices sit at their base point
                    continue;
                const std::vector<SE::MeshInstance>& instances = draw.mesh->GetSubMeshInstances(s);
                if (instances.empty())
                    drawSubMesh(s, draw.world);
                for (const SE::MeshInstance& instance : instances)
                {
                    XMFLOAT4X4 world;
                    XMStoreFloat4x4(&world, XMLoadFloat4x4(&instance.transform) * XMLoadFloat4x4(&draw.world));
                    drawSubMesh(s, world);
                }
            }
        }
        commands.EndRenderPass();
        mask.To(commands, Rhi::State::ShaderRead);
    }
};

ViewportRenderer::ViewportRenderer() : m_impl(std::make_unique<Impl>()) {}
ViewportRenderer::~ViewportRenderer() = default;

bool ViewportRenderer::Init(SE::Rhi::Device& device)
{
    using namespace SE;
    Impl& m = *m_impl;
    const auto create = [&](const char* shader, Rhi::GraphicsPipelineDesc desc) {
        desc.vertex      = { shader, "VS_Main", {} };
        desc.pixel       = { shader, "PS_Main", {} };
        desc.raster.cull = Rhi::Cull::None;
        desc.name        = shader;
        return device.CreatePipeline(desc);
    };

    Rhi::GraphicsPipelineDesc overlay;
    overlay.colorFormats[0]    = device.BackBufferFormat();
    overlay.blend[0].enable    = true;
    overlay.blend[0].srcColor  = Rhi::BlendFactor::SrcAlpha;
    overlay.blend[0].dstColor  = Rhi::BlendFactor::InvSrcAlpha;
    overlay.blend[0].srcAlpha  = Rhi::BlendFactor::Zero;
    overlay.blend[0].dstAlpha  = Rhi::BlendFactor::One;
    overlay.blend[0].writeMask = 0x7; // the viewport image's alpha stays opaque for ImGui::Image
    m.linePipeline    = create("Engine/Shaders/EditorLines.hlsl", overlay);
    m.gridPipeline    = create("Engine/Shaders/EditorGrid.hlsl", overlay);
    m.outlinePipeline = create("Engine/Shaders/EditorOutline.hlsl", overlay);

    Rhi::GraphicsPipelineDesc mask;
    mask.attributes      = { { "POSITION", 0, Rhi::Format::RGB32_Float, 0, 0 } };
    mask.streams         = { { sizeof(MeshVertexPos) } };
    mask.depth           = { true, true, Rhi::Compare::Greater };
    mask.colorFormats[0] = Rhi::Format::RGBA8_UNorm;
    mask.depthFormat     = Rhi::Format::D32_Float;
    m.maskPipeline = create("Engine/Shaders/EditorOutlineMask.hlsl", mask);

    m.pointClamp = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                          Rhi::AddressMode::Clamp });
    m.ready = m.linePipeline && m.gridPipeline && m.maskPipeline && m.outlinePipeline && m.pointClamp;
    if (!m.ready)
        SE_LOG_ERROR("ViewportRenderer: editor viewport pipelines failed to compile");
    return m.ready;
}

void ViewportRenderer::Render(SE::Rhi::Device& device, SE::SceneRuntime& scene, const SelectionSet& selection,
                              const ShowFlags& show, SE::RenderTarget& target)
{
    using namespace SE;
    Impl& m = *m_impl;
    if (!m.ready)
        return;

    const uint32_t width = target.GetWidth(), height = target.GetHeight();
    const CameraComponent& camera = *scene.camera;
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const View view = MakeView(camera, w, h);

    m.lines.clear();
    LineBuilder lines(m.lines, view);
    BuildLines(lines, scene, selection, show);
    m.outlines.clear();
    if (show.selectionOutline)
        CollectOutlines(m.outlines, scene, selection);
    const bool drawGrid = show.grid && !IsAxisAlignedOrtho(camera);
    const bool drawOutline = !m.outlines.empty() && m.EnsureMask(device, width, height);
    if (!drawGrid && !drawOutline && m.lines.empty())
        return;
    Rhi::CommandList& commands = device.Commands();
    const Rhi::TexturePtr& depth = scene.ReadSceneDepth(commands);
    const Rhi::TextureDesc& depthDesc = depth->Desc();

    // Grid levels: 1/10/100 m steps scaled by the camera's height above the
    // plane (or the ortho extent), crossfading the finest as it grows.
    const float gridHeight = camera.orthographic ? camera.orthoHeight * 0.05f
                                                 : (std::max)(std::fabs(camera.eye.y), 0.5f) * 0.1f;
    const float level = std::clamp(std::log10(gridHeight), 0.0f, 3.0f);
    const float baseLevel = std::floor(level);
    const float fadeStart = camera.orthographic ? FLT_MAX * 0.5f
        : (std::min)((std::max)(gridHeight * 200.0f, 40.0f), camera.farZ * 0.6f);
    const float fadeEnd = camera.orthographic ? FLT_MAX
        : (std::min)((std::max)(gridHeight * 600.0f, 150.0f), camera.farZ * 0.95f);

    XMFLOAT4X4 proj;
    XMStoreFloat4x4(&proj, camera.GetProjectionMatrix(w / h));
    const ImVec4 selectionColor = ImGui::ColorConvertU32ToFloat4(Widgets::k_selectionColor);

    ViewCBData cb = {};
    XMStoreFloat4x4(&cb.viewProj, view.viewProj);
    XMStoreFloat4x4(&cb.invViewProj, XMMatrixInverse(nullptr, view.viewProj));
    XMStoreFloat3(&cb.eye, view.eye);
    XMStoreFloat3(&cb.forward, view.forward);
    cb.hiddenAlpha    = k_hiddenAlpha;
    cb.depthParams    = { proj._33, proj._43, proj._34, proj._44 };
    cb.viewportSize   = { w, h };
    cb.depthSize      = { static_cast<float>((std::max)(depthDesc.width, 1u)),
                          static_cast<float>((std::max)(depthDesc.height, 1u)) };
    cb.gridParams     = { std::pow(10.0f, baseLevel), level - baseLevel, fadeStart, fadeEnd };
    cb.gridColor      = { 0.62f, 0.62f, 0.62f, 1.0f };
    cb.selectionColor = { selectionColor.x, selectionColor.y, selectionColor.z, 1.0f };

    Rhi::Bindings shared;
    shared.Constants(0, device.Constants(cb)).Texture(0, depth).Sampler(0, m.pointClamp);
    if (drawOutline)
        m.RenderOutlineMask(device, shared);

    target.To(commands, Rhi::State::RenderTarget);
    Rhi::RenderPassDesc pass;
    pass.colors.Add({ target.GetTexture() });
    commands.BeginRenderPass(pass);
    const auto draw = [&](const Rhi::PipelinePtr& pipeline, const Rhi::Bindings& bindings, uint32_t vertices,
                          uint32_t instances) {
        commands.SetPipeline(pipeline);
        commands.SetBindings(bindings);
        commands.Draw(vertices, instances);
    };
    if (drawGrid)
        draw(m.gridPipeline, shared, 3, 1);
    if (drawOutline)
        draw(m.outlinePipeline, Rhi::Bindings(shared).Texture(1, m.mask.GetTexture()), 3, 1);
    if (!m.lines.empty())
        draw(m.linePipeline,
             Rhi::Bindings(shared).Buffer(1, device.Upload(m.lines.data(), m.lines.size() * sizeof(GpuLine),
                                                           Rhi::Usage::ShaderRead)),
             6, static_cast<uint32_t>(m.lines.size()));
    commands.EndRenderPass();
}

// --- Icons --------------------------------------------------------------------------

namespace {

struct Icon
{
    Selection   entity;       // None: a marker that cannot be hovered
    XMFLOAT3    position = {};
    const char* glyph = nullptr;
    ImU32       color = 0;
    bool        dimmed = false;
    bool        fixedSize = false; // the sun: always the same size, never fades
    ImVec2      screen = {};
    float       radius = 0.0f;
    float       alpha = 1.0f;
    float       distance = 0.0f;
};

constexpr float k_iconWorldRadius = 0.35f; // metres the badge spans up close
constexpr float k_iconMinRadius   = 9.0f;
constexpr float k_iconMaxRadius   = 16.0f;
constexpr float k_iconFadeStart   = 120.0f;
constexpr float k_iconFadeEnd     = 200.0f;

void AddIcon(std::vector<Icon>& icons, Selection entity, const XMVECTOR& position, Kind kind, ImU32 color,
             bool dimmed)
{
    Icon icon;
    icon.entity = entity;
    XMStoreFloat3(&icon.position, position);
    icon.glyph  = Widgets::KindIcon(kind);
    icon.color  = color;
    icon.dimmed = dimmed;
    icons.push_back(icon);
}

void CollectIcons(std::vector<Icon>& icons, const SE::SceneRuntime& scene, const ShowFlags& show)
{
    const XMVECTOR eye = XMLoadFloat3(&scene.camera->eye);
    {
        const float elevation = XMConvertToRadians(scene.lights.elevDeg);
        const float azimuth = XMConvertToRadians(scene.lights.azimDeg);
        const XMVECTOR toSun = XMVectorSet(std::cos(elevation) * std::sin(azimuth), std::sin(elevation),
                                           std::cos(elevation) * std::cos(azimuth), 0.0f);
        AddIcon(icons, { Kind::Sun, 0 }, eye + toSun * 80.0f, Kind::Sun,
                LightDisplayColor(scene.lights.lightColor[0], scene.lights.lightColor[1], scene.lights.lightColor[2]),
                !scene.lights.sunEnabled);
        icons.back().fixedSize = true;
    }
    for (int i = 0; i < scene.lights.numLights; ++i)
    {
        const auto& light = scene.lights.lights[i];
        AddIcon(icons, { Kind::PointLight, i }, Load3(light.position), Kind::PointLight,
                LightDisplayColor(light.color.x, light.color.y, light.color.z),
                !IsEntityVisible(scene, { Kind::PointLight, i }));
    }
    for (int i = 0; i < static_cast<int>(scene.spotLights.size()); ++i)
    {
        const auto& light = scene.spotLights[i];
        AddIcon(icons, { Kind::SpotLight, i }, Load3(light.position), Kind::SpotLight,
                LightDisplayColor(light.color.x, light.color.y, light.color.z),
                !IsEntityVisible(scene, { Kind::SpotLight, i }));
    }
    for (int i = 0; i < static_cast<int>(scene.particleSystems.size()); ++i)
        if (scene.particleSystems[i])
            AddIcon(icons, { Kind::Emitter, i }, Load3(scene.particleSystems[i]->config.position), Kind::Emitter,
                    Widgets::KindColor(Kind::Emitter), !IsEntityVisible(scene, { Kind::Emitter, i }));
    const auto& probes = scene.ReflectionProbeDescs();
    for (int i = 0; i < static_cast<int>(probes.size()); ++i)
        AddIcon(icons, { Kind::ReflectionProbe, i }, Load3(probes[i].position), Kind::ReflectionProbe,
                Widgets::KindColor(Kind::ReflectionProbe), i >= static_cast<int>(SE::k_maxReflectionProbes));
    for (int i = 0; i < static_cast<int>(scene.emptyEntities.size()); ++i)
        if (scene.emptyEntities[i].transform)
            AddIcon(icons, { Kind::Empty, i }, TransformPosition(*scene.emptyEntities[i].transform), Kind::Empty,
                    Widgets::KindColor(Kind::Empty), false);
    for (int i = 0; i < static_cast<int>(scene.decals.size()); ++i)
        if (scene.decals[i].transform)
            AddIcon(icons, { Kind::Decal, i }, TransformPosition(*scene.decals[i].transform), Kind::Decal,
                    Widgets::KindColor(Kind::Decal), !IsEntityVisible(scene, { Kind::Decal, i }));
    for (int i = 0; i < static_cast<int>(scene.actors.size()); ++i)
    {
        const auto& actor = scene.actors[i];
        if (actor.transform && !HasMeshPart(actor))
            AddIcon(icons, { Kind::Actor, i }, TransformPosition(*actor.transform), Kind::Actor,
                    Widgets::KindColor(Kind::Actor), !actor.entity || !actor.entity->active);
    }
    if (show.characterSpawn)
    {
        Icon marker;
        XMStoreFloat3(&marker.position, Load3(scene.currentDesc.physics.characterSpawn) +
                                        XMVectorSet(0.0f, (std::max)(scene.cc.height, 0.1f) * 0.5f, 0.0f, 0.0f));
        marker.glyph = ICON_MD_PERSON;
        marker.color = k_spawnColor;
        icons.push_back(marker);
    }
}

} // namespace

ViewportIconHit DrawViewportIcons(SE::SceneRuntime& scene, const SelectionSet& selection,
                                  const ShowFlags& show, ImVec2 imageMin, ImVec2 imageMax)
{
    ViewportIconHit hit;
    const float width = imageMax.x - imageMin.x, height = imageMax.y - imageMin.y;
    if (!show.icons || !scene.HasScene() || width < 1.0f || height < 1.0f)
        return hit;

    const View view = MakeView(*scene.camera, width, height);
    static std::vector<Icon> icons; // reused: no per-frame allocation once warm
    icons.clear();
    CollectIcons(icons, scene, show);

    const float focalPixels = height / (2.0f * view.tanHalfFov);
    const ImVec2 mouse = ImGui::GetMousePos();
    const bool mouseInImage = mouse.x >= imageMin.x && mouse.y >= imageMin.y && mouse.x < imageMax.x &&
                              mouse.y < imageMax.y && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    const Icon* hovered = nullptr;
    float hoveredDistanceSq = FLT_MAX;

    size_t visibleCount = 0;
    for (Icon& icon : icons)
    {
        const XMVECTOR position = Load3(icon.position);
        const XMVECTOR clip = XMVector4Transform(position, view.viewProj);
        const float clipW = XMVectorGetW(clip);
        if (clipW <= 1e-5f || XMVectorGetZ(clip) > clipW) // nearer than the near plane
            continue;
        icon.screen = { imageMin.x + (XMVectorGetX(clip) / clipW * 0.5f + 0.5f) * width,
                        imageMin.y + (-XMVectorGetY(clip) / clipW * 0.5f + 0.5f) * height };
        icon.distance = XMVectorGetX(XMVector3Length(position - view.eye));
        const bool selected = icon.entity.kind != Kind::None && selection.Contains(icon.entity);
        if (icon.fixedSize)
            icon.radius = 13.0f;
        else
        {
            const float pixels = view.ortho ? k_iconWorldRadius * height / view.orthoHeight
                                             : k_iconWorldRadius * focalPixels / (std::max)(ViewDepth(view, position), 1e-3f);
            icon.radius = std::clamp(pixels, k_iconMinRadius, k_iconMaxRadius);
        }
        icon.alpha = 1.0f;
        if (!icon.fixedSize && !view.ortho && !selected)
            icon.alpha = 1.0f - std::clamp((icon.distance - k_iconFadeStart) / (k_iconFadeEnd - k_iconFadeStart),
                                           0.0f, 1.0f);
        if (icon.alpha < 0.02f)
            continue;
        if (icon.screen.x < imageMin.x - icon.radius || icon.screen.x > imageMax.x + icon.radius ||
            icon.screen.y < imageMin.y - icon.radius || icon.screen.y > imageMax.y + icon.radius)
            continue;
        icons[visibleCount++] = icon;
    }
    icons.resize(visibleCount);

    for (const Icon& icon : icons)
    {
        if (!mouseInImage || icon.entity.kind == Kind::None)
            continue;
        const float dx = mouse.x - icon.screen.x, dy = mouse.y - icon.screen.y;
        const float distanceSq = dx * dx + dy * dy;
        if (distanceSq > icon.radius * icon.radius)
            continue;
        if (!hovered || distanceSq < hoveredDistanceSq - 1.0f ||
            (distanceSq <= hoveredDistanceSq + 1.0f && icon.distance < hovered->distance))
        {
            hovered = &icon;
            hoveredDistanceSq = distanceSq;
        }
    }
    if (hovered)
        hit.hovered = hovered->entity;

    // Far icons first so nearer ones draw on top.
    std::sort(icons.begin(), icons.end(), [](const Icon& a, const Icon& b) { return a.distance > b.distance; });

    const Selection primary = selection.Primary();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    dl->PushClipRect(imageMin, imageMax, true);
    for (const Icon& icon : icons)
    {
        const bool isHovered = icon.entity.kind != Kind::None && icon.entity == hit.hovered;
        const bool selected = icon.entity.kind != Kind::None && selection.Contains(icon.entity);
        const float alpha = icon.alpha * (icon.dimmed && !selected && !isHovered ? 0.45f : 1.0f);
        const float r = icon.radius;
        dl->AddCircleFilled(icon.screen, r, ScaleAlpha(isHovered ? IM_COL32(55, 55, 60, 230)
                                                                 : IM_COL32(18, 18, 20, 190), alpha));
        if (selected)
            dl->AddCircle(icon.screen, r + 1.5f, Widgets::k_selectionColor, 0, icon.entity == primary ? 3.0f : 2.0f);
        else
            dl->AddCircle(icon.screen, r, ScaleAlpha(icon.color, 0.55f * alpha), 0, 1.0f);
        if (isHovered)
            dl->AddCircle(icon.screen, r + (selected ? 4.0f : 1.5f), IM_COL32(255, 255, 255, 220), 0, 1.5f);

        const float fontSize = r * 1.25f;
        const ImVec2 glyphSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, icon.glyph);
        const ImU32 glyphColor = icon.dimmed ? ScaleAlpha(Mix(icon.color, IM_COL32(128, 128, 128, 255), 0.6f), alpha)
                                             : ScaleAlpha(icon.color, alpha);
        dl->AddText(font, fontSize, { icon.screen.x - glyphSize.x * 0.5f, icon.screen.y - glyphSize.y * 0.5f },
                    glyphColor, icon.glyph);
    }
    dl->PopClipRect();
    return hit;
}

} // namespace Editor
