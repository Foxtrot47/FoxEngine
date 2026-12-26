#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <DirectXMath.h>
#include "Engine/Audio/VehicleSound.h"

namespace FMOD {
class Channel;
class ChannelGroup;
class DSP;
class Sound;
} // namespace FMOD

namespace SE {

// Le Mans Ultimate (rFactor 2) vehicle sound trees: the formulas and the tree,
// as the game evaluates them.
namespace LmuAudio {

struct CurveKey
{
    float x = 0.0f, y = 0.0f, shape = 0.0f; // shape bends the segment that ends here
};

// Value at x of keys sorted by x, held at the end keys. No keys give 1.
float EvaluateCurve(const std::vector<CurveKey>& keys, float x);

// OpenAL's unclamped inverse distance model on the tree's values, which LMU
// scales (refDistance x 3, rolloff x 45) before it hands them over.
float DistanceGain(float refDistance, float rolloff, float distance);
constexpr float k_defaultRefDistance = 1.0f; // also for values <= 0
constexpr float k_defaultRolloff     = 0.01f;

// Gain of a crossfade's incoming branch at progress u (0..1); the outgoing one
// has the rest.
float CrossfadeGain(float u, float exponent);

enum class Var : uint8_t
{
    None, EngineRpm, FilteredThrottle, Throttle, TransmissionRpm, TransmissionTorque, Velocity, Brake, Abs,
    TractionControlCut, SuspensionMax,
    PitLimiterCut, MguRpm, MguTorque, // not simulated: 0
    // Per wheel, or the mean of the four:
    WheelRpm, SlipSpeed, AvailForce, BrakeTemp, SuspVel, WaterDepth, Dirt,
    Count
};
constexpr int k_noWheel  = -1;
constexpr int k_wheelAvg = 4; // 0..3 = FL, FR, RL, RR

struct Factor
{
    float                 constant = 1.0f;
    Var                   var      = Var::None; // None: the constant
    int                   wheel    = k_noWheel;
    std::vector<CurveKey> keys;
};

enum class NodeType : uint8_t { Bank, Multi, Random, Multibank, Crossfade, Loop, Burst };
enum class BankKey : uint8_t { None, Gear, Terrain };
enum class Anchor : uint8_t { None, Wheel, Suspension };

struct Node
{
    NodeType          type = NodeType::Multi;
    std::string       name;
    Factor            volume, pitch;
    DirectX::XMFLOAT3 offset      = {}; // vehicle space
    Anchor            anchor      = Anchor::None;
    int               anchorWheel = k_noWheel;
    bool              hasDirection = false;
    DirectX::XMFLOAT3 direction   = { 0.0f, 0.0f, 1.0f };
    bool              hasCone     = false;
    DirectX::XMFLOAT3 cone        = { 360.0f, 360.0f, 1.0f }; // full angles in degrees, outer gain
    float             refDistance = -1.0f; // < 0: the parent's
    float             rolloff     = -1.0f;
    std::string       filter, effect;      // empty: the parent's
    BankKey           bankKey     = BankKey::None;
    int               bankWheel   = k_noWheel;
    float             time        = 0.0f;  // s, crossfade length
    float             exponent    = 0.0f;
    bool              allowEmpty  = false; // no branch for the key plays nothing
    std::string       sample;              // file name; empty = silence
    uint32_t          loopSample   = 0;    // loop start, frames
    uint32_t          randomSample = 0;    // loops start at a random frame below this
    bool              doNotRestart = false;
    std::vector<Node> children;
};

struct Filter
{
    float gain   = 1.0f;
    float gainHf = 1.0f; // at 5 kHz
};

// EAX reverb properties (the ones FMOD's reverb has a counterpart for).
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
    std::array<Node, 2>                         banks; // 0 inside, 1 outside
    std::vector<std::pair<std::string, Filter>> filters;
    std::vector<std::pair<std::string, Reverb>> effects;
};
enum BankIndex { Inside = 0, Outside = 1 };

// Parses a *-snd.json: templates expand, events the engine has no input for
// (rain, wipers, collisions, ...) are dropped.
bool LoadTree(const std::string& path, Tree& out, std::string* error = nullptr);

} // namespace LmuAudio

// Plays a car's LMU sound tree on FMOD channels.
class LmuVehicleSound final : public VehicleSound
{
public:
    LmuVehicleSound();
    ~LmuVehicleSound() override;

    bool Init(AudioDevice& device, const VehicleSoundDesc& desc, const VehicleDesc& vehicle,
              std::string* error = nullptr);
    void Update(const VehicleSoundFrame& frame) override;

private:
    struct Voice; // run-time state of a tree node
    struct State;
    struct Inherited;

    void Evaluate(const LmuAudio::Node& node, Voice& voice, const Inherited& parent);
    void PlayLeaf(const LmuAudio::Node& node, Voice& voice, const Inherited& at);
    void Trigger(const LmuAudio::Node& node, Voice& voice);
    void Silence(Voice& voice);
    uint32_t Random();

    AudioDevice*           m_device = nullptr;
    LmuAudio::Tree         m_tree;
    std::unique_ptr<State> m_state;
};

} // namespace SE
