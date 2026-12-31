#include "Engine/Audio/VehicleSound.h"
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
#include "Engine/Physics/Surface.h"
#include "Engine/Physics/Vehicle/Vehicle.h"

using namespace SE;
using namespace SE::SoundTree;

namespace {

#ifdef FOX_FMOD
constexpr bool k_canRender = true;
#else
constexpr bool k_canRender = false; // built without an audio backend
#endif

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
    // Hand-computed at a quarter of the segment.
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
    Require(Near(DistanceGain(3.0f, 0.45f, 13.0f), 3.0f / 7.5f), "gain falls with rolloff past the reference");
    Require(Near(DistanceGain(5.0f, 1.0f, 40.0f), 0.125f), "rolloff 1 is inverse distance");
    Require(DistanceGain(3.0f, 0.45f, 0.0f) > 1.0f, "gain grows inside the reference distance");
    Require(CrossfadeGain(0.0f, 0.75f) == 0.0f && CrossfadeGain(1.0f, 0.75f) == 1.0f &&
                Near(CrossfadeGain(0.5f, 0.75f), 0.3125f), "crossfade curve");
}

std::string WriteSound(const std::filesystem::path& path, const std::string& inside, const std::string& outside = "")
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << R"({ "format": "FoxSound", "version": 1, "filters": { "dull": { "gain": 0.5 } },
        "inside": { "events": [)" << inside << R"(] }, "outside": { "events": [)" << outside << "] } }";
    return path.string();
}

void TestParsing(const std::filesystem::path& directory)
{
    Tree tree;
    std::string error;
    const std::filesystem::path path = directory / "car/sound.json";
    if (!Load(WriteSound(path, R"(
        { "type": "crossfade", "name": "skid", "select": "surface", "wheel": "RR", "anchor": "wheelRR",
          "allowEmpty": true, "fadeTime": 0.05, "filter": "dull", "events": [
            { "type": "loop", "name": "road", "sample": "skid.wav", "stereo": true,
              "volume": { "input": "slideSpeed", "wheel": "RR", "curve": [[25, 3.3], [3.5, 0]] } } ] },
        { "type": "burst", "position": [1, 2, 3], "yaw": 180 })"), tree, &error))
        std::fprintf(stderr, "%s\n", error.c_str());
    const auto& events = tree.banks[Inside].children;
    Require(events.size() == 2, "both events load");
    const Node &skid = events[0], &road = skid.children.at(0);
    Require(skid.select == Selector::Surface && skid.selectWheel == 3 && skid.anchorWheel == 3 && skid.allowEmpty &&
                skid.filter == "dull", "a crossfade keeps its selection, place and filter");
    Require(road.volume.input == Input::SlideSpeed && road.volume.wheel == 3 && road.volume.keys.front().x == 3.5f,
            "curves sort by x");
    Require(road.stereo && std::filesystem::path(road.sample) == directory / "car/skid.wav",
            "samples resolve beside the file");
    Require(events[1].offset.x == 1.0f && Near(events[1].direction.z, -1.0f), "yaw 180 faces rearward");

    const auto rejects = [&](const char* event, const char* reason) {
        return !Load(WriteSound(path, event), tree, &error) && error.find(reason) != std::string::npos;
    };
    Require(rejects(R"({ "type": "loop", "name": "x", "pitch": { "input": "nope", "curve": [[0, 0]] } })", "inside/x"),
            "an unknown input names its event");
    Require(rejects(R"({ "type": "loop", "volume": { "input": "slideSpeed", "curve": [[0, 0]] } })", "needs a wheel"),
            "a wheel input without a wheel is an error");
    Require(rejects(R"({ "type": "loop", "gain": 1 })", "gain"), "an unknown key is an error");
    Require(rejects(R"({ "type": "loop", "filter": "nope" })", "nope"), "an unknown filter is an error");
}

void TestSoundSet(const std::filesystem::path& directory)
{
    WriteSound(directory / "base/sound.json", R"(
        { "type": "multi", "name": "skid", "events": [ { "type": "loop", "sample": "a.wav", "loopStart": 9,
          "randomStart": 7, "volume": { "input": "slideSpeed", "wheel": "FL", "curve": [[0, 0], [10, 2]] } } ] },
        { "type": "loop", "name": "wind", "sample": "b.wav", "loopStart": 9 })");
    const std::string path = (directory / "set.json").string();
    const auto load = [&](const std::string& body, Tree& tree, std::string* error = nullptr,
                          std::vector<std::string>* files = nullptr) {
        std::ofstream(path) << R"({ "format": "FoxSoundSet", "version": 1, "base": "base/sound.json")" << body << "}";
        return Load(path, tree, error, files);
    };
    Tree tree;
    std::string error;
    std::vector<std::string> files;
    if (!load(R"(, "inside": { "volume": 0.5, "events": { "skid": { "volume": 3, "pitch": 1.2 } } },
                  "samples": { "a.wav": "mine/squeal.wav" })", tree, &error, &files))
        std::fprintf(stderr, "%s\n", error.c_str());
    Require(tree.banks[Inside].children.size() == 2, "a sound set keeps its base's events");
    const Node &bank = tree.banks[Inside], &skid = bank.children[0], &wind = bank.children[1];
    Require(Near(bank.volume.constant, 0.5f) && Near(skid.volume.constant, 3.0f) && Near(skid.pitch.constant, 1.2f) &&
                Near(wind.volume.constant, 1.0f),
            "a sound set scales a view and single events");
    const Node& loop = skid.children[0];
    Require(std::filesystem::path(loop.sample) == directory / "mine/squeal.wav" && loop.loopStart == 0 &&
                loop.randomStart == 0 && loop.volume.keys.size() == 2,
            "a replaced recording drops the old one's loop points and keeps its curves");
    Require(std::filesystem::path(wind.sample) == directory / "base/b.wav" && wind.loopStart == 9,
            "other recordings come from the base's directory");
    Require(files.size() == 2, "the set and its base are reported");

    Require(!load(R"(, "samples": { "nope.wav": "x.wav" })", tree, &error) && error.find("nope.wav") != std::string::npos,
            "replacing an unknown recording is an error");
    Require(!load(R"(, "inside": { "events": { "skidd": { "volume": 1 } } })", tree, &error) &&
                error.find("skidd") != std::string::npos,
            "an unknown event is an error");
    Require(!load(R"(, "inside": { "gain": 1 })", tree, &error) && error.find("gain") != std::string::npos,
            "an unknown key is an error");
}

struct Scenario
{
    std::string         inside, outside, environment;
    float               rpm = 1000.0f;
    int                 gear = 1;
    float               transmissionGain = 1.0f, transmissionOutsideGain = 0.0f;
    VehicleListenerView view = VehicleListenerView::Cockpit;
    float               distance = 1.0f; // of the car ahead of the listener
    SurfaceType         surface = SurfaceType::Road;
    float               suspensionSpeed = 0.0f;
};

// Peak level a sound gives, rendered offline from a constant 0.5 sample.
float RenderPeak(const std::filesystem::path& directory, const Scenario& s)
{
    const std::string out = (directory / "render.wav").string();
    {
        AudioDevice device;
        Require(device.Init({ out }), "the offline device opens");
        VehicleSoundDesc soundDesc;
        soundDesc.sound = WriteSound(directory / "sound.json", s.inside, s.outside);
        if (!s.environment.empty())
            soundDesc.environment = WriteSound(directory / "environment.json", s.environment);
        soundDesc.transmissionGain = s.transmissionGain;
        soundDesc.transmissionOutsideGain = s.transmissionOutsideGain;
        std::string error;
        const auto sound = VehicleSound::Create(device, soundDesc, VehicleDesc{}, &error);
        Require(sound != nullptr, error.c_str());
        SurfaceTable surfaces;
        SurfaceProperties ground;
        ground.type = s.surface;
        surfaces.Set("ground", ground);
        VehicleTelemetry telemetry;
        telemetry.engineRpm = s.rpm;
        telemetry.gear = s.gear;
        for (WheelTelemetry& wheel : telemetry.wheels)
        {
            wheel.surface = InternSurface("ground");
            wheel.suspensionVelocity = s.suspensionSpeed;
        }
        VehicleSoundFrame frame;
        frame.telemetry = &telemetry;
        frame.surfaces = &surfaces;
        frame.view = s.view;
        frame.dt = device.OfflineBlockSeconds();
        DirectX::XMStoreFloat4x4(&frame.world, DirectX::XMMatrixTranslation(0.0f, 0.0f, s.distance));
        device.SetListener({});
        for (int i = 0; i < 40; ++i)
        {
            sound->Update(frame);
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

// A WAV of constant 0.5 at 48 kHz, mono 16-bit.
void WriteTone(const std::filesystem::path& path, uint32_t frames)
{
    const uint32_t bytes = frames * 2, riff = 36 + bytes, fmt = 16, rate = 48000, byteRate = 96000;
    const uint16_t pcm = 1, mono = 1, align = 2, bits = 16;
    std::ofstream wav(path, std::ios::binary);
    const auto put = [&wav](const auto& v) { wav.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
    wav << "RIFF"; put(riff); wav << "WAVEfmt "; put(fmt); put(pcm); put(mono); put(rate); put(byteRate);
    put(align); put(bits); wav << "data"; put(bytes);
    for (uint32_t i = 0; i < frames; ++i)
        put(static_cast<int16_t>(16384));
}

void TestRendering(const std::filesystem::path& directory)
{
    WriteTone(directory / "dc.wav", 4800);
    WriteTone(directory / "long.wav", 48000);
    const auto inside = [&](const std::string& events, const auto& change) {
        Scenario s;
        s.inside = events;
        change(s);
        return RenderPeak(directory, s);
    };
    const auto nothing = [](Scenario&) {};

    const std::string loop = R"({ "type": "loop", "sample": "dc.wav",
        "volume": { "input": "engineRpm", "curve": [[0, 0], [8000, 1]] } })";
    const float full = inside(loop, [](Scenario& s) { s.rpm = 8000.0f; });
    Require(full > 0.2f, "a loop is audible");
    Require(Near(inside(loop, [](Scenario& s) { s.rpm = 4000.0f; }), 0.5f * full, 0.01f), "volume follows its curve");

    const std::string gears = R"({ "type": "switch", "select": "gear", "allowEmpty": true, "events": [
        { "type": "loop", "name": "1", "sample": "dc.wav", "volume": 0.5 },
        { "type": "loop", "name": "2", "sample": "dc.wav" } ] })";
    Require(Near(inside(gears, nothing), 0.5f * full, 0.01f) &&
                Near(inside(gears, [](Scenario& s) { s.gear = 2; }), full, 0.01f) &&
                inside(gears, [](Scenario& s) { s.gear = 3; }) == 0.0f, "a gear switch plays the engaged gear only");
    const std::string surfaces = R"({ "type": "switch", "select": "surface", "wheel": "Avg", "events": [
        { "type": "loop", "name": "road", "sample": "dc.wav", "volume": 0.5 },
        { "type": "loop", "name": "rumble", "sample": "dc.wav" } ] })";
    Require(Near(inside(surfaces, nothing), 0.5f * full, 0.01f) &&
                Near(inside(surfaces, [](Scenario& s) { s.surface = SurfaceType::Kerb; }), full, 0.01f),
            "a surface switch follows the ground");

    const auto named = [](const char* name) {
        return std::string(R"({ "type": "loop", "sample": "dc.wav", "volume": 0.5, "name": ")") + name + R"(" })";
    };
    const auto louder = [](Scenario& s) { s.transmissionGain = 1.5f; };
    Require(Near(inside(named("transmission"), louder), 0.75f * full, 0.01f) &&
                Near(inside(named("engine"), louder), 0.5f * full, 0.01f),
            "the transmission gain scales the transmission only");
    const auto outside = [&](const char* name, float gain) {
        return inside(named(name), [&](Scenario& s) {
            s.transmissionOutsideGain = gain;
            s.view = VehicleListenerView::Chase;
        });
    };
    const float whine = outside("transmission", 1.0f);
    Require(whine > 0.02f && Near(outside("transmission", 0.5f), 0.5f * whine, 0.01f), "the whine is heard outside");
    Require(outside("transmission", 0.0f) == 0.0f && outside("engine", 1.0f) == 0.0f, "nothing else moves outside");

    const std::string rattle = R"({ "type": "burst", "name": "bodyRattle", "sample": "long.wav" })";
    Require(inside(rattle, nothing) == 0.0f, "the bodywork is quiet on a smooth road");
    Require(inside(rattle, [](Scenario& s) { s.suspensionSpeed = 0.5f; }) > 0.2f, "bumps rattle the bodywork");
}

void TestDistance(const std::filesystem::path& directory)
{
    const auto render = [&](const char* extra, float distance) {
        Scenario s;
        s.inside = std::string(R"({ "type": "loop", "sample": "dc.wav", "volume": 0.4, "refDistance": 5, )") + extra + " }";
        s.distance = distance;
        return RenderPeak(directory, s);
    };
    const float limited = render(R"("gainLimit": 1)", 5.0f);
    Require(limited > 0.1f && Near(render(R"("gainLimit": 1)", 2.0f), limited, 0.01f),
            "a gain limit holds the level inside the reference distance");
    Require(Near(render(R"("gainLimit": 1)", 20.0f), 0.25f * limited, 0.01f), "and leaves the falloff");
    const float stereo = render(R"("stereo": true)", 1.0f);
    Require(stereo > 0.1f && Near(render(R"("stereo": true)", 40.0f), stereo, 0.01f),
            "stereo recordings play as recorded at any distance");
}

void TestEnvironment(const std::filesystem::path& directory)
{
    const auto loop = [](const char* name, const char* volume) {
        return std::string(R"({ "type": "loop", "sample": "dc.wav", "name": ")") + name + R"(", "volume": )" + volume + "}";
    };
    Scenario s;
    s.inside = loop("engine", "0.2") + "," + loop("wind", "0.6");
    const float own = RenderPeak(directory, s);
    s.environment = loop("wind", "0.2");
    Require(Near(RenderPeak(directory, s), 0.5f * own, 0.01f), "an environment replaces the car's equally named events");
    s.environment = R"({ "type": "loop", "sample": "dc.wav", "name": "wind", "volume": 0.4, "filter": "dull" })";
    Require(Near(RenderPeak(directory, s), 0.5f * own, 0.01f), "and brings its own filters");
}

void TestDefinition()
{
    const auto parse = [](const char* text) {
        VehicleSoundDesc desc;
        std::string error;
        Require(ParseVehicleSoundDesc(nlohmann::json::parse(text), "cars/x", desc, &error), error.c_str());
        return desc;
    };
    const VehicleSoundDesc race = parse(R"({ "sound": "Audio/a.json", "environment": "Assets/b.json" })");
    Require(race.sound == "cars/x/Audio/a.json" && race.environment == "Assets/b.json",
            "the sound lies with the car, the environment in the project");
    Require(race.transmissionGain > 1.0f && race.transmissionOutsideGain > 0.0f, "race cars whine more, also outside");
    const VehicleSoundDesc road = parse(R"({ "sound": "a.json", "roadCar": true })");
    Require(road.transmissionGain == 1.0f && road.transmissionOutsideGain == 0.0f, "road cars sound as recorded");
    Require(parse(R"({ "sound": "a.json", "roadCar": true, "transmissionGain": 2 })").transmissionGain == 2.0f,
            "a car's own gain wins");
    VehicleSoundDesc bad;
    Require(!ParseVehicleSoundDesc(nlohmann::json::parse(R"({ "sound": "a", "transmissionOutsideGain": -1 })"), ".", bad),
            "a negative gain is an error");
    Require(!ParseVehicleSoundDesc(nlohmann::json::parse(R"({ "sound": "a", "tree": "b" })"), ".", bad),
            "an unknown key is an error");
}

} // namespace

int main()
{
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "FoxVehicleSoundTests";
    std::filesystem::create_directories(directory);
    TestCurves();
    TestGains();
    TestParsing(directory);
    TestSoundSet(directory);
    if (k_canRender)
    {
        TestRendering(directory);
        TestDistance(directory);
        TestEnvironment(directory);
    }
    TestDefinition();
    std::filesystem::remove_all(directory);
    std::puts("VehicleSoundTests passed");
    return 0;
}
