#pragma once
#include <memory>
#include <string>
#include <DirectXMath.h>
#include <nlohmann/json_fwd.hpp>

namespace SE {

class AudioDevice;
class SurfaceTable;
struct VehicleDesc;
struct VehicleTelemetry;

// Where the camera that hears a car sits. Cockpit, bonnet and bumper cameras
// ride it; the games pick their inside/outside sounds and levels by view.
enum class VehicleListenerView { Cockpit, Bonnet, Bumper, Chase, Trackside, Free };
const char* VehicleListenerViewName(VehicleListenerView view);
bool ParseVehicleListenerView(const std::string& name, VehicleListenerView& out);

// The "audio" object of a vehicle definition: sounds of the game the car was
// imported from, played by that game's own rules.
struct VehicleSoundDesc
{
    enum class Format { None, Lmu };
    Format      format = Format::None;
    std::string lmuTree; // LMU: resolved path of the car's sound tree
    // Gear whine. Race cars (all but "roadCar" ones) get more of it than the
    // games give them, and some outside the car, where the games have none.
    static constexpr float k_raceTransmissionGain        = 1.5f;
    static constexpr float k_raceTransmissionOutsideGain = 0.25f;
    float transmissionGain        = k_raceTransmissionGain;        // 1 = as in the game
    float transmissionOutsideGain = k_raceTransmissionOutsideGain; // share of the inside sound heard outside
};

// Parses the definition's "audio" object; paths resolve against `directory`.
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

// One car's running sound.
class VehicleSound
{
public:
    virtual ~VehicleSound() = default;
    // Call after AudioDevice::SetListener.
    virtual void Update(const VehicleSoundFrame& frame) = 0;

    // Null with a reason when the sound's files cannot be loaded.
    static std::unique_ptr<VehicleSound> Create(AudioDevice& device, const VehicleSoundDesc& desc,
                                                const VehicleDesc& vehicle, std::string* error = nullptr);
};

} // namespace SE
