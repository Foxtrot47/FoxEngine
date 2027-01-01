#pragma once
#include <cstdint>
#include <memory>
#include <vector>
#include "Sector4.h"

namespace SE {
class PhysicsWorld;
class Vehicle;
}

namespace Sector4 {

class TrackNav;

// One car on the track as the other drivers see it, in the main loop's (s, n)
// coordinates. Footprint extents are relative to the car's s and lateral and
// already turned by its heading (a car sideways across the track is long in n).
struct TrafficCar
{
    const Vehicle* vehicle = nullptr;
    float s = 0.0f;            // m along the main loop
    float lateral = 0.0f;      // m right of the centreline
    float speed = 0.0f;        // m/s along the track (ds/dt; negative going backwards)
    float lateralSpeed = 0.0f; // m/s, + = moving right
    float acceleration = 0.0f; // m/s^2 along the track, smoothed
    float heading = 0.0f;      // rad, nose relative to the track's direction, + = right
    float front = 0.0f;        // m from s forward to its furthest point
    float rear = 0.0f;         // m from s back to its furthest point (positive)
    float left = 0.0f;         // m from lateral leftward (positive)
    float right = 0.0f;        // m from lateral rightward
};

// Every car on a track, refreshed once per physics step on first use (all step
// listeners run before the simulation moves, so the snapshot is the same for
// every driver that step). Owned by the scene; drivers share it.
class Traffic
{
public:
    explicit Traffic(std::shared_ptr<const TrackNav> track);

    // The cars to track; cars already known keep their smoothing state.
    void SetVehicles(const std::vector<const Vehicle*>& vehicles);
    // Recomputes the snapshot unless it is already from this physics step.
    void Update(const PhysicsWorld& world, float dt);
    const std::vector<TrafficCar>& Cars() const { return m_cars; }
    // The snapshot entry of `vehicle`, or null.
    const TrafficCar* Find(const Vehicle* vehicle) const;

private:
    struct Tracked
    {
        const Vehicle* vehicle = nullptr;
        int hint = -1;
        float speed = 0.0f;
        float acceleration = 0.0f;
        bool seen = false;
        // Hull extents in vehicle space (x right, z forward).
        float minX = -1.0f, maxX = 1.0f, minZ = -2.3f, maxZ = 2.3f;
    };

    std::shared_ptr<const TrackNav> m_track;
    std::vector<Tracked> m_tracked;
    std::vector<TrafficCar> m_cars;
    uint64_t m_step = ~0ull;
};

} // namespace Sector4
