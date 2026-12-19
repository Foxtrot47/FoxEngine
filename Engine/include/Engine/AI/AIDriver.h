#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "Engine/Physics/Vehicle/Vehicle.h"

namespace SE {

class TrackNav;
struct RacingLine;
struct RacingLineSet;

// How an AI driver drives.
struct DriverProfile
{
    std::string line = "optimal"; // racing line followed (optimal, geometric, tight)
    float grip = 0.98f;           // share of the car's cornering grip used (the line was planned at 1)
    float braking = 0.95f;        // share of the car's braking its braking points are planned with
    float steerRate = 2.5f;       // steering speed, full lock per second
};

enum class DriverStatus : uint8_t
{
    Waiting, // no racing lines yet: holds the brakes
    Driving,
    Stuck,   // has not moved for a while or lies on its side: out of the session (no recovery)
};
const char* DriverStatusName(DriverStatus status);

struct DriverState
{
    DriverStatus status = DriverStatus::Waiting;
    float s = 0.0f;           // m along the main loop
    float lateral = 0.0f;     // m right of the centreline
    float lineError = 0.0f;   // m right of the line
    float targetSpeed = 0.0f; // m/s the pedals aim for now
    int laps = 0;             // timed laps completed
    float lapTime = 0.0f;     // s into the current timed lap (0 on the out lap)
    float lastLap = 0.0f;     // s, 0 until a timed lap is completed
    float bestLap = 0.0f;
    bool timing = false;      // past the start line once: the current lap is timed
};

// A driver that follows one of the car's racing lines at the limit the line
// was planned for. It sees the car only as a driver would: the chassis' motion,
// the steering and the front tires' slip, and drives only through the pedals
// and the steering (VehicleInput).
//
// Steering: pure pursuit of a point on the line ahead (0.45 s, 7..35 m), along
// the car's velocity rather than its heading, gives the path curvature; a yaw
// rate loop turns it into a steering angle (feed-forward wheelbase x
// curvature, proportional and integral on the yaw-rate error, so the car is
// caught when the rear steps out); the angle is held where the front tires
// reach their peak slip angle: steering more would lose grip, not gain it.
//
// Pedals: the driver's own speed profile of its line (the planner's model:
// curvature, friction ellipse, banking, crests) with `grip` x the car's
// cornering grip and `braking` x its braking gives the speed to aim for 0.05 s
// ahead; the pedal mapping is feed-forward from the envelope (full throttle
// acceleration, coast-down and full braking at the current speed) plus
// feedback on the speed error.
class AIDriver final : public VehicleController
{
public:
    AIDriver(std::shared_ptr<const TrackNav> track, const DriverProfile& profile);

    // The car's racing lines on the track (null: waits on the brakes).
    void SetLines(std::shared_ptr<const RacingLineSet> lines);
    bool HasLines() const { return m_lines != nullptr; }
    void SetProfile(const DriverProfile& profile);
    const DriverProfile& Profile() const { return m_profile; }
    const DriverState& State() const { return m_state; }

    void Drive(const Vehicle& vehicle, const PhysicsWorld& world, float dt, VehicleInput& input) override;

private:
    void SelectLine();
    float StationValue(const std::vector<float>& values, float s) const; // interpolated per-station value
    float TargetSpeed(float s) const { return StationValue(m_speeds, s); }
    float LineCurvature(float s) const { return StationValue(m_curvature, s); }
    void UpdateLap(float s, float dt);

    std::shared_ptr<const TrackNav> m_track;
    std::shared_ptr<const RacingLineSet> m_lines;
    const RacingLine* m_line = nullptr;
    DriverProfile m_profile;
    DriverState m_state;

    int m_hint = -1;
    float m_steer = 0.0f;       // input -1..1
    float m_yawIntegral = 0.0f; // rad/s * s
    float m_speedIntegral = 0.0f;
    float m_stillTime = 0.0f;
    float m_upsetTime = 0.0f;
    bool m_located = false;
    std::vector<float> m_speeds;    // the driver's speed profile of its line, per main station
    std::vector<float> m_curvature; // the line's curvature (1/m, + = right), per main station
};

} // namespace SE
