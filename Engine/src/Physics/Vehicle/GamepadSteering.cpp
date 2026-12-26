#include "Engine/Physics/Vehicle/GamepadSteering.h"

#include <algorithm>
#include <cmath>

namespace SE {

namespace {

// Le Mans Ultimate's gamepad.json options.
constexpr float k_sensitivity     = 0.1f;   // 0 = quadratic stick response, 1 = linear
constexpr float k_steeringRate    = 0.095f;
constexpr float k_returnRateScale = 1.45f;  // faster while the wheels return to straight
constexpr float k_snap            = 0.9f;
constexpr float k_slipAngle       = 4.5f / 57.29578f; // rad, "Combined Slip Angle Target"

// Lateral acceleration over which steering past the slide is taken away.
constexpr float k_slideAccelStart = 0.2f; // m/s^2
constexpr float k_slideAccelRange = 3.8f; // m/s^2

float Saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }

} // namespace

void GamepadSteering::FilterStick(float stick, float dt)
{
    const float x = (std::min)(fabsf(stick), 1.0f);
    const float curved = x * x + k_sensitivity * (x - x * x);
    const float delta = copysignf(curved * curved, stick) - m_stick;
    if (delta == 0.0f)
        return;
    const bool returning = (m_center - m_stick) * delta > 0.0f;
    const float rate = (k_steeringRate * 7.0f + 2.0f) * (returning ? k_returnRateScale : 1.0f);
    const float step = (delta + copysignf(k_snap * 0.4f, delta)) * rate * dt;
    m_stick += fabsf(step) < fabsf(delta) ? step : delta;
}

float GamepadSteering::Step(const GamepadSteeringInput& in, float dt)
{
    FilterStick(in.stick, dt);

    // Everything below is a share of full lock.
    const float perRad = 1.0f / in.maxSteerAngle;
    const float slip = k_slipAngle * perRad;
    const float corner = atanf(in.maxLateralAcceleration * in.trackWidth /
                               (std::max)(in.speed * in.speed, 0.01f)) * perRad;
    // Straight along the car's direction of travel.
    const float travel = in.speed < 1.0f ? 0.0f
        : std::clamp(asinf(std::clamp(in.lateralVelocity / in.speed, -1.0f, 1.0f)) * perRad, -1.0f, 1.0f);

    const float slideRight = std::clamp(travel + slip, 0.0f, 1.0f);
    const float slideLeft  = std::clamp(travel - slip, -1.0f, 0.0f);
    float right = (std::max)(slideRight,
        std::clamp(corner + slip + (std::min)(travel, 0.0f), 0.1f * slip, 1.0f));
    float left = (std::min)(slideLeft,
        std::clamp((std::max)(travel, 0.0f) - corner - slip, -1.0f, -0.1f * slip));

    // Countersteering a sliding car stops one slip angle past its travel.
    const float accel = in.lateralAcceleration * Saturate((in.speed - 5.0f) * 0.1f);
    const float limitRight = Saturate(travel / slip * Saturate((-accel - k_slideAccelStart) / k_slideAccelRange));
    const float limitLeft  = Saturate(-travel / slip * Saturate((accel - k_slideAccelStart) / k_slideAccelRange));
    right += (slideRight - right) * limitRight;
    left  += (slideLeft - left) * limitLeft;

    const float rest = 0.5f * travel;
    if (rest > 0.0f)
        m_center = rest / right;
    else
        m_center = left < 0.0f ? -rest / left : 0.0f;
    return std::clamp(rest + fabsf(m_stick) * ((m_stick >= 0.0f ? right : left) - rest), -1.0f, 1.0f);
}

} // namespace SE
