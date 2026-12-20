#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include "Engine/Physics/Vehicle/Vehicle.h"

namespace SE {

class TrackNav;
class Traffic;
struct TrafficCar;
struct RacingLine;
struct RacingLineSet;
struct TrackCorner;
struct SpeedProfileScale;

// Mistakes a driver makes at a corner (DriverProfile::mistakeRate, or queued
// with AIDriver::QueueMistake). Each acts through pedal, steering or line
// errors plus human reaction delay — physics decides the outcome.
enum class DriverMistake : uint8_t
{
    None,
    EarlyBrake,     // brakes too early / over-slows entry (clean time loss)
    MissedApex,     // drifts slightly wide of the apex (clean time loss, compromised exit)
    HesitantExit,   // coasts / delays full throttle on corner exit (clean time loss)
    LateBrake,      // misses the braking point: arrives hot, runs wide
    Wide,           // carries too much speed in without lifting, runs wide
    OverTrailBrake, // carries too much brake past turn-in -> rear wiggle / wide entry
    LiftOff,        // startled throttle lift under lateral load -> mid-corner speed loss / wiggle
    PowerOversteer, // stamps throttle early before unwinding lock -> exit slide/spin (gated by TC)
    OffLine,        // clips an inside kerb or dips outer wheels onto the exit verge/grass
    Count,
};
const char* DriverMistakeName(DriverMistake mistake);
DriverMistake DriverMistakeFromName(const std::string& name); // None when unknown

// Share of the car's cornering grip a driver uses per corner type (TrackCorner);
// below 1 it is weaker there. Chicane applies to corners in a chicane on top of their type.
struct CornerSkill
{
    float hairpin = 1.0f;
    float slow = 1.0f;
    float medium = 1.0f;
    float fast = 1.0f;
    float chicane = 1.0f;
    float For(const TrackCorner& corner) const;
};

// How an AI driver drives.
struct DriverProfile
{
    std::string line = "optimal"; // racing line followed (optimal, geometric, tight)
    float grip = 1.0f;            // share of the car's cornering grip used (the line was planned at 1)
    float braking = 1.0f;         // share of the car's braking its braking points are planned with (< 1: earlier)
    CornerSkill corners;          // grip share per corner type
    float smoothness = 0.5f;      // 0 aggressive (snappy steering and pedals) .. 1 smooth (slow, progressive)
    float consistency = 1.0f;     // 1 the same every lap; below, each corner gives up a random share of grip and braking per lap
    float mistakeRate = 0.0f;     // mistakes per lap on average, at random corners
    std::array<bool, static_cast<size_t>(DriverMistake::Count)> mistakes = {
        false, true, true, true, true, true, true, true, true, true
    }; // kinds made at random
    int tractionControl = -1;     // -1 leaves the car's TC alone; 0..10 sets the car's TC level
    uint32_t seed = 0;            // random sequence (consistency, mistakes); 0 = a fresh one per driver

    // Steering speed (full locks per second) and pedal speeds (full travel per
    // second), from smoothness.
    float SteerRate() const;
    float ThrottleRate() const;
    float BrakeRate() const;
};

enum class DriverStatus : uint8_t
{
    Waiting,    // no racing lines yet: holds the brakes
    Driving,
    Recovering, // spun or stopped facing the wrong way: turning back toward its line slowly
    Stuck,      // has not moved for a while or lies on its side: out of the session (no recovery)
};
const char* DriverStatusName(DriverStatus status);

// What a recovering driver is doing.
enum class DriverRecovery : uint8_t
{
    Stopping, // both feet in until the slide has stopped
    Forward,  // turning toward its line at walking pace
    Reverse,  // backing up with opposite lock (an edge, a wall or something in the way ahead)
};
const char* DriverRecoveryName(DriverRecovery recovery);

// What other cars make the driver do.
enum class DriverTraffic : uint8_t
{
    Clear,     // nobody in the way
    Following, // a car ahead in its path: speed held to a safe gap
    Passing,   // going round a much slower or stopped car
    Alongside, // a car beside it: keeps to its side
    Yielding,  // recovering off the track: waits for approaching cars to go by
};
const char* DriverTrafficName(DriverTraffic traffic);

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
    DriverMistake mistake = DriverMistake::None; // queued or under way
    int mistakeCorner = 0;    // its corner's number (TrackCorner::number), 0 without one
    int mistakes = 0;         // mistakes made so far
    DriverRecovery recovery = DriverRecovery::Stopping; // while status is Recovering
    DriverTraffic traffic = DriverTraffic::Clear;
    float gap = -1.0f;        // m of clear road to the car ahead in its path, -1 without one
};

// A driver that follows one of the car's racing lines at the limit its profile
// allows. It sees the car only as a driver would: the chassis' motion, the
// steering and the front tires' slip, and drives only through the pedals, the
// steering (VehicleInput) and the gear lever (reverse when it has to turn round).
//
// Steering: pure pursuit of a point on the line ahead (0.45 s, 7..35 m), along
// the car's velocity rather than its heading, gives the path curvature. At
// speed the steering is the front tires' direction of travel plus the slip
// angle that gives the front axle its share of the cornering force (peak
// force and slip from the tire model at the measured loads), so understeer
// and body slip are part of the feed-forward; a yaw-rate loop trims it
// (catching the rear when it steps out), and the steering never goes past the
// front tires' peak slip angle: steering more would lose grip, not gain it.
//
// Pedals: the driver's own speed profile of its line (the planner's model:
// curvature, friction ellipse, banking, crests) with its grip and braking
// shares, per corner type and varied per lap by its consistency, gives the
// speed to aim for just ahead; the pedal mapping is feed-forward from the
// envelope (full-throttle acceleration, coast-down and full braking at the
// current speed) plus feedback on the speed error. Steering and pedals move
// no faster than the profile's smoothness lets them.
//
// Mistakes happen at a corner through realistic human input, line or
// perception errors: late braking or overcooking raises the speed profile and
// over-turns past front peak slip; over-trail-braking drags heavy brakes past
// turn-in; lift-off abruptly drops throttle under high lateral load; power
// oversteer stamps throttle before unwinding lock (gated naturally by TC); and
// off-line errors clip harsh inside kerbs or dip outer wheels onto grass/verge.
// During a rear-instability mistake the driver's yaw-rate catch has realistic
// human reaction lag, so physics decides whether the result is a bobble, a
// caught slide or a spin. A car sliding past 35 degrees brakes to a stop (both
// feet in), then turns back toward its line, reversing when the track edge or
// a wall is close, or when it is pushing against something without moving.
//
// Traffic (SetTraffic): every other car, the player's too, as a footprint in
// (s, n). A car ahead in its path holds its speed to what it can still brake
// to that car's speed from (with a reaction and a minimum gap); a much slower,
// stopped or sideways car is passed on the side nearer its line where there
// is room within the line's bounds; a car overlapping it bounds its lateral to
// its own side of where that car will be. A car behind does not move it off
// its line. Recovering off the track, it waits for cars arriving within 4 s,
// and treats other cars across its path like walls.
class AIDriver final : public VehicleController
{
public:
    AIDriver(std::shared_ptr<const TrackNav> track, const DriverProfile& profile);

    // The car's racing lines on the track (null: waits on the brakes).
    void SetLines(std::shared_ptr<const RacingLineSet> lines);
    // The other cars on the track (null: drives as if alone).
    void SetTraffic(std::shared_ptr<Traffic> traffic) { m_traffic = std::move(traffic); }
    bool HasLines() const { return m_lines != nullptr; }
    // Replans the driver's speeds; lap times and a queued mistake are kept.
    void SetProfile(const DriverProfile& profile);
    const DriverProfile& Profile() const { return m_profile; }
    const DriverState& State() const { return m_state; }
    // Makes `mistake` (severity 0..1) at `corner` (1-based TrackCorner::number),
    // or at the very next upcoming corner when `corner == 0`, replacing one
    // queued (None cancels it). False while one is under way.
    bool QueueMistake(DriverMistake mistake, float severity, int corner = 0);

    void Drive(Vehicle& vehicle, const PhysicsWorld& world, float dt, VehicleInput& input) override;

private:
    struct Mistake
    {
        DriverMistake kind = DriverMistake::None;
        float severity = 0.5f;
        int requestedCorner = 0;             // 0 = very next upcoming corner, > 0 = specific corner number
        const TrackCorner* corner = nullptr; // null until armed on a corner
        float from = 0.0f;                   // s window where it acts
        float to = 0.0f;
        bool reached = false;                // the car has been inside the window
        bool begun = false;
        float timer = 0.0f;                  // s since the mistake triggered
        float slideTimer = 0.0f;             // s since rear slip exceeded perception threshold
        float holdSteer = 0.0f;              // chassis-relative lock held through human reaction lag
        float lateralBias = 0.0f;            // m offset from line for MissedApex / OffLine
        bool offLineExit = false;            // true = exit verge/grass dip, false = apex kerb/pinch
    };

    void SelectLine();
    void PlanLap();                           // new per-corner variation, then the speed profile
    SpeedProfileScale Scales() const;         // profile, corner skill and this lap's variation
    float StationValue(const std::vector<float>& values, float s) const; // interpolated per-station value
    float TargetSpeed(float s) const;
    float LineCurvature(float s) const { return StationValue(m_curvature, s); }
    bool UpdateLap(float s, float dt);        // true when a lap starts
    float Ahead(float from, float to) const;  // m from `from` forward to `to` along the loop
    bool InWindow(float s) const;
    // s where the driver's speed profile starts falling toward the corner's
    // slowest point (`slowest`), and the speed it loses (0 when it does not
    // brake for it, or still slows past its end: for the next corner).
    float BrakePoint(const TrackCorner& corner, float* drop, float* slowest) const;
    void RollMistake(float s);
    void ArmMistake(float s);
    void FinishMistake();
    void Recover(Vehicle& vehicle, float dt, float s, float lateral, float headingError, float bearing,
                 float forwardSpeed, float maxSteer, VehicleInput& input);
    void SetPedals(float throttle, float brake, float dt, VehicleInput& input);

    // Where other cars let the driver go: the lateral to aim for at the aim
    // point and the speed cap behind a car in its path.
    struct TrafficPlan
    {
        float lateral = 0.0f;
        bool steered = false;      // the lateral differs from the desired one
        float speedCap = 1.0e4f;   // m/s
        float capAccel = 0.0f;     // m/s^2 the capped speed changes at (the car ahead's)
    };
    TrafficPlan PlanTraffic(const TrafficCar& self, float aimS, float desiredLateral, float lookahead,
                            float forwardSpeed);
    // A car closing from behind reaches this one within `seconds`.
    bool TrafficApproaching(const TrafficCar& self, float seconds) const;

    std::shared_ptr<const TrackNav> m_track;
    std::shared_ptr<const RacingLineSet> m_lines;
    std::shared_ptr<Traffic> m_traffic;
    const TrafficCar* m_self = nullptr;  // this car in this step's traffic snapshot
    const Vehicle* m_passing = nullptr; // the car being passed, and on which side (-1 left, +1 right)
    int m_passSide = 0;
    bool m_yielding = false;
    const RacingLine* m_line = nullptr;
    DriverProfile m_profile;
    DriverState m_state;
    std::mt19937 m_random;

    int m_hint = -1;
    float m_steer = 0.0f;       // input -1..1
    float m_throttle = 0.0f;
    float m_brake = 0.0f;
    float m_yawIntegral = 0.0f; // rad/s * s
    float m_speedIntegral = 0.0f;
    float m_stillTime = 0.0f;            // s since the car was last k_stuckDistance from m_stillFrom
    DirectX::XMFLOAT3 m_stillFrom = {};
    float m_upsetTime = 0.0f;
    bool m_located = false;
    float m_recoveryTime = 0.0f; // s in the current recovery phase
    float m_recoveryThrottle = 0.15f;
    float m_blockedTime = 0.0f;  // s pushing without moving
    int m_rolledCorner = 0;      // number of the last corner a random mistake was rolled for
    Mistake m_mistake;
    std::vector<float> m_cornerGrip;    // this lap's variation per corner
    std::vector<float> m_cornerBraking;
    std::vector<float> m_speeds;        // the driver's speed profile of its line, per main station
    std::vector<float> m_mistakeSpeeds; // the profile the queued mistake drives in its window
    std::vector<float> m_curvature;     // the line's curvature (1/m, + = right), per main station
};

} // namespace SE
