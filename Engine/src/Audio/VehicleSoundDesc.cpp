#include "Engine/Audio/VehicleSound.h"

#include <filesystem>
#include <iterator>
#include <nlohmann/json.hpp>

namespace SE {

namespace {

const char* const k_viewNames[] = { "cockpit", "bonnet", "bumper", "chase", "trackside", "free" };

bool Fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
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

bool ParseVehicleSoundDesc(const nlohmann::json& audio, const std::string& directory, VehicleSoundDesc& out,
                           std::string* error)
{
    out = {};
    if (!audio.is_object())
        return Fail(error, "audio: expected an object with a \"sound\"");
    for (const auto& item : audio.items())
        if (item.key() != "sound" && item.key() != "environment" && item.key() != "roadCar" &&
            item.key() != "transmissionGain" && item.key() != "transmissionOutsideGain")
            return Fail(error, "audio: unknown key \"" + item.key() + "\"");
    try
    {
        out.sound = (std::filesystem::path(directory) / audio.at("sound").get<std::string>()).generic_string();
        out.environment = audio.value("environment", "");
        const bool roadCar = audio.value("roadCar", false);
        out.transmissionGain = audio.value("transmissionGain", roadCar ? 1.0f : out.transmissionGain);
        out.transmissionOutsideGain =
            audio.value("transmissionOutsideGain", roadCar ? 0.0f : out.transmissionOutsideGain);
    }
    catch (const nlohmann::json::exception& e)
    {
        return Fail(error, std::string("audio: ") + e.what());
    }
    if (!(out.transmissionGain >= 0.0f) || !(out.transmissionOutsideGain >= 0.0f))
        return Fail(error, "audio: transmissionGain and transmissionOutsideGain must be >= 0");
    return true;
}

} // namespace SE
