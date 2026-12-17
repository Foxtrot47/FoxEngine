#include "Engine/Audio/VehicleSound.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

using namespace SE;

namespace {
void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

std::string WriteTemp(const char* name, const std::string& text)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path) << text;
    return path.string();
}

void TestCurves()
{
    const std::vector<SoundCurvePoint> rise = { { 1000.0f, 0.0f, 0.0f }, { 2000.0f, 1.0f, 0.0f } };
    Require(Near(EvaluateSoundCurve(rise, 0.0f), 0.0f), "curve clamps below the first knot");
    Require(Near(EvaluateSoundCurve(rise, 5000.0f), 1.0f), "curve clamps above the last knot");
    Require(Near(EvaluateSoundCurve(rise, 1500.0f), 0.5f), "zero shape is linear");

    // A positive shape bulges above the straight line on rising and falling segments alike.
    const std::vector<SoundCurvePoint> bulgeUp   = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.5f } };
    const std::vector<SoundCurvePoint> bulgeDown = { { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.5f } };
    Require(EvaluateSoundCurve(bulgeUp, 0.5f) > 0.5f, "positive shape bulges a rising segment up");
    Require(EvaluateSoundCurve(bulgeDown, 0.5f) > 0.5f, "positive shape bulges a falling segment up");
    Require(EvaluateSoundCurve({}, 3.0f) == 1.0f, "no points means unity");
}

void TestFactors()
{
    SoundFactor gain;
    gain.constant = 0.5f;
    SoundFactor byRpm;
    byRpm.curve = true;
    byRpm.key   = SoundKey::Rpm;
    byRpm.points = { { 0.0f, 0.0f, 0.0f }, { 8000.0f, 2.0f, 0.0f } };
    SoundFactor bySpeed;
    bySpeed.curve = true;
    bySpeed.key   = SoundKey::Speed;
    bySpeed.points = { { 0.0f, 1.0f, 0.0f }, { 100.0f, 0.0f, 0.0f } };

    const SoundInputs inputs = { 4000.0f, 1.0f, 25.0f };
    Require(Near(EvaluateSoundFactors({ gain, byRpm, bySpeed }, inputs), 0.5f * 1.0f * 0.75f),
            "factors multiply constants and curves, each on its own input");
    Require(Near(EvaluateSoundFactors({}, inputs), 1.0f), "no factors means unity");
}

void TestLoading()
{
    VehicleSoundDesc desc;
    std::string error;
    const std::string good = WriteTemp("fox_sound_good.json", R"({
        "format": "FoxVehicleSound", "version": 2,
        "banks": {
            "outside": { "volume": 0.9, "engine": [
                { "sample": "idle.wav", "loopStart": 12, "cone": [160, 250, 0],
                  "volume": [ 0.5, { "key": "speed", "points": [[0, 1, 0], [50, 0, 0.2]] } ],
                  "pitch": [ { "key": "rpm", "points": [[0, 0, 0], [2000, 1, 0]] } ] } ],
                "transmission": [ { "sample": "whine.wav", "gear": -1,
                  "volume": [ { "key": "transmissionTorque", "points": [[-40, 1, 0], [0, 0, 0]] } ],
                  "pitch": [ { "key": "transmissionRpm", "points": [[0, 0, 0], [4200, 2, 0]] } ] } ] },
            "inside": { "refDistance": 1, "shiftUp": [
                { "options": [ { "sample": "up.wav" } ] },
                { "options": [ { "sample": "pump.wav" } ], "silent": 3 } ] } } })");
    Require(LoadVehicleSoundDesc(good, desc, &error), error.c_str());
    const VehicleSoundBank& outside = desc.banks[VehicleSoundDesc::Outside];
    Require(outside.loops.size() == 2 && outside.loops[0].loopStart == 12 && outside.loops[0].cone &&
                !outside.loops[0].gear,
            "outside engine loop parsed first, for every gear");
    Require(outside.loops[0].volume.size() == 2 && outside.loops[0].volume[1].key == SoundKey::Speed,
            "speed key parsed");
    Require(outside.loops[1].gear == -1 && outside.loops[1].volume[0].key == SoundKey::TransmissionTorque &&
                outside.loops[1].pitch[0].key == SoundKey::TransmissionRpm,
            "transmission loop parsed after the engine loops with its gear and keys");
    Require(Near(outside.refDistance, VehicleSoundBank::k_defaultRefDistance), "refDistance defaults");
    const VehicleSoundBank& inside = desc.banks[VehicleSoundDesc::Inside];
    Require(inside.shiftUp.size() == 2 && inside.shiftUp[0].silent == 0 && inside.shiftUp[1].silent == 3 &&
                inside.shiftUp[1].options.size() == 1,
            "inside shiftUp choices parsed with their silent outcomes");

    const std::string tires = WriteTemp("fox_sound_tires.json", R"({
        "format": "FoxVehicleSound", "version": 2,
        "banks": { "outside": { "tires": [
            { "sample": "skid.wav", "volume": [ { "key": "slipSpeed", "points": [[9, 0, 0], [50, 1, 0]] },
                                                 { "key": "availForce", "points": [[200, 0, 0], [13000, 1.6, 0]] } ] },
            { "sample": "skid.wav", "wheel": 2, "volume": [ { "key": "abs", "points": [[0, 1, 0], [1, 0.2, 0]] } ] } ] } } })");
    Require(LoadVehicleSoundDesc(tires, desc, &error), error.c_str());
    const std::vector<VehicleSoundClip>& skids = desc.banks[VehicleSoundDesc::Outside].loops;
    Require(skids.size() == 2 && skids[0].wheel == -1 && skids[1].wheel == 2 &&
                skids[0].volume[0].key == SoundKey::SlipSpeed && skids[0].volume[1].key == SoundKey::AvailForce &&
                skids[1].volume[0].key == SoundKey::Abs,
            "tire loops parsed with their wheel (none = whole car) and keys");
    SoundInputs sliding;
    sliding.slipSpeed  = 30.0f;
    sliding.availForce = 6600.0f;
    Require(Near(EvaluateSoundFactors(skids[0].volume, sliding), (21.0f / 41.0f) * 0.8f),
            "tire volume multiplies the slide-speed and available-force curves");

    const std::string badWheel = WriteTemp("fox_sound_badwheel.json", R"({
        "format": "FoxVehicleSound", "version": 2,
        "banks": { "outside": { "tires": [ { "sample": "skid.wav", "wheel": 4 } ] } } })");
    Require(!LoadVehicleSoundDesc(badWheel, desc, &error) && error.find("wheel") != std::string::npos,
            "a wheel index outside 0..3 is rejected and named");

    const std::string badKey = WriteTemp("fox_sound_badkey.json", R"({
        "format": "FoxVehicleSound", "version": 2,
        "banks": { "outside": { "engine": [ { "sample": "a.wav",
            "volume": [ { "key": "gear", "points": [[0, 1, 0]] } ] } ] } } })");
    Require(!LoadVehicleSoundDesc(badKey, desc, &error) && error.find("key") != std::string::npos,
            "an unknown curve key is rejected and named");

    const std::string unsorted = WriteTemp("fox_sound_unsorted.json", R"({
        "format": "FoxVehicleSound", "version": 2,
        "banks": { "outside": { "engine": [ { "sample": "a.wav",
            "volume": [ { "key": "rpm", "points": [[2000, 1, 0], [1000, 0, 0]] } ] } ] } } })");
    Require(!LoadVehicleSoundDesc(unsorted, desc, &error), "decreasing knots are rejected");

    const std::string noOutside = WriteTemp("fox_sound_nooutside.json", R"({
        "format": "FoxVehicleSound", "version": 2, "banks": { "inside": {} } })");
    Require(!LoadVehicleSoundDesc(noOutside, desc, &error), "banks.outside is required");
}
} // namespace

int main()
{
    TestCurves();
    TestFactors();
    TestLoading();
    std::puts("VehicleSoundTests passed");
    return 0;
}
