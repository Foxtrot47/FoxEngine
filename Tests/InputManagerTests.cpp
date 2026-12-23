#include "Engine/Input/ActionMap.h"
#include "Engine/Input/InputManager.h"
#include <SDL3/SDL.h>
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
    raw[0].leftX = 7849 + 1200;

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

SE::KeyCode Code(const char* name)
{
    SE::KeyCode code;
    Require(SE::ParseKeyName(name, code), name);
    Require(SE::KeyName(code) == name, "KeyName inverts ParseKeyName");
    return code;
}

void TestAnalogActionsAndSets()
{
    SE::InputAction steer, move, throttle, pause;
    steer.name = "steer";
    steer.x = { { Code("D"), Code("Gamepad.LeftX") }, { Code("A") } };
    move.name = "move";
    move.vector = true;
    move.x = steer.x;
    move.y = { { Code("W"), Code("Gamepad.LeftY") }, { Code("S") } };
    throttle.name = "throttle";
    throttle.x.positive = { Code("Up"), Code("Gamepad.RightTrigger") };
    pause.name = "pause";
    pause.x.positive = { Code("Escape") };
    SE::ActionMap actions;
    actions.SetActions({ steer, move, throttle, pause },
                       { { "driving", { "steer", "throttle" } }, { "on_foot", { "move" } } });

    SE::InputManager input;
    RawPads raw{};
    raw[0] = IdlePad();
    const auto update = [&] {
        input.UpdateGamepads(raw);
        actions.Update(input);
    };
    const auto& steerState = *actions.GetState("steer");
    const auto& throttleState = *actions.GetState("throttle");

    raw[0].leftX = INT16_MIN;
    raw[0].rightTrigger = 100;
    update();
    Require(Near(steerState.x, -1.0f) && steerState.analog && steerState.held, "a stick drives both directions");
    Require(throttleState.x > 0.2f && throttleState.x < 0.4f && !throttleState.held, "a light trigger is not a press");
    raw[0].rightTrigger = 255;
    update();
    Require(throttleState.pressed && throttleState.held, "a trigger presses half way");
    update();
    Require(!throttleState.pressed && throttleState.held, "holding a trigger presses once");
    raw[0].rightTrigger = 0;
    update();
    Require(throttleState.released && !throttleState.held && throttleState.x == 0.0f, "letting go releases");

    raw[0].leftX = 12000;
    input.InjectKey('A', true);
    update();
    Require(Near(steerState.x, -1.0f) && !steerState.analog, "held keys override a stick");
    raw[0].leftX = 0;
    update();
    input.InjectKey('D', true);
    input.InjectKey('W', true);
    update();
    Require(Near(steerState.x, 0.0f), "opposite keys cancel");
    Require(Near(actions.GetState("move")->y, 1.0f) && Near(actions.GetState("move")->x, 0.0f), "vector axes");

    Require(!actions.SetActiveSet("flying"), "unknown sets are refused");
    Require(actions.SetActiveSet("driving"), "known set");
    // Moving forward on W: a nudged stick is neither a new press nor a release.
    input.NewFrame();
    raw[0].leftX = 10000;
    update();
    Require(actions.SetActiveSet(""), "an empty name activates everything");
    update();
    Require(actions.GetState("move")->held && !actions.GetState("move")->pressed &&
            !actions.GetState("move")->released, "nudging a stick is no edge");
    raw[0].leftX = 0;
    raw[0].rightTrigger = 255;
    actions.SetActiveSet("on_foot");
    update();
    actions.SetActiveSet("driving");
    update();
    Require(throttleState.held && !throttleState.pressed, "a trigger held across a set change is no press");
    input.InjectKey('D', false);
    input.InjectKey(SE::Key::Escape, true);
    update();
    Require(Near(steerState.x, -1.0f), "actions of the active set work");
    Require(actions.GetState("move")->y == 0.0f && !actions.GetState("move")->held, "other sets are neutral");
    Require(actions.GetState("pause")->held, "actions in no set always work");
}

void TestNormalizationBoundsAndActionMap()
{
    SE::InputManager input;
    SE::ActionMap actions;
    SE::InputAction shift;
    shift.name = "shift_up";
    shift.x.positive = { Code("Gamepad.RightShoulder") };
    actions.SetActions({ shift }, {});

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
    Require(actions.GetState("shift_up")->pressed && actions.GetState("shift_up")->held,
            "action map still fires on pad 1 alongside active pad axes");
}

SDL_Event KeyEvent(SDL_Scancode scancode, SDL_Keycode key, bool down)
{
    SDL_Event event = {};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = scancode;
    event.key.key = key;
    event.key.down = down;
    return event;
}

void TestKeyboardEvents()
{
    SE::InputManager input;
    input.HandleEvent(KeyEvent(SDL_SCANCODE_Q, SDLK_A, true)); // the A key of a French keyboard
    Require(input.IsKeyDown('A') && input.IsKeyPressed('A') && !input.IsKeyDown('Q'), "letters follow the layout");
    input.HandleEvent(KeyEvent(SDL_SCANCODE_W, 0x446, true)); // Cyrillic layout: no Latin letter
    Require(input.IsKeyDown('W'), "letters fall back to their position");
    input.HandleEvent(KeyEvent(SDL_SCANCODE_M, SDLK_COMMA, true)); // French again
    Require(!input.IsKeyDown('M'), "punctuation on a letter's position is not that letter");
    input.HandleEvent(KeyEvent(SDL_SCANCODE_RSHIFT, SDLK_RSHIFT, true));
    input.HandleEvent(KeyEvent(SDL_SCANCODE_KP_7, SDLK_KP_7, true));
    input.HandleEvent(KeyEvent(SDL_SCANCODE_F12, SDLK_F12, true));
    Require(input.IsKeyDown(SE::Key::Shift) && input.IsKeyDown(SE::Key::Numpad7) && input.IsKeyDown(SE::Key::F12),
            "named keys map to their codes");

    input.NewFrame();
    input.HandleEvent(KeyEvent(SDL_SCANCODE_Q, SDLK_A, true)); // auto-repeat
    Require(input.IsKeyDown('A') && !input.IsKeyPressed('A'), "repeat is not a new press");
    SDL_Event focus = {};
    focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    input.HandleEvent(focus);
    Require(!input.IsKeyDown('A') && input.IsKeyReleased('A') && !input.HasFocus(), "losing focus releases keys");
}

void TestMouseEvents()
{
    SE::InputManager input;
    SDL_Event motion = {};
    motion.type = SDL_EVENT_MOUSE_MOTION;
    motion.motion.x = 120.0f;
    motion.motion.y = 80.0f;
    motion.motion.xrel = 0.6f;
    motion.motion.yrel = -2.0f;
    input.HandleEvent(motion);
    Require(input.GetMouseX() == 120 && input.GetMouseY() == 80, "mouse position");
    Require(input.GetMouseDeltaX() == 0 && input.GetMouseDeltaY() == -2, "mouse delta truncates");
    input.NewFrame();
    input.HandleEvent(motion);
    Require(input.GetMouseDeltaX() == 1, "fractions of a pixel carry over frames");

    input.NewFrame();
    input.SetVirtualCapture(true);
    input.SetCursorCaptured(true);
    input.InjectMouseDelta(5, 0);
    input.HandleEvent(motion);
    Require(input.GetMouseDeltaX() == 5 && input.GetMouseDeltaY() == 0, "agent input ignores the real mouse");
    input.SetVirtualCapture(false);

    SDL_Event button = {};
    button.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    button.button.button = SDL_BUTTON_RIGHT;
    button.button.down = true;
    input.HandleEvent(button);
    Require(input.IsKeyPressed(SE::Key::MouseRight) && !input.IsKeyDown(SE::Key::MouseMiddle), "mouse button");
    SDL_Event wheel = {};
    wheel.type = SDL_EVENT_MOUSE_WHEEL;
    wheel.wheel.integer_y = -3;
    input.HandleEvent(wheel);
    Require(input.GetMouseWheelDelta() == -3, "wheel notches");
}

// A virtual SDL gamepad goes through the same path as a real one.
void TestSdlGamepad()
{
    Require(SDL_Init(SDL_INIT_GAMEPAD), "SDL_Init");
    // Pads plugged into this machine take slots too; follow the virtual one.
    SE::InputManager input;
    const auto pump = [&input] {
        SDL_UpdateJoysticks();
        SDL_Event event;
        while (SDL_PollEvent(&event))
            input.HandleEvent(event);
        input.NewFrame();
    };
    pump();
    uint32_t slot = 0;
    while (slot < SE::k_MaxGamepads && input.GetGamepad(slot).connected)
        ++slot;
    Require(slot < SE::k_MaxGamepads, "a free gamepad slot");

    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    Require(id != 0, "SDL_AttachVirtualJoystick");
    pump();
    Require(input.GetGamepad(slot).connected, "plugged-in pad takes the first free slot");

    SDL_Joystick* joystick = SDL_OpenJoystick(id);
    SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTY, SDL_JOYSTICK_AXIS_MIN); // pushed forward
    SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHTX, SDL_JOYSTICK_AXIS_MAX);
    SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN); // released
    SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MAX);
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
    pump();
    const SE::GamepadState& pad = input.GetGamepad(slot);
    Require(Near(pad.leftY, 1.0f) && Near(pad.rightX, 1.0f) && Near(pad.leftX, 0.0f), "stick directions");
    Require(Near(pad.rightTrigger, 1.0f) && Near(pad.leftTrigger, 0.0f), "trigger range");
    Require(pad.buttonsHeld == (SE::GamepadButton::A | SE::GamepadButton::LeftShoulder), "button mapping");

    SDL_CloseJoystick(joystick);
    SDL_DetachVirtualJoystick(id);
    pump();
    Require(!input.GetGamepad(slot).connected, "unplugged pad frees its slot");
    input.Shutdown();
    SDL_Quit();
}

} // namespace

int main(int, char**)
{
    TestFallbackWhenSlotZeroDisconnected();
    TestSwitchBetweenTwoConnectedControllers();
    TestIdleDriftDoesNotStealActivePad();
    TestNormalizationBoundsAndActionMap();
    TestAnalogActionsAndSets();
    TestKeyboardEvents();
    TestMouseEvents();
    TestSdlGamepad();
    std::puts("InputManagerTests: all passed");
    return 0;
}
