#pragma once
#include <string>
#include <unordered_map>
#include <vector>
#include "Engine/Input/InputAction.h"

namespace SE {

class ControllerActions;
class InputManager;

class ActionMap
{
public:
    // How far an axis must be pushed to count as pressed.
    static constexpr float k_pressThreshold = 0.5f;

    struct State
    {
        float x        = 0.0f; // -1..1
        float y        = 0.0f; // vector actions only
        bool  analog   = false; // the value comes from a stick or trigger
        bool  held     = false;
        bool  pressed  = false;
        bool  released = false;
    };

    void SetActions(std::vector<InputAction> actions, std::vector<InputActionSet> sets);

    // Actions that belong to sets work only while one of those sets is active; actions
    // in no set always work. An empty name activates everything. False: unknown set.
    bool SetActiveSet(const std::string& name);
    const std::string& GetActiveSet() const { return m_activeSet; }

    // Evaluates every action: buttons of any pad, axes of the active pad. `controllers`
    // replaces the pads while it handles one, so that nothing counts twice.
    void Update(const InputManager& input, ControllerActions* controllers = nullptr);

    // nullptr for unknown actions.
    const InputAction* Find(const std::string& action) const;
    const State*       GetState(const std::string& action) const;

private:
    struct Entry
    {
        InputAction              action;
        std::vector<std::string> sets;
        State                    state;
        bool                     pushed = false; // an axis is past k_pressThreshold
        bool                     readable = true; // see ControllerAction::active
    };

    std::unordered_map<std::string, Entry> m_actions;
    std::vector<std::string>               m_sets;
    std::string                            m_activeSet;
};

} // namespace SE
