#include "Dash/VehicleDash.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include "Engine/Renderer/SpirvCompiler.h"

using namespace Sector4;

namespace {

void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

std::string Show(const char* value, const DashState& state, const char* fallback = "")
{
    VehicleDash::Text text;
    text.value = value;
    text.fallback = fallback;
    return VehicleDash::TextFor(text, state);
}

float Level(const char* value, const DashState& state, float rpmMax = 8000.0f, float rpmAlt = 7900.0f)
{
    VehicleDash::Definition definition;
    definition.rpmMin = 7000.0f;
    definition.rpmMax = rpmMax;
    definition.rpmAlt = rpmAlt;
    VehicleDash::Bar bar;
    bar.value = value;
    return VehicleDash::LevelFor(bar, definition, state);
}

// Drives a 1000 m lap at constant speed from `from` metres to the line.
void Drive(LapClock& clock, float from, float speed)
{
    constexpr float k_dt = 0.01f;
    for (float s = from; s < 1000.0f; s += speed * k_dt)
        clock.Update(s, 1000.0f, k_dt);
}

void TestLapClock()
{
    LapClock clock;
    DashState state;
    state.clock = &clock;
    float delta = 0.0f;

    Drive(clock, 600.0f, 50.0f);
    Require(clock.Current() < 0.0f && clock.Laps() == 0, "the run to the line is not a timed lap");
    Require(Show("currentlap", state) == "-:--.---", "no current lap time before the line");

    Drive(clock, 0.0f, 50.0f);
    clock.Update(0.0f, 1000.0f, 0.01f);
    Require(clock.Laps() == 1 && std::fabs(clock.Last() - 20.0f) < 0.05f, "a 1000 m lap at 50 m/s takes 20 s");
    Require(clock.Best() == clock.Last(), "the first lap is the best");

    // Slower: behind the best lap by the time lost so far.
    for (float s = 0.5f; s < 500.0f; s += 0.4f)
        clock.Update(s, 1000.0f, 0.01f);
    Require(clock.Delta(delta) && std::fabs(delta - 2.5f) < 0.1f, "500 m at 40 m/s is 2.5 s behind 50 m/s");
    Require(Show("deltapositive", state)[0] == '+' && Show("deltanegative", state).empty() &&
            Show("deltaneutral", state).empty(), "only the gauge of the delta's sign shows");

    // Reversing over the line drops the lap instead of counting one.
    LapClock back;
    Drive(back, 900.0f, 50.0f);
    back.Update(5.0f, 1000.0f, 0.01f);
    back.Update(995.0f, 1000.0f, 0.01f);
    back.Update(5.0f, 1000.0f, 0.01f);
    Require(back.Laps() == 0, "reversing over the line and crossing it again counts no lap");

    // Put back from the end of the lap to beyond the line.
    LapClock reset;
    Drive(reset, 900.0f, 50.0f);
    Drive(reset, 0.0f, 50.0f);
    reset.Teleport();
    reset.Update(5.0f, 1000.0f, 0.01f);
    Require(reset.Laps() == 0 && reset.Current() < 0.0f, "a reset over the line counts no lap and stops the clock");
}

void TestGauges()
{
    DashState state;
    state.gear = -1;
    Require(Show("gears", state) == "R", "reverse");
    state.gear = 0;
    Require(Show("gears", state) == "N", "neutral");
    state.gear = 4;
    state.speedKmh = -12.6f;
    Require(Show("gears", state) == "4" && Show("speed", state) == "13", "gear and unsigned speed");
    Require(Show("watertempdigit", state, "92") == "92", "a value without a simulation keeps its default");
    Require(Show("bestlap", state) == "-:--.---" && Show("deltaneutral", state) == "-.---",
            "without a track the times are dashes");

    state.rpm = 6500.0f;
    Require(Level("rpmbar", state) < 0.0f, "shift lights are off below their range");
    state.rpm = 7500.0f;
    Require(std::fabs(Level("rpmbar", state) - 0.5f) < 1e-4f && Level("rpmaltbar", state) < 0.0f, "half the lights");
    state.rpm = 9000.0f;
    Require(Level("rpmbar", state) == 1.0f && Level("rpmaltbar", state) == 1.0f, "all lights at the limiter");
    state.rpmLimit = 9000.0f;
    state.rpm = 8000.0f;
    Require(std::fabs(Level("rpmbar", state, -1.0f, 0.0f) - 0.5f) < 1e-4f &&
            Level("rpmaltbar", state, -1.0f, 0.0f) < 0.0f, "a range without an end reaches the engine's limiter");
    Require(Level("tyretempflicon", state) == 0.5f, "an unsimulated temperature is in its working range");
    Require(Level("absleftbar", state) < 0.0f && Level("pitlimitericon", state) < 0.0f, "idle warnings are off");
    state.absActive = true;
    Require(Level("absleftbar", state) == 1.0f, "ABS lamp while ABS works");
}

} // namespace

int main()
{
    SE::SpirvCompiler compiler;
    SE::SpirvShader shader;
    Require(compiler.Compile(std::filesystem::absolute("Assets/Shaders/Dash.hlsl"), "VS_Main", SE::ShaderStage::Vertex, {}, shader) &&
            compiler.Compile(std::filesystem::absolute("Assets/Shaders/Dash.hlsl"), "PS_Main", SE::ShaderStage::Pixel, {}, shader),
            "Dash.hlsl compiles");
    TestLapClock();
    TestGauges();
    std::puts("VehicleDashTests passed");
    return 0;
}
