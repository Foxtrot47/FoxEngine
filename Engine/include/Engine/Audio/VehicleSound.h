#pragma once
#include <memory>
#include <string>
#include <DirectXMath.h>
#include <nlohmann/json_fwd.hpp>
#include "Engine/Audio/SoundTree.h"

namespace SE {

class AudioDevice;
class SurfaceTable;
struct VehicleDesc;
struct VehicleTelemetry;

// Where the camera that hears a car sits. Cockpit, bonnet and bumper cameras
// ride it and hear its inside sounds.
enum class VehicleListenerView { Cockpit, Bonnet, Bumper, Chase, Trackside, Free };
const char* VehicleListenerViewName(VehicleListenerView view);
bool ParseVehicleListenerView(const std::string& name, VehicleListenerView& out);

// The "audio" object of a vehicle definition.
struct VehicleSoundDesc
{
    std::string sound;       // the car's own FoxSound; empty: silent
    std::string environment; // optional: tyres, surfaces, wind and brakes, in place of the car's
    // Gear whine. Race cars (all but "roadCar" ones) get more of it than
    // recorded, and some outside the car.
    static constexpr float k_raceTransmissionGain        = 1.5f;
    static constexpr float k_raceTransmissionOutsideGain = 0.25f;
    float transmissionGain        = k_raceTransmissionGain;        // 1 = as recorded
    float transmissionOutsideGain = k_raceTransmissionOutsideGain; // share of the inside sound heard outside
};

// Parses the definition's "audio" object. "sound" resolves against `directory`;
// "environment" is project-relative, as cars share it.
bool ParseVehicleSoundDesc(const nlohmann::json& audio, const std::string& directory, VehicleSoundDesc& out,
                           std::string* error = nullptr);

struct VehicleSoundFrame
{
    const VehicleTelemetry* telemetry = nullptr;
    const SurfaceTable*     surfaces  = nullptr; // null: default surfaces
    DirectX::XMFLOAT4X4     world     = {};      // chassis transform
    DirectX::XMFLOAT3       velocity  = {};      // m/s
    float                   dt        = 0.0f;    // real seconds since the last frame
    bool                    paused    = false;
    VehicleListenerView     view      = VehicleListenerView::Chase; // of the focused car
    bool                    focused   = true;    // the car the camera follows
};

// One car's running sound: plays its sound tree on FMOD channels.
class VehicleSound
{
public:
    ~VehicleSound();

    // Call after AudioDevice::SetListener.
    void Update(const VehicleSoundFrame& frame);

    // Null with a reason when the sound's files cannot be loaded.
    static std::unique_ptr<VehicleSound> Create(AudioDevice& device, const VehicleSoundDesc& desc,
                                                const VehicleDesc& vehicle, std::string* error = nullptr);

private:
    struct Voice; // run-time state of a tree node
    struct State;
    struct Inherited;

    VehicleSound();
    bool Init(AudioDevice& device, const VehicleSoundDesc& desc, const VehicleDesc& vehicle, std::string* error);
    void Evaluate(const SoundTree::Node& node, Voice& voice, const Inherited& parent);
    void PlayLeaf(const SoundTree::Node& node, Voice& voice, const Inherited& at);
    void Trigger(const SoundTree::Node& node, Voice& voice);
    void Silence(Voice& voice);
    uint32_t Random();

    AudioDevice*           m_device = nullptr;
    SoundTree::Tree        m_tree;
    std::unique_ptr<State> m_state;
};

} // namespace SE
