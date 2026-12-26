#pragma once
#include <array>
#include <string>
#include <utility>
#include <vector>
#include <DirectXMath.h>
#include "Engine/Physics/Vehicle/AeroModel.h"
#include "Engine/Physics/Vehicle/TireModel.h"

namespace SE {

// Physical definition of a wheeled vehicle. Vehicle space is the engine's
// left-handed frame: +X right, +Y up, +Z forward, origin on the ground plane
// at the car's centerline (as authored in layout.json).
struct VehicleDesc
{
    enum WheelIndex { FrontLeft = 0, FrontRight = 1, RearLeft = 2, RearRight = 3, WheelCount = 4 };

    struct Chassis
    {
        float             mass = 1450.0f;            // kg, sprung + unsprung
        DirectX::XMFLOAT3 centerOfMass = {};         // vehicle space
        DirectX::XMFLOAT3 inertia = { 2000.0f, 2100.0f, 550.0f }; // pitch (X), yaw (Y), roll (Z), kg*m^2
        std::vector<DirectX::XMFLOAT3> hullPoints;   // collision hull, vehicle space
    };

    struct Wheel
    {
        DirectX::XMFLOAT3 center = {}; // static (design load) position, vehicle space
        float radius = 0.35f;          // loaded at the static corner weight
        float width  = 0.3f;           // tire section width
    };

    struct Suspension
    {
        float springRate      = 60000.0f; // wheel rate, N/m
        float bumpDamping     = 3000.0f;  // N/(m/s), compression below bumpKnee
        float reboundDamping  = 6000.0f;  // N/(m/s), extension below reboundKnee
        float fastBumpDamping    = -1.0f; // N/(m/s) above bumpKnee (< 0 = linear)
        float fastReboundDamping = -1.0f; // N/(m/s) above reboundKnee (< 0 = linear)
        float bumpKnee        = 0.06f;    // m/s wheel velocity, slow -> fast bump
        float reboundKnee     = 0.06f;    // m/s wheel velocity, slow -> fast rebound
        float bumpTravel      = 0.06f;    // m of compression above the design position
        float droopTravel     = 0.08f;    // m of extension below it
        float bumpStopRate    = 400000.0f; // N/m once compression exceeds bumpTravel
        float antiRollRate    = 30000.0f; // N per m of left/right compression difference
        float rollCenterHeight = 0.05f;   // m above the contact patch where tire forces act
        // Third-spring bump stop (LMU's packers): holds the axle once both wheels have
        // compressed this far past the design position on average, so roll does not reach it.
        float heaveStopGap     = -1.0f;   // m (< 0 = none)
        float heaveStopRate    = 1500000.0f; // N/m per wheel past the gap
    };

    struct Axle
    {
        Suspension suspension;
        TireParams tire;                  // tires.json "front"/"rear"
        float relaxationLengthLat = 0.45f; // m
        float camberDeg        = 0.0f;    // setup camber, < 0 = top leaning inward
        float wheelInertia     = 1.2f;    // spin inertia per wheel incl. disc, kg*m^2
        float unsprungMass     = 40.0f;   // per corner (wheel, tire, upright, brake, half the links), kg
        float maxBrakeTorque   = 2500.0f; // per wheel at full pedal, N*m
        float handbrakeTorque  = 0.0f;    // per wheel
        float maxSteerAngleDeg = 0.0f;    // road-wheel angle at full lock (0 = not steered)
        float ackermann        = 1.0f;    // 0 = parallel steer, 1 = full Ackermann
        bool  driven           = false;
    };

    struct Engine
    {
        std::vector<std::pair<float, float>> torqueCurve; // (rpm, N*m) at full throttle
        float idleRpm      = 1000.0f;
        float limiterRpm   = 9000.0f;
        float inertia      = 0.15f;  // crank + flywheel, kg*m^2
        float frictionTorque  = 20.0f; // N*m at zero speed (closed throttle)
        float frictionPerRad  = 0.06f; // N*m per rad/s (engine braking grows with rpm)
    };

    struct Gearbox
    {
        std::vector<float> ratios;   // forward gears, 1st first
        float reverseRatio = 3.4f;
        float finalDrive   = 4.0f;
        float efficiency   = 0.92f;
        float shiftTime    = 0.10f;  // s of torque interruption
        float clutchMaxTorque = 900.0f; // N*m at the crank
        float autoUpshiftRpm   = 8800.0f;
        float autoDownshiftRpm = 4500.0f;
    };

    struct Differential
    {
        float preload    = 50.0f; // N*m locking torque at zero input
        float powerLock  = 0.3f;  // extra locking torque per N*m of drive input
        float coastLock  = 0.2f;  // ... per N*m of braking (overrun) input
    };

    struct SteeringWheel
    {
        DirectX::XMFLOAT3 position    = {};                   // pivot in vehicle space
        DirectX::XMFLOAT3 axis        = { 0.0f, 0.0f, 1.0f }; // column axis in vehicle space (+Z forward)
        float             maxAngleDeg = 270.0f;               // wheel angle at full steer (+/- 1)
    };

    std::string   name;
    Chassis       chassis;
    AeroParams    aero;
    std::array<Wheel, WheelCount> wheels;
    Axle          front;
    Axle          rear;
    Engine        engine;
    Gearbox       gearbox;
    Differential  differential;
    SteeringWheel steeringWheel;

    const Axle& AxleOf(int wheel) const { return wheel < RearLeft ? front : rear; }
};

// Loads the physics part of a vehicle definition (JSON); the "visual" block
// belongs to the scene layer. Geometry (wheel placement, hull), tires and aero
// come from the "layout", "tires" and "aero" files referenced relative to the
// definition.
bool LoadVehicleDesc(const std::string& path, VehicleDesc& out, std::string* error = nullptr);

} // namespace SE
