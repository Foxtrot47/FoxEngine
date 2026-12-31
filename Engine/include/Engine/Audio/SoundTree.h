#pragma once
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>
#include <DirectXMath.h>

// FoxSound: what a car sounds like, as a tree of recordings per listener side.
//   { "format": "FoxSound", "version": 1,
//     "filters": { "<name>": { "gain": 1, "gainHf": 1 } },
//     "reverbs": { "<name>": { "gain": 0.3, "decayTime": 1.5, ... } },
//     "inside":  { "volume": 1, "events": [<node>, ...] },
//     "outside": { ... } }
// A node is { "type": "multi" | "random" | "switch" | "crossfade" | "loop" | "burst", "name", ... };
// volume and pitch multiply down the tree, each a number or
//   { "input": "engineRpm", "wheel": "FL", "curve": [[x, y, shape], ...] }.
namespace SE::SoundTree {

struct CurveKey
{
    float x = 0.0f, y = 0.0f, shape = 0.0f; // shape bends the segment that ends here
};

// Value at x of keys sorted by x, held at the end keys. No keys give 1.
float EvaluateCurve(const std::vector<CurveKey>& keys, float x);

// Unclamped inverse distance model: 1 at refDistance, falling with rolloff,
// growing inside it.
float DistanceGain(float refDistance, float rolloff, float distance);

// Gain of a crossfade's incoming branch at progress u (0..1); the outgoing one
// has the rest.
float CrossfadeGain(float u, float exponent);

enum class Input : uint8_t
{
    None,
    EngineRpm, Throttle, ThrottleSmoothed, ThrottlePedal,
    TransmissionRpm, TransmissionTorque, // gearbox output rpm, N*m through the clutch
    Speed, Brake, Abs, TractionControlCut,
    MaxSuspensionSpeed, // m/s, of the fastest moving wheel
    // Per wheel, or the mean of the four ("Avg"):
    WheelRpm,
    SlideSpeed, // m/s of the tread over the road
    GripForce,  // N the tire can carry at its load
    SuspensionSpeed,
    Count
};
constexpr int k_noWheel  = -1;
constexpr int k_wheelAvg = 4; // 0..3 = FL, FR, RL, RR

struct Factor
{
    float                 constant = 1.0f;
    Input                 input    = Input::None; // None: the constant
    int                   wheel    = k_noWheel;
    std::vector<CurveKey> keys;
};

enum class NodeType : uint8_t { Bank, Multi, Random, Switch, Crossfade, Loop, Burst };
enum class Selector : uint8_t { None, Gear, Surface };
enum class Anchor : uint8_t { None, Wheel, Suspension };

struct Node
{
    NodeType          type = NodeType::Multi;
    std::string       name;
    Factor            volume, pitch;
    DirectX::XMFLOAT3 offset       = {}; // "position", vehicle space
    Anchor            anchor       = Anchor::None;
    int               anchorWheel  = k_noWheel;
    bool              hasDirection = false;
    DirectX::XMFLOAT3 direction    = { 0.0f, 0.0f, 1.0f }; // from "yaw", degrees clockwise from forward
    bool              hasCone      = false;
    DirectX::XMFLOAT3 cone         = { 360.0f, 360.0f, 1.0f }; // full angles in degrees, outer gain
    float             refDistance  = -1.0f; // m; < 0: the parent's
    float             rolloff      = -1.0f;
    float             gainLimit    = -1.0f; // most the distance model may give
    std::string       filter, reverb;       // empty: the parent's
    Selector          select       = Selector::None; // the child to play is named by it
    int               selectWheel  = k_noWheel;
    float             fadeTime     = 0.0f;  // s, crossfade length
    float             fadeExponent = 0.0f;
    bool              allowEmpty   = false; // no child for the selection plays nothing
    std::string       sample;               // path; empty = silence
    bool              stereo       = false; // plays as recorded instead of from its position
    uint32_t          loopStart    = 0;     // frames
    uint32_t          randomStart  = 0;     // loops start at a random frame below this
    bool              doNotRestart = false;
    std::vector<Node> children;
};
constexpr float k_defaultRefDistance = 1.0f;
constexpr float k_defaultRolloff     = 1.0f;
constexpr float k_noGainLimit        = (std::numeric_limits<float>::max)();

struct Filter
{
    float gain   = 1.0f;
    float gainHf = 1.0f; // above 5 kHz
};

struct Reverb
{
    float density = 1.0f, diffusion = 1.0f, gain = 0.32f, gainHf = 0.89f, gainLf = 1.0f;
    float decayTime = 1.49f, decayHfRatio = 0.83f;
    float reflectionsGain = 0.05f, reflectionsDelay = 0.007f;
    float lateReverbGain = 1.26f, lateReverbDelay = 0.011f;
    float hfReference = 5000.0f, lfReference = 250.0f;
};

struct Tree
{
    std::array<Node, 2>                         banks; // indexed by BankIndex
    std::vector<std::pair<std::string, Filter>> filters;
    std::vector<std::pair<std::string, Reverb>> reverbs;
};
enum BankIndex { Inside = 0, Outside = 1 };

void Scale(Factor& factor, float gain);

// Loads a FoxSound file, or a FoxSoundSet: a FoxSound "base" with changes to
// the volume, pitch and recordings of its events. Samples get paths resolved
// against the file that names them. `files` receives every JSON file read.
bool Load(const std::string& path, Tree& out, std::string* error = nullptr, std::vector<std::string>* files = nullptr);

// Adds the events of `other`, in place of equally named ones.
void Merge(Tree& tree, Tree other);

} // namespace SE::SoundTree
