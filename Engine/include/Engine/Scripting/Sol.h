#pragma once

// The engine's only sol2 include.
// Bindings report Lua errors by throwing ScriptError (see ScriptApi.h);
// sol2's call trampolines turn that into lua_error, so exceptions never
// leave the Scripting translation units.
#ifndef SOL_PRINT_ERRORS
#define SOL_PRINT_ERRORS 0
#endif

#include <sol/sol.hpp>
