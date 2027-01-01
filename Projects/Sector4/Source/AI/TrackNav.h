#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <DirectXMath.h>
#include "Sector4.h"
#include "Engine/Physics/Surface.h"

namespace SE {
class PhysicsWorld;
}

namespace Sector4 {

// Track corridor for AI drivers: the circuit as (s, n) coordinates, s metres
// along a centreline and n metres to its right, with the band the car may use
// on each side.
//
// Source: a FoxTrack file (settings.ai.track):
//   { "format": "FoxTrack", "version": 1, "name": "...",
//     "main":    { "points": [[x, y, z], ...], "right": [...], "up": [...],
//                  "widths": [[legalL, legalR, drivableL, drivableR, wallL, wallR], ...] },
//     "pitLane": { same arrays },
//     "lines":   { "<name>": { "lateral": [...], "speed": [...] } } }
// `main` is a closed loop in driving order starting at the start/finish line;
// `right`, `up`, `widths`, `pitLane` and `lines` are optional (lines hold one
// value per main point; speed in m/s). Points are resampled to stations every
// ~k_stationSpacing metres (Catmull-Rom); the other arrays interpolate linearly.
//
// Widths are hints: TrackNav::Probe measures the edges from the level's
// colliders and their surfaces and keeps the hints only where it finds no
// ground under the centreline.

enum class TrackSideIndex : int { Left = 0, Right = 1 };

// Kerb band beside the legal edge, metres from the centreline (outward positive).
struct TrackKerb
{
    float inner = 0.0f;
    float outer = 0.0f;
    float height = 0.0f; // highest point above the road at the legal edge, m
    SurfaceId surface = k_defaultSurface;
    bool Present() const { return outer > inner; }
};

// One side's edges, metres from the centreline, outward positive.
struct TrackSide
{
    static constexpr float k_noWall = 1.0e4f;
    float legal = 0.0f;       // track limits: end of the legal surface band
    float drivable = 0.0f;    // end of the contiguous drivable ground (kerbs, runoff, grass, gravel)
    float wall = k_noWall;    // first barrier (wall or a step up); k_noWall when none in probe range
    TrackKerb kerb;           // kerb band at the legal edge, if any
};

struct TrackStation
{
    DirectX::XMFLOAT3 position = {};
    DirectX::XMFLOAT3 forward = { 0.0f, 0.0f, 1.0f };
    DirectX::XMFLOAT3 right = { 1.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 up = { 0.0f, 1.0f, 0.0f };
    float s = 0.0f;
    float curvature = 0.0f; // 1/m of the centreline, > 0 turns right
    float grip = 1.0f;      // road surface grip (probed across the legal band; 1 when unprobed)
    std::array<TrackSide, 2> sides; // TrackSideIndex
    const TrackSide& Side(TrackSideIndex i) const { return sides[static_cast<int>(i)]; }
};

struct TrackProjection
{
    float s = 0.0f;
    float lateral = 0.0f;  // along the station's right vector
    float height = 0.0f;   // along its up vector
    float distance = 0.0f; // from the centreline segment
    int segment = 0;       // station index at or before s (hint for the next query)
};

// A resampled centreline: the main loop (closed) or the pit lane (open).
class TrackPath
{
public:
    bool Closed() const { return m_closed; }
    float Length() const { return m_length; }
    float Spacing() const { return m_spacing; }
    const std::vector<TrackStation>& Stations() const { return m_stations; }
    bool Empty() const { return m_stations.size() < 2; }

    // s wrapped into [0, length) on a closed path, clamped on an open one.
    float Wrap(float s) const;
    // Signed distance from a to b along the path (shortest way round when closed).
    float Delta(float a, float b) const;
    // Station index at or before s.
    int SegmentAt(float s) const;
    // Nearest centreline point. hint: the previous result's segment, searched
    // locally first (a car's own s from the last step); -1 searches everything.
    TrackProjection Project(DirectX::XMFLOAT3 position, int hint = -1) const;
    // Interpolated station (frame, curvature and edges) at s.
    TrackStation Sample(float s) const;
    DirectX::XMFLOAT3 Point(float s, float lateral, float height = 0.0f) const;

private:
    friend class TrackNav;
    std::vector<TrackStation> m_stations;
    float m_length = 0.0f;
    float m_spacing = 0.0f;
    bool m_closed = false;
};

enum class CornerType : uint8_t { Hairpin, Slow, Medium, Fast };
const char* CornerTypeName(CornerType type);

// A corner of the main loop, from the centreline's curvature. Radii are the
// centreline's (a racing line's are larger).
struct TrackCorner
{
    int number = 0;          // 1-based in lap order
    CornerType type = CornerType::Medium;
    int direction = 1;       // +1 right, -1 left
    float start = 0.0f;      // s where it begins, its apex (tightest point) and end
    float apex = 0.0f;
    float end = 0.0f;
    float radius = 0.0f;     // m, tightest
    float angle = 0.0f;      // rad, total direction change (positive)
    bool chicane = false;    // part of a direction change with a neighbour
};

// Reference line from the track file (e.g. "fastest"), per main station.
struct TrackReferenceLine
{
    std::string name;
    std::vector<float> lateral;
    std::vector<float> speed; // m/s, empty when the source gave none
};

struct TrackProbeStats
{
    int stations = 0;
    int missingGround = 0; // stations without ground under the centreline (hints kept)
    float seconds = 0.0f;
};

// Unresampled input, as read from a FoxTrack file.
struct TrackSourcePath
{
    std::vector<DirectX::XMFLOAT3> points;
    std::vector<DirectX::XMFLOAT3> right; // empty or one per point
    std::vector<DirectX::XMFLOAT3> up;    // empty or one per point
    std::vector<std::array<float, 6>> widths; // empty or one per point
};

struct TrackSource
{
    std::string name;
    TrackSourcePath main;
    std::optional<TrackSourcePath> pitLane;
    float pitLeave = 0.0f;
    float pitJoin = 0.0f;
    struct Line
    {
        std::string name;
        std::vector<float> lateral, speed;
    };
    std::vector<Line> lines;
};

class TrackNav
{
public:
    static constexpr float k_stationSpacing = 2.0f;

    static bool ReadSource(const std::string& path, TrackSource& out, std::string* error = nullptr);
    bool Load(const std::string& path, std::string* error = nullptr);
    bool Build(const TrackSource& source, std::string* error = nullptr);
    // Measures each station's edges with raycasts against the world's colliders,
    // classifying hits by the table's surface properties (legal, kerb type).
    TrackProbeStats Probe(const PhysicsWorld& world, const SurfaceTable& surfaces);

    const std::string& Name() const { return m_name; }
    const TrackPath& Main() const { return m_main; }
    const TrackPath* PitLane() const { return m_pitLane.Empty() ? nullptr : &m_pitLane; }
    float PitLeave() const { return m_pitLeave; } // main s where the pit lane branches off
    float PitJoin() const { return m_pitJoin; }   // main s where it rejoins
    bool Probed() const { return m_probed; }

    // On the pit lane: nearer its centreline than the main loop's and within its drivable band.
    bool InPitLane(DirectX::XMFLOAT3 position) const;

    const std::vector<TrackCorner>& Corners() const { return m_corners; }
    // The corner containing s, or null on a straight.
    const TrackCorner* CornerAt(float s) const;
    // The first corner that has not ended at s (wrapping to the first); null without corners.
    const TrackCorner* NextCorner(float s) const;
    const TrackReferenceLine* Line(const std::string& name) const;
    const std::vector<TrackReferenceLine>& Lines() const { return m_lines; }

private:
    void DetectCorners();

    std::string m_name;
    TrackPath m_main;
    TrackPath m_pitLane;
    float m_pitLeave = 0.0f;
    float m_pitJoin = 0.0f;
    bool m_probed = false;
    std::vector<TrackCorner> m_corners;
    std::vector<TrackReferenceLine> m_lines;
};

} // namespace Sector4
