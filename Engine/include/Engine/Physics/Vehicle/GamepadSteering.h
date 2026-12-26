#pragma once

namespace SE {

struct GamepadSteeringInput
{
    float stick = 0.0f;               // -1..1, + = right
    float speed = 0.0f;               // m/s, horizontal
    float lateralVelocity = 0.0f;     // m/s, chassis space, + = right
    float lateralAcceleration = 0.0f; // m/s^2, chassis space, + = right
    float maxLateralAcceleration = 0.0f; // m/s^2 the tires can carry now
    float maxSteerAngle = 0.0f;       // rad of road wheel at full lock
    float trackWidth = 0.0f;          // m
};

// Steers a car from a thumbstick the way Le Mans Ultimate does on a gamepad
// (decoded from its exe, at its default gamepad.json options). A stick cannot
// feel the tires, so it does not command the lock: full stick is the angle the
// corner needs plus a slip angle, within a window that follows the direction
// the car is really travelling, and a released stick steers halfway into a slide.
class GamepadSteering
{
public:
    // Returns the steering, -1..1 of full lock.
    float Step(const GamepadSteeringInput& input, float dt);
    void  Reset() { *this = {}; }

private:
    void FilterStick(float stick, float dt);

    float m_stick  = 0.0f; // filtered stick
    float m_center = 0.0f; // the filtered stick value that points the wheels straight ahead
};

} // namespace SE
