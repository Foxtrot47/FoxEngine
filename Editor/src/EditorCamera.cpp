#include "EditorCamera.h"
#include "Engine/Input/InputManager.h"
#include "Engine/Scene/Camera/CameraComponent.h"
#include <algorithm>
#include <cmath>

using namespace DirectX;
namespace Editor {
namespace {
constexpr float k_minDistance = 0.05f;
constexpr float k_maxDistance = 100000.0f;

bool PressedMouse(SE::InputManager& input)
{
    return input.IsKeyPressed(SE::Key::MouseLeft) || input.IsKeyPressed(SE::Key::MouseRight) ||
           input.IsKeyPressed(SE::Key::MouseMiddle);
}

float Axis(SE::InputManager& input, int positive, int negative)
{
    return static_cast<float>(input.IsKeyDown(positive)) - static_cast<float>(input.IsKeyDown(negative));
}
}

void EditorCamera::CancelDrag()
{
    if (m_flyInput)
        m_flyInput->SetCursorCaptured(false); // the cursor reappears where the drag began
    m_flyInput = nullptr;
    m_drag = DragMode::None;
}

void EditorCamera::SyncFromCamera(const SE::CameraComponent& cam)
{
    CancelDrag();
    m_viewMode = ViewMode::Perspective;
    m_haveOrthoExtent = false;
    m_eye = cam.eye;
    const XMVECTOR delta = XMLoadFloat3(&cam.target) - XMLoadFloat3(&cam.eye);
    const float length = XMVectorGetX(XMVector3Length(delta));
    if (length < 1e-4f) return;
    const XMVECTOR dir = delta / length;
    m_yawDeg = XMConvertToDegrees(atan2f(XMVectorGetX(dir), XMVectorGetZ(dir)));
    m_pitchDeg = XMConvertToDegrees(asinf(std::clamp(XMVectorGetY(dir), -1.0f, 1.0f)));
    orbitDistance = (std::max)(length, k_minDistance);
}

void EditorCamera::SetViewMode(ViewMode mode, SE::CameraComponent& cam)
{
    CancelDrag();
    // Only initialize the ortho extent once. Changing view or returning from
    // perspective must not throw away the user's orthographic zoom.
    if (mode != ViewMode::Perspective && !m_haveOrthoExtent)
    {
        cam.orthoHeight = std::clamp(2.0f * orbitDistance *
            tanf(XMConvertToRadians(cam.fovDeg) * 0.5f), k_minDistance, k_maxDistance);
        m_haveOrthoExtent = true;
    }
    struct Angles { ViewMode mode; float yaw; float pitch; };
    static constexpr Angles presets[] = {
        { ViewMode::Isometric, 45.0f, -35.2643897f },
        { ViewMode::Top, 0.0f, -90.0f }, { ViewMode::Bottom, 0.0f, 90.0f },
        { ViewMode::Front, 0.0f, 0.0f }, { ViewMode::Back, 180.0f, 0.0f },
        { ViewMode::Left, 90.0f, 0.0f }, { ViewMode::Right, -90.0f, 0.0f }
    };
    for (const auto& preset : presets)
    {
        if (preset.mode != mode) continue;
        m_yawDeg = preset.yaw;
        m_pitchDeg = preset.pitch;
        break;
    }
    m_viewMode = mode;
    WriteCamera(cam);
}

void EditorCamera::FocusOn(const XMFLOAT3& center, float radius, SE::CameraComponent& cam, float aspect)
{
    radius = (std::max)(radius, 0.01f);
    aspect = (std::max)(aspect, 0.01f);
    const float halfFovY = XMConvertToRadians(cam.fovDeg) * 0.5f;
    const float halfFovX = atanf(tanf(halfFovY) * aspect);
    orbitDistance = radius * 1.1f / sinf((std::min)(halfFovX, halfFovY));
    orbitDistance = (std::max)(orbitDistance, radius + cam.nearZ);
    if (cam.orthographic)
    {
        cam.orthoHeight = 2.2f * radius / (std::min)(aspect, 1.0f);
        m_haveOrthoExtent = true;
    }
    XMStoreFloat3(&m_eye, XMLoadFloat3(&center) - Forward() * orbitDistance);
    WriteCamera(cam);
}

XMVECTOR EditorCamera::Forward() const
{
    const float yaw = XMConvertToRadians(m_yawDeg);
    const float pitch = XMConvertToRadians(m_pitchDeg);
    if (m_pitchDeg == 90.0f) return XMVectorSet(0, 1, 0, 0);
    if (m_pitchDeg == -90.0f) return XMVectorSet(0, -1, 0, 0);
    return XMVectorSet(sinf(yaw) * cosf(pitch), sinf(pitch), cosf(yaw) * cosf(pitch), 0);
}

XMVECTOR EditorCamera::Right() const
{
    const float yaw = XMConvertToRadians(m_yawDeg);
    return XMVectorSet(cosf(yaw), 0, -sinf(yaw), 0);
}

XMVECTOR EditorCamera::Up() const { return XMVector3Normalize(XMVector3Cross(Forward(), Right())); }

void EditorCamera::WriteCamera(SE::CameraComponent& cam) const
{
    cam.eye = m_eye;
    XMStoreFloat3(&cam.target, XMLoadFloat3(&m_eye) + Forward());
    XMStoreFloat3(&cam.up, Up()); // defined even when looking exactly along world Y
    cam.orthographic = m_viewMode != ViewMode::Perspective;
}

EditorCamera::DragMode EditorCamera::PickDrag(SE::InputManager& input, bool ortho) const
{
    const bool left = input.IsKeyDown(SE::Key::MouseLeft);
    const bool right = input.IsKeyDown(SE::Key::MouseRight);
    if (left && right) return ortho ? DragMode::Dolly : DragMode::Pan;
    if (input.IsKeyDown(SE::Key::MouseMiddle)) return DragMode::Pan;
    return PickSingleButtonDrag(input, ortho);
}

EditorCamera::DragMode EditorCamera::PickSingleButtonDrag(SE::InputManager& input, bool ortho) const
{
    const bool left = input.IsKeyDown(SE::Key::MouseLeft);
    const bool right = input.IsKeyDown(SE::Key::MouseRight);
    const bool alt = input.IsKeyDown(SE::Key::Alt);
    // Ctrl+Alt+LMB is the perspective marquee selection and a plain LMB drag
    // in orthographic views is the ortho marquee: neither navigates.
    if (left && alt && input.IsKeyDown(SE::Key::Ctrl)) return DragMode::None;
    if (alt)
    {
        if (left) return DragMode::Orbit;
        if (right) return DragMode::Dolly;
    }
    if (right) return ortho ? DragMode::Pan : DragMode::Fly;
    if (left && !ortho) return DragMode::Walk;
    return DragMode::None;
}

void EditorCamera::SetDragMode(DragMode mode, SE::InputManager& input)
{
    if (mode == m_drag) return;
    CancelDrag();
    m_drag = mode;
    if (mode != DragMode::Fly) return;
    m_flyInput = &input;
    input.SetCursorCaptured(true);
}

void EditorCamera::UpdateDragMode(SE::InputManager& input, bool hovered, bool ortho)
{
    if (!input.HasFocus())
    {
        CancelDrag();
        return;
    }
    if (!IsNavigating() && !(hovered && PressedMouse(input))) return;
    // Re-evaluate chords during a drag; adding/removing LMB from RMB must
    // switch pan/zoom immediately, not wait for every button to be released.
    SetDragMode(PickDrag(input, ortho), input);
}

void EditorCamera::Update(float dt, SE::InputManager& input, SE::CameraComponent& cam,
                          bool hovered, float viewportHeight)
{
    const DragMode previous = m_drag;
    UpdateDragMode(input, hovered, cam.orthographic);
    // Movement accumulated before a press belongs to cursor positioning, not
    // navigation. Also discard the transition frame when changing mouse chords.
    const float dx = previous == m_drag ? static_cast<float>(input.GetMouseDeltaX()) : 0.0f;
    const float dy = previous == m_drag ? static_cast<float>(input.GetMouseDeltaY()) : 0.0f;
    switch (m_drag)
    {
    case DragMode::Fly: UpdateFly(dx, dy, dt, input, cam); break;
    case DragMode::Walk: UpdateWalk(dx, dy); break;
    case DragMode::Orbit: UpdateOrbit(dx, dy); break;
    case DragMode::Dolly: Zoom((dx - dy) * 0.03f, cam); break;
    case DragMode::Pan: Pan(dx, dy, viewportHeight, cam); break;
    case DragMode::None:
        if (hovered) Zoom(static_cast<float>(input.GetMouseWheelDelta()), cam);
        break;
    }
    WriteCamera(cam);
}

void EditorCamera::MoveFly(float dt, SE::InputManager& input)
{
    float forward = Axis(input, 'W', 'S') + Axis(input, SE::Key::Up, SE::Key::Down) + Axis(input, SE::Key::Numpad8, SE::Key::Numpad2);
    float right = Axis(input, 'D', 'A') + Axis(input, SE::Key::Right, SE::Key::Left) + Axis(input, SE::Key::Numpad6, SE::Key::Numpad4);
    float up = Axis(input, 'E', 'Q') + Axis(input, SE::Key::PageUp, SE::Key::PageDown) + Axis(input, SE::Key::Numpad9, SE::Key::Numpad7);
    const XMVECTOR movement = Forward() * std::clamp(forward, -1.0f, 1.0f) +
        Right() * std::clamp(right, -1.0f, 1.0f) + XMVectorSet(0, 1, 0, 0) * std::clamp(up, -1.0f, 1.0f) +
        Up() * Axis(input, 'R', 'F');
    const float speed = moveSpeed * (input.IsKeyDown(SE::Key::Shift) ? 3.0f : 1.0f);
    XMStoreFloat3(&m_eye, XMLoadFloat3(&m_eye) + movement * speed * dt);
}

void EditorCamera::UpdateFly(float dx, float dy, float dt, SE::InputManager& input, SE::CameraComponent& cam)
{
    m_yawDeg += dx * sensitivity;
    m_pitchDeg = std::clamp(m_pitchDeg - dy * sensitivity, -89.0f, 89.0f);
    moveSpeed = std::clamp(moveSpeed * powf(1.2f, static_cast<float>(input.GetMouseWheelDelta())), 0.2f, 400.0f);
    cam.fovDeg = std::clamp(cam.fovDeg + Axis(input, 'Z', 'C') * dt * 30.0f, 20.0f, 120.0f);
    MoveFly(dt, input);
}

void EditorCamera::UpdateOrbit(float dx, float dy)
{
    if (dx == 0 && dy == 0) return;
    const XMVECTOR pivot = XMLoadFloat3(&m_eye) + Forward() * orbitDistance;
    m_yawDeg += dx * sensitivity;
    m_pitchDeg = std::clamp(m_pitchDeg - dy * sensitivity, -89.0f, 89.0f);
    XMStoreFloat3(&m_eye, pivot - Forward() * orbitDistance);
    if (m_viewMode != ViewMode::Perspective) m_viewMode = ViewMode::Orthographic;
}

void EditorCamera::UpdateWalk(float dx, float dy)
{
    m_yawDeg += dx * sensitivity;
    const float yaw = XMConvertToRadians(m_yawDeg);
    const XMVECTOR planarForward = XMVectorSet(sinf(yaw), 0, cosf(yaw), 0);
    XMStoreFloat3(&m_eye, XMLoadFloat3(&m_eye) - planarForward * dy * moveSpeed * 0.01f);
}

void EditorCamera::Pan(float dx, float dy, float viewportHeight, SE::CameraComponent& cam)
{
    const float extent = cam.orthographic ? cam.orthoHeight :
        2.0f * orbitDistance * tanf(XMConvertToRadians(cam.fovDeg) * 0.5f);
    const float scale = extent / (std::max)(viewportHeight, 1.0f);
    XMStoreFloat3(&m_eye, XMLoadFloat3(&m_eye) - Right() * dx * scale + Up() * dy * scale);
    WriteCamera(cam);
}

void EditorCamera::Zoom(float amount, SE::CameraComponent& cam)
{
    if (amount == 0.0f) return;
    const float factor = powf(1.2f, -std::clamp(amount, -50.0f, 50.0f));
    if (cam.orthographic)
    {
        cam.orthoHeight = std::clamp(cam.orthoHeight * factor, k_minDistance, k_maxDistance);
        m_haveOrthoExtent = true;
        return;
    }
    const float previous = orbitDistance;
    orbitDistance = std::clamp(previous * factor, k_minDistance, k_maxDistance);
    XMStoreFloat3(&m_eye, XMLoadFloat3(&m_eye) + Forward() * (previous - orbitDistance));
    WriteCamera(cam);
}
} // namespace Editor
