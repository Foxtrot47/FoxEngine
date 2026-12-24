#pragma once
#include <string>

namespace SE {

struct ControllerAction
{
    float x = 0.0f; // -1..1
    float y = 0.0f;
    bool  analog = false; // a stick or trigger, not a button
    bool  active = true;  // readable: bound, and in the active set
};

// Something that turns controllers into the project's actions itself (Steam Input), in place
// of the project's own Gamepad bindings.
class ControllerActions
{
public:
    virtual ~ControllerActions() = default;

    // Once per frame. `activeSet` is empty when every action is active. False while no
    // controller is handled here: the project's Gamepad bindings apply.
    virtual bool Update(const std::string& activeSet) = 0;
    virtual ControllerAction Get(const std::string& action) const = 0;
};

} // namespace SE
