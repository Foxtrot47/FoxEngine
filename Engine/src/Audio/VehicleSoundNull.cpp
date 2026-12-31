#include "Engine/Audio/VehicleSound.h"

// Builds without an audio library have no device to play a car on.
namespace SE {

struct VehicleSound::State {};

VehicleSound::VehicleSound() = default;
VehicleSound::~VehicleSound() = default;
void VehicleSound::Update(const VehicleSoundFrame&) {}
std::unique_ptr<VehicleSound> VehicleSound::Create(AudioDevice&, const VehicleSoundDesc&, const VehicleDesc&,
                                                   std::string* error)
{
    if (error)
        *error = "built without an audio backend";
    return nullptr;
}

} // namespace SE
