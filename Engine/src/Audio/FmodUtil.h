#pragma once
#include <DirectXMath.h>
#include <fmod_studio.hpp>

namespace SE {

// Logs a failed call; true on success.
bool FmodOk(FMOD_RESULT result, const char* what);

inline FMOD_VECTOR ToFmod(const DirectX::XMFLOAT3& v) { return { v.x, v.y, v.z }; }

} // namespace SE
