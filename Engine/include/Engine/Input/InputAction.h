#pragma once
#include <string>
#include <vector>
#include "Engine/Input/KeyNames.h"

namespace SE {

// Everything that pushes one direction of an action up (positive) or down (negative).
// A stick is signed already: it belongs in `positive`, or in `negative` to invert it.
struct InputAxis
{
    std::vector<KeyCode> positive;
    std::vector<KeyCode> negative;
};

// A named input from project.json: a button or a one-dimensional value (x), or a vector (x, y).
struct InputAction
{
    std::string name;
    InputAxis   x;
    InputAxis   y;
    bool        vector = false;
};

// A group of actions that only work while the set is active ("driving").
struct InputActionSet
{
    std::string              name;
    std::vector<std::string> actions;
};

} // namespace SE
