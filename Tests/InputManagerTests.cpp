#include "Engine/Input/ActionMap.h"
#include "Engine/Input/InputManager.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

void Require(bool value, const char* message)
{
    if (value)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

bool Near(float a, float b, float tolerance = 1e-4f)
{
    return std::fabs(a - b) < tolerance;
}

using RawPads = std::array<SE::GamepadRawInput, SE::k_MaxGamepads>;

SE::GamepadRawInput IdlePad()
{
    SE::GamepadRawInput pad;
    pad.connected = true;
    return pad;
}

void TestFallbackWhenSlotZeroDisconnected()
{
    SE::InputManager input;
    RawPads raw{};
    raw[1] = IdlePad();
    raw[1].leftX = 20000;

    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 1, "active pad should fall back to first connected slot");
    Require(input.GetActiveGamepad().connected, "active pad should report connected");
    Require(input.GetActiveGamepad().leftX > 0.4f, "active pad should expose slot 1 axes");

    raw[0] = IdlePad();
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 1, "connecting an idle pad must not steal active pad");

    raw[1] = SE::GamepadRawInput{};
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 0, "disconnecting active pad falls back to connected slot 0");

    raw[0] = SE::GamepadRawInput{};
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 0, "all disconnected defaults active index to 0");
    Require(!input.GetActiveGamepad().connected, "disconnected active pad reports not connected");
}

void TestWheelIsReportedUntilUnplugged()
{
    SE::InputManager input;
    RawPads raw{};
    raw[0] = IdlePad();
    raw[0].isWheel = true;
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepad().isWheel, "a wheel should be reported as one");

    raw[0] = SE::GamepadRawInput{};
    input.UpdateGamepads(raw);
    Require(!input.GetActiveGamepad().isWheel, "an unplugged wheel should not be reported");
}

void TestSwitchBetweenTwoConnectedControllers()
{
    SE::InputManager input;
    RawPads raw{};
    raw[0] = IdlePad();
    raw[1] = IdlePad();

    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 0, "default active pad is 0 when both are idle");

    raw[1].leftX = -24000;
    raw[1].rightTrigger = 200;
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 1, "moving stick/trigger on pad 1 switches active pad");
    Require(input.GetActiveGamepad().leftX < -0.5f, "active pad exposes pad 1 leftX");
    Require(input.GetActiveGamepad().rightTrigger > 0.5f, "active pad exposes pad 1 rightTrigger");

    raw[1] = IdlePad();
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 1, "releasing pad 1 keeps pad 1 active");

    raw[0].rightY = 25000;
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 0, "moving right stick on pad 0 switches back to pad 0");
    Require(input.GetActiveGamepad().rightY > 0.5f, "active pad exposes pad 0 rightY");

    raw[0] = IdlePad();
    raw[1].buttons = SE::GamepadButton::A;
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 1, "button press on pad 1 switches active pad");
    Require(input.GetActiveGamepad().IsButtonPressed(SE::GamepadButton::A), "button press edge preserved");
}

void TestIdleDriftDoesNotStealActivePad()
{
    SE::InputManager input;
    RawPads raw{};
    raw[0] = IdlePad();
    raw[1] = IdlePad();
    // Simulate minor constant stick drift (~0.05 normalized past deadzone) on pad 0.
    raw[0].leftX = static_cast<int16_t>(XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE + 1200);

    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 0, "initial active pad is 0");

    raw[1].leftTrigger = 180;
    input.UpdateGamepads(raw);
    Require(input.GetActiveGamepadIndex() == 1, "pad 1 takes over despite minor drift on pad 0");

    raw[1] = IdlePad();
    for (int frame = 0; frame < 10; ++frame)
    {
        input.UpdateGamepads(raw);
        Require(input.GetActiveGamepadIndex() == 1, "minor static drift on pad 0 must not steal focus");
    }
}

void TestNormalizationBoundsAndActionMap()
{
    SE::InputManager input;
    SE::ActionMap actions;
    for (uint32_t pad = 0; pad < SE::k_MaxGamepads; ++pad)
        actions.BindGamepad("shift_up", SE::GamepadButton::RightShoulder, pad);

    RawPads raw{};
    raw[0] = IdlePad();
    raw[1] = IdlePad();
    raw[1].leftX = INT16_MIN;
    raw[1].rightX = INT16_MAX;
    raw[1].leftTrigger = 255;
    raw[1].buttons = SE::GamepadButton::RightShoulder;

    input.UpdateGamepads(raw);
    actions.Update(input);

    Require(input.GetActiveGamepadIndex() == 1, "pad 1 active");
    Require(Near(input.GetActiveGamepad().leftX, -1.0f), "INT16_MIN clamps cleanly to -1.0");
    Require(Near(input.GetActiveGamepad().rightX, 1.0f), "INT16_MAX normalizes to 1.0");
    Require(Near(input.GetActiveGamepad().leftTrigger, 1.0f), "255 trigger normalizes to 1.0");
    Require(actions.IsPressed("shift_up") && actions.IsHeld("shift_up"),
            "action map still fires on pad 1 alongside active pad axes");
}

} // namespace

int main()
{
    TestFallbackWhenSlotZeroDisconnected();
    TestWheelIsReportedUntilUnplugged();
    TestSwitchBetweenTwoConnectedControllers();
    TestIdleDriftDoesNotStealActivePad();
    TestNormalizationBoundsAndActionMap();
    std::puts("InputManagerTests: all passed");
    return 0;
}
