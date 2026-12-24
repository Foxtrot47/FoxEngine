#include "Engine/Input/ActionMap.h"
#include "Engine/Input/ControllerActions.h"
#include "Engine/Input/InputManager.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace SE {

namespace {

struct Reading
{
    float axis     = 0.0f; // the axis pushed furthest
    bool  down     = false;
    bool  pressed  = false;
    bool  released = false;
};

Reading Read(const InputManager& input, const std::vector<KeyCode>& codes, bool gamepads)
{
    Reading out;
    for (const KeyCode& code : codes)
    {
        if (!gamepads && code.device != KeyCode::Device::Keyboard)
            continue;
        if (code.device == KeyCode::Device::GamepadAxis)
        {
            const float value = input.GetActiveGamepad().GetAxis(static_cast<GamepadAxis>(code.code));
            if (std::fabs(value) > std::fabs(out.axis))
                out.axis = value;
        }
        else if (code.device == KeyCode::Device::Keyboard)
        {
            out.down     |= input.IsKeyDown(code.code);
            out.pressed  |= input.IsKeyPressed(code.code);
            out.released |= input.IsKeyReleased(code.code);
        }
        else
            for (uint32_t pad = 0; pad < k_MaxGamepads; ++pad)
            {
                const GamepadState& state = input.GetGamepad(pad);
                out.down     |= state.IsButtonDown(code.code);
                out.pressed  |= state.IsButtonPressed(code.code);
                out.released |= state.IsButtonReleased(code.code);
            }
    }
    return out;
}

} // namespace

void ActionMap::SetActions(std::vector<InputAction> actions, std::vector<InputActionSet> sets)
{
    m_actions.clear();
    m_sets.clear();
    m_activeSet.clear();
    for (InputAction& action : actions)
    {
        std::string name = action.name;
        m_actions[std::move(name)].action = std::move(action);
    }
    for (const InputActionSet& set : sets)
    {
        m_sets.push_back(set.name);
        for (const std::string& action : set.actions)
            if (const auto it = m_actions.find(action); it != m_actions.end())
                it->second.sets.push_back(set.name);
    }
}

bool ActionMap::SetActiveSet(const std::string& name)
{
    if (!name.empty() && std::find(m_sets.begin(), m_sets.end(), name) == m_sets.end())
        return false;
    m_activeSet = name;
    return true;
}

void ActionMap::Update(const InputManager& input, ControllerActions* controllers)
{
    const bool gamepads = !controllers || !controllers->Update(m_activeSet);
    for (auto& [name, entry] : m_actions)
    {
        State next;
        float axes[2] = {};
        float values[2] = {};
        const ControllerAction controller = gamepads ? ControllerAction{} : controllers->Get(name);
        for (int i = 0; i < (entry.action.vector ? 2 : 1); ++i)
        {
            const InputAxis& axis = i == 0 ? entry.action.x : entry.action.y;
            const Reading positive = Read(input, axis.positive, gamepads);
            const Reading negative = Read(input, axis.negative, gamepads);
            axes[i] = std::clamp(gamepads ? positive.axis - negative.axis : i == 0 ? controller.x : controller.y, -1.0f, 1.0f);
            // Held keys override sticks, so a drifting stick cannot bend them.
            const bool keys = positive.down || negative.down;
            values[i] = keys ? static_cast<float>(positive.down) - static_cast<float>(negative.down) : axes[i];
            next.analog   |= !keys && axes[i] != 0.0f && (gamepads || controller.analog);
            next.held     |= keys;
            next.pressed  |= positive.pressed || negative.pressed;
            next.released |= positive.released || negative.released;
        }
        next.x = values[0];
        next.y = values[1];

        // Tracked while the action's set is inactive too: a trigger held across a set
        // change is not a new press.
        const bool pushed    = std::hypot(axes[0], axes[1]) > k_pressThreshold;
        bool wasPushed = std::exchange(entry.pushed, pushed);
        // Steam cannot read an action outside the active set, nor right after a set change:
        // no edges then, and what is held afterwards was held before.
        if (!controller.active || !std::exchange(entry.readable, true))
            wasPushed = pushed;
        entry.readable = controller.active;
        next.held     |= pushed;
        next.pressed  |= pushed && !wasPushed;
        next.released |= wasPushed && !pushed;

        const bool active = entry.sets.empty() || m_activeSet.empty() ||
                            std::find(entry.sets.begin(), entry.sets.end(), m_activeSet) != entry.sets.end();
        entry.state = active ? next : State{};
    }
}

const InputAction* ActionMap::Find(const std::string& action) const
{
    const auto it = m_actions.find(action);
    return it != m_actions.end() ? &it->second.action : nullptr;
}

const ActionMap::State* ActionMap::GetState(const std::string& action) const
{
    const auto it = m_actions.find(action);
    return it != m_actions.end() ? &it->second.state : nullptr;
}

} // namespace SE
