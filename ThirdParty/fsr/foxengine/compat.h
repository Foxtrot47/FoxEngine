// The parts of Microsoft's C library that the FidelityFX sources use, for other compilers.
#pragma once
#ifndef _WIN32
#include <cmath>
#include <codecvt>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <locale>
#include <string>

#ifndef _countof
#define _countof(array) (sizeof(array) / sizeof((array)[0]))
#endif
#define UNREFERENCED_PARAMETER(value) (void)(value)
#ifndef FFX_UNUSED
#define FFX_UNUSED(value) (void)(value)
#endif
#ifndef _TRUNCATE
#define _TRUNCATE (static_cast<size_t>(-1))
#endif

inline int wcscpy_s(wchar_t* to, size_t size, const wchar_t* from)
{
    if (size == 0)
        return 1;
    std::wcsncpy(to, from, size - 1);
    to[size - 1] = L'\0';
    return 0;
}
template <size_t N>
int wcscpy_s(wchar_t (&to)[N], const wchar_t* from) { return wcscpy_s(to, N, from); }

inline int strcpy_s(char* to, size_t size, const char* from)
{
    std::snprintf(to, size, "%s", from);
    return 0;
}

inline int wcstombs_s(size_t* converted, char* to, size_t size, const wchar_t* from, size_t)
{
    size_t count = 0;
    for (; count + 1 < size && from[count]; ++count)
        to[count] = from[count] < 128 ? static_cast<char>(from[count]) : '?';
    to[count] = '\0';
    if (converted)
        *converted = count + 1;
    return 0;
}

#define sprintf_s std::snprintf
#define swprintf_s std::swprintf
#endif
