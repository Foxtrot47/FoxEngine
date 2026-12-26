#include "Engine/Audio/LmuVehicleSound.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <nlohmann/json.hpp>
#include "Engine/Audio/AudioClip.h"
#include "Engine/Audio/AudioDevice.h"
#include "Engine/Physics/Vehicle/Vehicle.h"

using namespace SE;
using namespace SE::LmuAudio;

namespace {

void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

bool Near(float a, float b, float tolerance = 1e-4f) { return std::fabs(a - b) < tolerance; }

void TestCurves()
{
    const auto at = [](float y0, float y1, float shape, float x) {
        return EvaluateCurve({ { 0.0f, y0, 0.0f }, { 10.0f, y1, shape } }, x);
    };
    // Hand-computed from the game's formula at a quarter of the segment.
    Require(Near(at(0, 1, 0, 2.5f), 0.25f), "shape 0 is linear");
    Require(Near(at(0, 1, 1, 2.5f), 0.75f), "shape 1: t' = sqrt(t), y = 2t'(1-t') + t'^2");
    Require(Near(at(0, 1, -1, 2.5f), 0.0179492f), "shape -1: t' = 1 - sqrt(1-t), y = t'^2");
    Require(Near(at(1, 0, 1, 2.5f), 0.9820508f), "falling segments mirror the shape");
    Require(at(0.2f, 1, 0, -5.0f) == 0.2f && at(0.2f, 1, 0, 50.0f) == 1.0f, "ends hold");
    Require(EvaluateCurve({ { 5.0f, 0.4f, 0.0f } }, 100.0f) == 0.4f && EvaluateCurve({}, 1.0f) == 1.0f,
            "one key is a constant, none is unity");
}

void TestGains()
{
    // Reference 3 m; rolloff factors 0.45 (default) and 0.135 (the inside banks' 0.003).
    Require(Near(DistanceGain(1.0f, 0.01f, 13.0f), 3.0f / 7.5f), "the outside bank's falloff");
    Require(DistanceGain(-1.0f, 0.0f, 13.0f) == DistanceGain(1.0f, 0.01f, 13.0f), "unset values use the defaults");
    Require(Near(DistanceGain(1.0f, 0.003f, 13.0f), 3.0f / 4.35f), "the inside bank fades slower");
    Require(DistanceGain(1.0f, 0.01f, 0.0f) > 1.0f, "gain grows inside the reference distance");
    Require(CrossfadeGain(0.0f, 0.75f) == 0.0f && CrossfadeGain(1.0f, 0.75f) == 1.0f &&
                Near(CrossfadeGain(0.5f, 0.75f), 0.3125f), "crossfade curve");
}

std::string WriteTree(const std::filesystem::path& directory, const std::string& insideEvents)
{
    const std::string path = (directory / "tree-snd.json").string();
    std::ofstream(path) << R"({ "events": [ { "bank": { "name": "inside", "events": [)" << insideEvents
                        << R"(] } }, { "bank": { "name": "outside", "events": [] } } ] })";
    return path;
}

void TestParsing(const std::filesystem::path& directory)
{
    Tree tree;
    std::string error;
    const std::string path = WriteTree(directory, R"(
        { "loop": { "name": "rain", "volume": { "key": "rainHeavy", "value": [[0, 0, 0]] } } },
        { "multi": { "name": "skid", "events": [ { "template": { "find": "XX", "replace": ["FL", "FR", "RL", "RR"],
            "event": { "crossfade": { "bankKey": "terrainXX", "position": "wheelXX", "allowEmpty": true, "time": 0.05,
                "events": [ { "loop": { "name": "road", "sample": "skid.wav",
                    "volume": { "key": "slipSpeedXX", "value": [[25, 3.3, 0], [3.5, 0, 0]] } } } ] } } } } ] } },
        { "loop": { "position": [1, 2, 3], "direction": [180, 0, 0] } })");
    if (!LoadTree(path, tree, &error))
        std::fprintf(stderr, "%s\n", error.c_str());
    const auto& events = tree.banks[Inside].children;
    Require(events.size() == 2, "events without an engine input are dropped");
    Require(events[0].children.size() == 4, "a template gives one node per wheel");
    const Node& rr = events[0].children[3];
    Require(rr.bankKey == BankKey::Terrain && rr.bankWheel == 3 && rr.anchorWheel == 3 && rr.allowEmpty,
            "the wheel name reaches keys and positions");
    const Factor& volume = rr.children[0].volume;
    Require(volume.var == Var::SlipSpeed && volume.wheel == 3 && volume.keys.front().x == 3.5f, "curves sort by x");
    Require(events[1].offset.x == -1.0f && events[1].offset.z == -3.0f && Near(events[1].direction.z, -1.0f),
            "rF2 axes convert to the engine's");

    Require(!LoadTree(WriteTree(directory, R"({ "loop": { "name": "x", "pitch": { "key": "nope", "value": [[0, 0]] } } })"),
                      tree, &error) && error.find("inside/x") != std::string::npos,
            "an unknown variable names its event");
}

// Peak level the tree gives with one constant 0.5 sample, rendered offline.
float RenderPeak(const std::filesystem::path& directory, const std::string& insideEvents, float rpm, int gear,
                 float transmissionGain = 1.0f, float outsideGain = 0.0f,
                 VehicleListenerView view = VehicleListenerView::Cockpit)
{
    const std::string out = (directory / "render.wav").string();
    {
        AudioDevice device;
        Require(device.Init({ out }), "the offline device opens");
        LmuVehicleSound sound;
        VehicleSoundDesc soundDesc;
        soundDesc.lmuTree = WriteTree(directory, insideEvents);
        soundDesc.transmissionGain = transmissionGain;
        soundDesc.transmissionOutsideGain = outsideGain;
        std::string error;
        VehicleDesc desc;
        Require(sound.Init(device, soundDesc, desc, &error), error.c_str());
        VehicleTelemetry telemetry;
        telemetry.engineRpm = rpm;
        telemetry.gear = gear;
        VehicleSoundFrame frame;
        frame.telemetry = &telemetry;
        frame.view = view;
        frame.dt = device.OfflineBlockSeconds();
        DirectX::XMStoreFloat4x4(&frame.world, DirectX::XMMatrixTranslation(0.0f, 0.0f, 1.0f));
        device.SetListener({});
        for (int i = 0; i < 40; ++i)
        {
            sound.Update(frame);
            device.Update();
        }
    }
    AudioClip clip;
    Require(LoadWav(out, clip), "the render is a WAV");
    int peak = 0;
    for (size_t i = clip.samples.size() / 2; i < clip.samples.size(); ++i)
        peak = (std::max)(peak, std::abs(static_cast<int>(clip.samples[i])));
    return static_cast<float>(peak) / 32768.0f;
}

void TestRendering(const std::filesystem::path& directory)
{
    { // 0.1 s of constant 0.5 at 48 kHz, mono 16-bit
        const uint32_t frames = 4800, bytes = frames * 2, riff = 36 + bytes, fmt = 16, rate = 48000, byteRate = 96000;
        const uint16_t pcm = 1, mono = 1, align = 2, bits = 16;
        std::ofstream wav(directory / "dc.wav", std::ios::binary);
        const auto put = [&wav](const auto& v) { wav.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
        wav << "RIFF"; put(riff); wav << "WAVEfmt "; put(fmt); put(pcm); put(mono); put(rate); put(byteRate);
        put(align); put(bits); wav << "data"; put(bytes);
        for (uint32_t i = 0; i < frames; ++i)
            put(static_cast<int16_t>(16384));
    }
    const std::string loop = R"({ "loop": { "sample": "dc.wav", "volume": { "key": "engineRPM", "value": [[0, 0, 0], [8000, 1, 0]] } } })";
    const float full = RenderPeak(directory, loop, 8000.0f, 1);
    Require(full > 0.2f, "a loop is audible");
    Require(Near(RenderPeak(directory, loop, 4000.0f, 1), 0.5f * full, 0.01f), "volume follows its curve");
    const std::string gears = R"({ "multibank": { "bankKey": "gear", "allowEmpty": true, "events": [
        { "loop": { "name": "1", "sample": "dc.wav", "volume": 0.5 } }, { "loop": { "name": "2", "sample": "dc.wav" } } ] } })";
    Require(Near(RenderPeak(directory, gears, 1000.0f, 1), 0.5f * full, 0.01f) &&
                Near(RenderPeak(directory, gears, 1000.0f, 2), full, 0.01f) &&
                RenderPeak(directory, gears, 1000.0f, 3) == 0.0f, "a gear bank plays the engaged gear only");
    const auto named = [](const char* name) {
        return std::string(R"({ "multi": { "name": ")") + name +
               R"(", "volume": 0.5, "events": [ { "loop": { "sample": "dc.wav" } } ] } })";
    };
    Require(Near(RenderPeak(directory, named("transmission"), 1000.0f, 1, 1.5f), 0.75f * full, 0.01f) &&
                Near(RenderPeak(directory, named("engine"), 1000.0f, 1, 1.5f), 0.5f * full, 0.01f),
            "the transmission gain scales the transmission only");
    const auto outside = [&](const char* name, float gain) {
        return RenderPeak(directory, named(name), 1000.0f, 1, 1.0f, gain, VehicleListenerView::Chase);
    };
    const float whine = outside("transmission", 1.0f);
    Require(whine > 0.02f && Near(outside("transmission", 0.5f), 0.5f * whine, 0.01f), "the whine is heard outside");
    Require(outside("transmission", 0.0f) == 0.0f && outside("engine", 1.0f) == 0.0f, "nothing else moves outside");
}

void TestRoadCars()
{
    const auto parse = [](const char* text) {
        VehicleSoundDesc desc;
        std::string error;
        Require(ParseVehicleSoundDesc(nlohmann::json::parse(text), ".", desc, &error), error.c_str());
        return desc;
    };
    const VehicleSoundDesc race = parse(R"({ "format": "lmu", "tree": "a.json" })");
    Require(race.transmissionGain > 1.0f && race.transmissionOutsideGain > 0.0f, "race cars whine more, also outside");
    const VehicleSoundDesc road = parse(R"({ "format": "lmu", "tree": "a.json", "roadCar": true })");
    Require(road.transmissionGain == 1.0f && road.transmissionOutsideGain == 0.0f, "road cars sound as in the game");
    const VehicleSoundDesc set = parse(R"({ "format": "lmu", "tree": "a.json", "roadCar": true, "transmissionGain": 2 })");
    Require(set.transmissionGain == 2.0f, "a car's own gain wins");
    VehicleSoundDesc bad;
    Require(!ParseVehicleSoundDesc(nlohmann::json::parse(R"({ "format": "lmu", "tree": "a", "transmissionOutsideGain": -1 })"),
                                   ".", bad), "a negative gain is an error");
}

void TestPorsche()
{
    const char* path = "Assets/Vehicles/Porsche911GT3R/Audio/992GT3R-24-snd.json";
    if (!std::filesystem::exists(path))
    {
        std::puts("skipped: the Porsche's sounds are not exported here");
        return;
    }
    Tree tree;
    std::string error;
    if (!LoadTree(path, tree, &error))
        std::fprintf(stderr, "%s\n", error.c_str());
    Require(tree.banks[Inside].children.size() > 10 && tree.banks[Outside].children.size() > 5, "the real tree loads");
}

} // namespace

int main()
{
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "FoxLmuSoundTests";
    std::filesystem::create_directories(directory);
    TestCurves();
    TestGains();
    TestParsing(directory);
    TestRendering(directory);
    TestRoadCars();
    TestPorsche();
    std::filesystem::remove_all(directory);
    std::puts("LmuSoundTests passed");
    return 0;
}
