#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <nlohmann/json.hpp>
#include "Common.h"
#include "Engine/Audio/AudioDevice.h"
#include "Engine/Audio/VehicleSound.h"
#include "Engine/Physics/Vehicle/Vehicle.h"

namespace FoxProject {

namespace {

namespace fs = std::filesystem;
using namespace DirectX;

struct TraceRow
{
    float time = 0.0f, rpm = 0.0f, throttle = 0.0f, brake = 0.0f, speedKmh = 0.0f, slideSpeed = 0.0f;
    int   gear = 0;
};

bool LoadTrace(const fs::path& path, std::vector<TraceRow>& rows, std::string& error)
{
    std::ifstream file(path);
    std::string line, cell;
    if (!std::getline(file, line))
    {
        error = "cannot read";
        return false;
    }
    std::map<std::string, size_t> columns;
    std::istringstream header(line);
    while (std::getline(header, cell, ','))
    {
        cell.erase(std::remove_if(cell.begin(), cell.end(), [](unsigned char c) { return std::isspace(c) != 0; }),
                   cell.end());
        columns.emplace(cell, columns.size());
    }
    for (const char* required : { "time", "rpm", "throttle" })
        if (!columns.count(required))
        {
            error = std::string("no \"") + required + "\" column";
            return false;
        }
    while (std::getline(file, line))
    {
        std::vector<float> values;
        std::istringstream cells(line);
        while (std::getline(cells, cell, ','))
            values.push_back(std::strtof(cell.c_str(), nullptr));
        const auto value = [&](const char* name) {
            const auto column = columns.find(name);
            return column != columns.end() && column->second < values.size() ? values[column->second] : 0.0f;
        };
        if (values.empty())
            continue;
        rows.push_back({ value("time"), value("rpm"), value("throttle"), value("brake"), value("speed_kmh"),
                         value("slide_speed"), static_cast<int>(value("gear")) });
    }
    if (rows.size() < 2)
        error = "needs at least two rows";
    return rows.size() >= 2;
}

float TorqueAt(const SE::VehicleDesc::Engine& engine, float rpm)
{
    const auto& curve = engine.torqueCurve;
    if (rpm <= curve.front().first)
        return curve.front().second;
    for (size_t i = 1; i < curve.size(); ++i)
        if (rpm <= curve[i].first)
            return curve[i - 1].second + (curve[i].second - curve[i - 1].second) *
                                             (rpm - curve[i - 1].first) / (curve[i].first - curve[i - 1].first);
    return curve.back().second;
}

// The car rolling on a flat road at the trace's state, sliding sideways at its slide speed.
SE::VehicleTelemetry Telemetry(const SE::VehicleDesc& desc, const TraceRow& row)
{
    constexpr float k_rpmPerRad = 60.0f / XM_2PI;
    constexpr float k_grip      = 1.6f; // a slick's
    SE::VehicleTelemetry t;
    t.speed           = row.speedKmh / 3.6f;
    t.engineRpm       = row.rpm;
    t.gear            = row.gear;
    t.throttle        = row.throttle;
    t.throttlePedal   = row.throttle;
    t.brake           = row.brake;
    const int driven  = desc.rear.driven ? SE::VehicleDesc::RearLeft : SE::VehicleDesc::FrontLeft;
    t.transmissionRpm = fabsf(t.speed) / desc.wheels[driven].radius * desc.gearbox.finalDrive * k_rpmPerRad;
    if (row.gear != 0)
        t.transmissionTorque = row.throttle * TorqueAt(desc.engine, row.rpm) -
                               (1.0f - row.throttle) * (desc.engine.frictionTorque +
                                                        desc.engine.frictionPerRad * row.rpm / k_rpmPerRad);
    for (int w = 0; w < SE::VehicleDesc::WheelCount; ++w)
    {
        SE::WheelTelemetry& wheel = t.wheels[w];
        wheel.contact         = true;
        wheel.load            = desc.chassis.mass * 9.81f / SE::VehicleDesc::WheelCount;
        wheel.angularVelocity = t.speed / desc.wheels[w].radius;
        wheel.availableForce  = wheel.load * k_grip;
        wheel.slideSpeed      = row.slideSpeed;
    }
    return t;
}

SE::AudioListener Listener(SE::VehicleListenerView view, const nlohmann::json& definition)
{
    SE::AudioListener listener;
    const auto mount = [&](const char* name, const XMFLOAT3& fallback) {
        if (!definition.contains("cameras") || !definition.at("cameras").contains(name))
            return fallback;
        const nlohmann::json& entry = definition.at("cameras").at(name);
        const nlohmann::json& p = entry.is_object() ? entry.at("position") : entry;
        return XMFLOAT3{ p.at(0).get<float>(), p.at(1).get<float>(), p.at(2).get<float>() };
    };
    switch (view)
    {
    case SE::VehicleListenerView::Cockpit: listener.position = mount("driver", { 0.0f, 1.0f, 0.0f }); break;
    case SE::VehicleListenerView::Bonnet:
    case SE::VehicleListenerView::Bumper:  listener.position = mount("bumper", { 0.0f, 0.6f, 2.0f }); break;
    case SE::VehicleListenerView::Chase:   listener.position = { 0.0f, 1.8f, -6.0f }; break;
    default:
        listener.position = { -20.0f, 2.0f, 0.0f };
        listener.forward  = { 1.0f, 0.0f, 0.0f };
        break;
    }
    return listener;
}

// Drops the first frames of a 16-bit stereo WAV, so it starts with the trace.
bool TrimStart(const std::string& path, uint64_t frames)
{
    std::vector<char> bytes;
    {
        std::ifstream file(path, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(file), {});
    }
    const char tag[] = { 'd', 'a', 't', 'a' };
    const auto data = std::search(bytes.begin(), bytes.end(), std::begin(tag), std::end(tag));
    const size_t start = static_cast<size_t>(data - bytes.begin()) + 8, cut = static_cast<size_t>(frames) * 4;
    if (start + cut > bytes.size())
        return false;
    bytes.erase(bytes.begin() + start, bytes.begin() + start + cut);
    const auto patch = [&bytes](size_t at, size_t value) {
        const uint32_t v = static_cast<uint32_t>(value);
        std::memcpy(bytes.data() + at, &v, sizeof(v));
    };
    patch(4, bytes.size() - 8);
    patch(start - 4, bytes.size() - start);
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return file.good();
}

} // namespace

int CommandAudioRender(ToolContext& context, const std::vector<std::string>& args)
{
    const std::string command = "audio-render";
    std::string vehicle, trace, out, viewName = "cockpit";
    for (size_t i = 0; i < args.size(); ++i)
    {
        std::string* value = args[i] == "--trace" ? &trace : args[i] == "--out" ? &out
                           : args[i] == "--view"  ? &viewName : nullptr;
        if (value)
        {
            if (++i >= args.size())
                return UsageError(command, args[i - 1] + " expects a value");
            *value = args[i];
        }
        else if (args[i].rfind("--", 0) == 0 || !vehicle.empty())
            return UsageError(command, "unexpected argument '" + args[i] + "'");
        else
            vehicle = args[i];
    }
    SE::VehicleListenerView view = SE::VehicleListenerView::Cockpit;
    if (vehicle.empty() || trace.empty() || out.empty())
        return UsageError(command, "expected <vehicle.json> --trace <csv> --out <wav>");
    if (!SE::ParseVehicleListenerView(viewName, view))
        return UsageError(command, "unknown view '" + viewName + "'");

    const auto fail = [](const std::string& path, const std::string& message) {
        PrintDiagnostic(Severity::Error, path, message, stderr);
        return k_exitFailure;
    };
    std::string error;
    std::vector<TraceRow> rows;
    if (!LoadTrace(context.invocationDirectory / trace, rows, error))
        return fail(trace, error);
    SE::VehicleDesc desc;
    if (!SE::LoadVehicleDesc(vehicle, desc, &error))
        return fail(vehicle, error);
    std::ifstream file(vehicle);
    const nlohmann::json definition = nlohmann::json::parse(file, nullptr, false);
    SE::VehicleSoundDesc soundDesc;
    if (!definition.is_object() || !definition.contains("audio"))
        return fail(vehicle, "has no \"audio\"");
    if (!SE::ParseVehicleSoundDesc(definition.at("audio"), fs::path(vehicle).parent_path().generic_string(),
                                   soundDesc, &error))
        return fail(vehicle, error);

    const std::string wav = (context.invocationDirectory / out).string();
    SE::AudioDevice device;
    if (!device.Init({ wav }))
        return fail(wav, "cannot open the offline output");
    uint64_t lead = 0;
    {
        const auto sound = SE::VehicleSound::Create(device, soundDesc, desc, &error);
        if (!sound)
            return fail(vehicle, error);
        device.SetListener(Listener(view, definition));

        SE::VehicleSoundFrame frame;
        XMStoreFloat4x4(&frame.world, XMMatrixIdentity());
        frame.dt   = device.OfflineBlockSeconds();
        frame.view = view;
        lead = device.OfflineFrames();
        size_t next = 1;
        const float start = rows.front().time;
        for (int block = 0;; ++block)
        {
            const float time = start + static_cast<float>(block) * frame.dt;
            while (next < rows.size() && rows[next].time <= time)
                ++next;
            if (next >= rows.size())
                break;
            const TraceRow &a = rows[next - 1], &b = rows[next];
            const float u = (time - a.time) / (std::max)(b.time - a.time, 1e-6f);
            TraceRow row = a; // gears change on their row
            row.rpm      = a.rpm + (b.rpm - a.rpm) * u;
            row.throttle = a.throttle + (b.throttle - a.throttle) * u;
            row.brake    = a.brake + (b.brake - a.brake) * u;
            row.speedKmh = a.speedKmh + (b.speedKmh - a.speedKmh) * u;
            row.slideSpeed = a.slideSpeed + (b.slideSpeed - a.slideSpeed) * u;
            const SE::VehicleTelemetry telemetry = Telemetry(desc, row);
            frame.telemetry = &telemetry;
            sound->Update(frame);
            device.Update();
        }
    }
    device.Shutdown();
    if (!TrimStart(wav, lead))
        return fail(wav, "cannot write");
    std::printf("wrote %s: %.1f s, %s view\n", wav.c_str(), rows.back().time - rows.front().time, viewName.c_str());
    return k_exitSuccess;
}

} // namespace FoxProject
