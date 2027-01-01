#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>
#include "Sector4.h"
#include "AI/VehicleEnvelope.h"
#include "Engine/Physics/Surface.h"

namespace SE {
struct VehicleDesc;
}

namespace Sector4 {

class TrackNav;
class TrackPath;
struct TrackCorner;

// What the driver's pedals do at a station of a line's speed profile: full
// throttle (the engine is the limit, or top speed), partial throttle (holding
// the speed a corner allows, feeding in power the tires cannot yet take in
// full, or a lift short of braking), or braking for what comes next.
enum class LinePhase : uint8_t { Throttle = 0, Partial = 1, Brake = 2 };
const char* LinePhaseName(LinePhase phase);

// A line round the main loop: lateral offset of the car's centre and the
// quasi-steady speed limit per main station.
struct RacingLine
{
    std::string name;
    std::vector<float> lateral; // m, along the station's right vector
    std::vector<float> speed;   // m/s the car can carry there (envelope limit)
    std::vector<LinePhase> phase; // per station
    float lapTime = 0.0f;       // s at that speed profile

    float LateralAt(const TrackPath& path, float s) const;
    float SpeedAt(const TrackPath& path, float s) const;
};

// A kerb class on the track (surface and height) and how this car takes it.
struct KerbClass
{
    SurfaceId surface = k_defaultSurface;
    float height = 0.0f; // m
    float width = 0.0f;  // m, median band width
    int stations = 0;    // station sides with this class
    KerbResponse response;
};

// The racing lines of one car on one track.
//   optimal:   minimum lap time under the car's envelope
//   geometric: minimum curvature (widest arcs, early, symmetric apexes)
//   tight:     curvature traded against distance (shorter, tighter arcs)
// and the lines racing in traffic uses:
//   lane<k>_<i>: lane i (0 = leftmost) of k cars side by side (k = 2, 3) for
//                the whole lap: the optimal line shifted sideways by just a
//                car's width plus clearance between neighbours (slid inward
//                where the bounds are narrower), so cars on different lanes
//                of the same k never meet but drive the optimal line's shape
//   cover<n>:    defends the inside of corner n: held within a car's width
//                of the inside bound from half a second before its braking point
//                (eased over in the 1.5 s before) to turn-in, free after;
//                none for corners without a braking zone or where it costs
//                over 0.4 s (the car behind would run into it)
// Bounds are the range the car's centre may use per station: the legal band,
// the kerbs this car rides (two wheels on, one tire still on the line), the
// edge of the ones it only touches, minus `margin`.
struct RacingLineSet
{
    static constexpr int k_version = 22;
    std::string key;
    std::vector<float> lower, upper; // m, per main station
    std::vector<KerbClass> kerbs;
    std::vector<RacingLine> lines;
    float computeSeconds = 0.0f;
    VehicleEnvelope envelope; // the car's limits the lines were planned on (not saved with them)

    const RacingLine* Find(const std::string& name) const;
    const RacingLine* Optimal() const { return Find("optimal"); }
    // Lane `index` (0 = leftmost) of `count` (2 or 3) side by side, or null.
    const RacingLine* Lane(int count, int index) const;
    // The line covering the inside of corner `number` (1-based), or null.
    const RacingLine* Cover(int number) const;
};

struct RacingLineOptions
{
    float margin = 0.1f;       // m kept inside the bounds
    float tightWeight = 0.3f;  // share of the distance term in the tight line
    int maxEvaluations = 60000; // lap-time evaluations spent on the optimal line
    int coverEvaluations = 15000; // ... on each corner's cover line
    float laneClearance = 0.4f;   // m between the bodies of cars on neighbouring lanes
};

// Share of the envelope a speed profile uses: cornering grip (lateral limit,
// and the traction it leaves) and braking, overall and per main station.
struct SpeedProfileScale
{
    float grip = 1.0f;
    float braking = 1.0f;
    std::vector<float> stationGrip;    // empty, or a multiplier per main station
    std::vector<float> stationBraking; // empty, or a multiplier per main station
};

// Speed limit per station along `lateral` (one value per main station) under
// the envelope, with the line's curvature, banking, crests and gradients;
// returns the lap time.
float ComputeSpeedProfile(const TrackPath& main, const std::vector<float>& lateral, const VehicleEnvelope& envelope,
                          std::vector<float>* speed = nullptr, std::vector<LinePhase>* phase = nullptr,
                          const SpeedProfileScale& scale = {});

// The highest speed per station a car can have there and still make everything
// that follows, braking and cornering at `scale` of its limits.
std::vector<float> ComputeSpeedCeiling(const TrackPath& main, const std::vector<float>& lateral,
                                       const VehicleEnvelope& envelope, const SpeedProfileScale& scale = {});

// The braking zone of `corner` on a speed profile (one value per main
// station): the s where the speed starts falling toward the corner's slowest
// point (`slowestS`) and the speed lost (`drop`); 40 m before the corner when
// it loses no more than 1 m/s.
float CornerBrakePoint(const TrackPath& main, const TrackCorner& corner, const std::vector<float>& speed,
                       float* drop, float* slowestS);

// Classifies the probed kerbs for the car, bounds the line and solves the
// lines. `cancel`, when set, stops the work early (returns false).
bool ComputeRacingLines(const TrackNav& track, const SurfaceTable& surfaces, const VehicleDesc& desc,
                        const VehicleEnvelope& envelope, const RacingLineOptions& options, RacingLineSet& out,
                        std::string* error = nullptr, const std::atomic<bool>* cancel = nullptr);

// Content key of the inputs: the vehicle key, the track stations (positions,
// frames, edges, kerbs), the kerbs' surface properties and the solver version.
std::string RacingLineKey(const TrackPath& main, const SurfaceTable& surfaces, const std::string& vehicleKey,
                          const RacingLineOptions& options);

void SaveRacingLines(const std::string& path, const RacingLineSet& set);
// False when the file is missing, unreadable, for another key or another station count.
bool LoadRacingLines(const std::string& path, const std::string& key, size_t stations, RacingLineSet& out);

} // namespace Sector4
