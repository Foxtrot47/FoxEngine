#pragma once
#include <atomic>
#include <string>
#include <vector>
#include "Sector4.h"
#include "Engine/Physics/Surface.h"

namespace SE {
struct VehicleDesc;
}

namespace Sector4 {

// What a car can do, measured by driving its own physics (Vehicle on a flat
// default-surface floor): the quasi-steady limits a racing line's speed
// profile is planned against. The AI never gets more grip than this; the
// driver (M80) only approaches it.
struct VehicleEnvelope
{
    static constexpr int k_version = 6;
    static constexpr float k_speedStep = 2.5f; // m/s between curve samples

    // Per speed sample i (speed i * k_speedStep), flat ground, at 1 g of load:
    std::vector<float> lateral; // m/s^2, peak steady-state cornering acceleration
    std::vector<float> accel;   // m/s^2, full throttle forward acceleration (drag, shifts included)
    std::vector<float> brake;   // m/s^2, full brake deceleration (drag included), positive
    std::vector<float> coast;   // m/s^2, deceleration lifted off (drag, rolling, engine braking), positive
    float topSpeed = 0.0f;      // m/s on the flat
    // Mechanical grip at a normal load of f g is MechanicalLateral() x f^loadExponent
    // (measured on the slowest skidpad with the car pressed down to 1.5 g).
    float loadExponent = 1.0f;
    // Induced cornering drag per unit lateral acceleration at peak cornering
    // (sum |Fy_i| sin|alpha_i| / (m ay), measured on the skidpads): at lateral
    // utilization r = |ay|/cap, cornering drag is |ay| x r x cornerDrag.
    float cornerDrag = 0.0f;

    // Footprint, from the definition (m).
    float halfTrack = 0.8f;     // centreline to a wheel centre
    float tireHalfWidth = 0.15f;
    float halfWidth = 1.0f;     // centreline to the widest hull point
    float length = 4.5f;

    float Lateral(float speed) const { return Curve(lateral, speed); }
    float Accel(float speed) const { return Curve(accel, speed); }
    float Brake(float speed) const { return Curve(brake, speed); }
    float Coast(float speed) const { return Curve(coast, speed); }
    // The part of the limit that does not come from downforce (the lowest
    // measured speed's), which scales with the normal load over crests and dips.
    float MechanicalLateral() const { return lateral.empty() ? 0.0f : lateral.front(); }
    float MechanicalBrake() const { return brake.empty() ? 0.0f : brake.front(); }
    // Drive acceleration the tires transmit, as a share of the lateral limit:
    // the best low-speed launch over the lateral limit there (the launch is
    // traction-limited; higher up the engine is).
    float TractionShare() const;
    bool Valid() const
    {
        return lateral.size() >= 2 && accel.size() == lateral.size() && brake.size() == lateral.size() &&
               coast.size() == lateral.size();
    }

    static float Curve(const std::vector<float>& curve, float speed);
};

// How a car takes a kerb, from crossing it in simulation.
enum class KerbUse : uint8_t
{
    Ride,  // rides it like the road: the line may put two wheels on it
    Touch, // unsettles the car: the line only clips its inner edge
    Avoid, // throws the car: the line keeps off it
};
const char* KerbUseName(KerbUse use);

struct KerbResponse
{
    float maxLoadRatio = 0.0f; // highest wheel load over its static load
    float loadShake = 0.0f;    // mean step-to-step load change of the wheels on the kerb, N
    float airborne = 0.0f;     // s with a wheel off the ground
    float maxYawRate = 0.0f;   // rad/s
    // Mean cornering grip of the wheels on the kerb (peak lateral force at
    // their load x surface grip; 0 off the ground) over the same on the road.
    float gripRatio = 1.0f;
    KerbUse use = KerbUse::Ride;
};

// Measures the car's envelope (a few minutes of simulated driving; seconds of
// CPU). Thread-safe: it builds its own physics world. False when cancelled.
bool MeasureVehicleEnvelope(const VehicleDesc& desc, VehicleEnvelope& out, std::string* error = nullptr,
                            const std::atomic<bool>* cancel = nullptr);

// The car crosses a kerb band at a shallow angle with its left wheels: height
// above the road (sloped 0.1 m edges), width, and the surface's properties
// (grip, procedural bumps). Thread-safe.
KerbResponse AssessKerb(const VehicleDesc& desc, const SurfaceProperties& kerb, float height, float width);
KerbUse ClassifyKerb(const KerbResponse& response);

void SaveVehicleEnvelope(const std::string& path, const VehicleEnvelope& envelope, const std::string& key);
// False when the file is missing, unreadable or was written for another key.
bool LoadVehicleEnvelope(const std::string& path, const std::string& key, VehicleEnvelope& out);

// Content key of a vehicle definition: its JSON and the layout, tires and
// aero files it names, with the envelope version.
std::string VehicleDefinitionKey(const std::string& vehiclePath);

} // namespace Sector4
