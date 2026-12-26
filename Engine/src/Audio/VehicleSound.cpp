#include "Engine/Audio/VehicleSound.h"

#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <nlohmann/json.hpp>
#include "Engine/Audio/LmuVehicleSound.h"

namespace SE {

using json = nlohmann::json;

namespace {

const char* const k_viewNames[] = { "cockpit", "bonnet", "bumper", "chase", "trackside", "free" };

bool Fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

bool KnownKeys(const json& o, const std::string& at, std::initializer_list<const char*> keys, std::string* error)
{
    if (!o.is_object())
        return Fail(error, at + ": expected an object");
    for (const auto& item : o.items())
        if (std::none_of(keys.begin(), keys.end(), [&](const char* k) { return item.key() == k; }))
            return Fail(error, at + ": unknown key \"" + item.key() + "\"");
    return true;
}

} // namespace

const char* VehicleListenerViewName(VehicleListenerView view) { return k_viewNames[static_cast<size_t>(view)]; }

bool ParseVehicleListenerView(const std::string& name, VehicleListenerView& out)
{
    for (size_t i = 0; i < std::size(k_viewNames); ++i)
        if (name == k_viewNames[i])
        {
            out = static_cast<VehicleListenerView>(i);
            return true;
        }
    return false;
}

bool ParseVehicleSoundDesc(const json& audio, const std::string& directory, VehicleSoundDesc& out,
                           std::string* error)
{
    out = {};
    if (!audio.is_object())
        return Fail(error, "audio: expected an object with \"format\" \"lmu\"");
    try
    {
        if (!KnownKeys(audio, "audio", { "format", "roadCar", "transmissionGain", "transmissionOutsideGain", "tree" },
                       error))
            return false;
        if (audio.value("format", "") != "lmu")
            return Fail(error, "audio.format: expected \"lmu\"");
        const bool roadCar = audio.value("roadCar", false);
        out.transmissionGain = audio.value("transmissionGain", roadCar ? 1.0f : out.transmissionGain);
        out.transmissionOutsideGain =
            audio.value("transmissionOutsideGain", roadCar ? 0.0f : out.transmissionOutsideGain);
        if (!(out.transmissionGain >= 0.0f) || !(out.transmissionOutsideGain >= 0.0f))
            return Fail(error, "audio: transmissionGain and transmissionOutsideGain must be >= 0");
        out.lmuTree = (std::filesystem::path(directory) / audio.at("tree").get<std::string>()).generic_string();
        out.format  = VehicleSoundDesc::Format::Lmu;
        return true;
    }
    catch (const json::exception& e)
    {
        return Fail(error, std::string("audio: ") + e.what());
    }
}

std::unique_ptr<VehicleSound> VehicleSound::Create(AudioDevice& device, const VehicleSoundDesc& desc,
                                                   const VehicleDesc& vehicle, std::string* error)
{
    if (desc.format == VehicleSoundDesc::Format::Lmu)
    {
        auto sound = std::make_unique<LmuVehicleSound>();
        if (sound->Init(device, desc, vehicle, error))
            return sound;
    }
    return nullptr;
}

} // namespace SE
