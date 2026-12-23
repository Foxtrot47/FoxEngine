#pragma once
#include "Engine/Core/Logger.h"
#include <windows.h>

// Checks an HRESULT; logs and breaks on failure. No-op in Release.
#ifdef SE_DEBUG
#define SE_HR(expr) \
    do { \
        HRESULT _hr = (expr); \
        if (FAILED(_hr)) { \
            SE_LOG_ERROR("HRESULT 0x%08X  ->  " #expr, _hr); \
            __debugbreak(); \
        } \
    } while (0)
#else
#define SE_HR(expr) (void)(expr)
#endif
