#pragma once
#include <cstdint>
#include <DirectXMath.h>

namespace SE {

// World-space ear: the camera.
struct AudioListener
{
    DirectX::XMFLOAT3 position = {};
    DirectX::XMFLOAT3 forward  = { 0.0f, 0.0f, 1.0f };
    DirectX::XMFLOAT3 up       = { 0.0f, 1.0f, 0.0f };
    DirectX::XMFLOAT3 velocity = {}; // m/s, for Doppler
};

// World-space sound source. Gain is 1 up to refDistance and falls as 1/d
// beyond; with a cone, gain blends from 1 inside the inner angle to
// coneOuterGain outside the outer angle (full angles around `forward`).
struct AudioEmitter
{
    DirectX::XMFLOAT3 position = {};
    DirectX::XMFLOAT3 velocity = {};
    DirectX::XMFLOAT3 forward  = { 0.0f, 0.0f, 1.0f };
    DirectX::XMFLOAT3 up       = { 0.0f, 1.0f, 0.0f };
    bool  cone          = false;
    float coneInnerDeg  = 360.0f;
    float coneOuterDeg  = 360.0f;
    float coneOuterGain = 1.0f;
    float refDistance   = 1.0f;
};

struct AudioPlacement
{
    float gain    = 1.0f; // distance and cone
    float doppler = 1.0f; // playback rate factor
    float azimuth = 0.0f; // radians around the listener's up, positive to the right
};

AudioPlacement PlaceEmitter(const AudioListener& listener, const AudioEmitter& emitter);

constexpr uint32_t k_maxSpeakers = 12;

// Per-speaker gains of a source at `azimuth` (-pi..pi): amplitudes of the two speakers around it sum to 1.
// Channel order is front left/right, centre, LFE, surrounds; LFE and height speakers stay silent.
void PanToSpeakers(float azimuth, uint32_t speakerCount, float (&gains)[k_maxSpeakers]);

} // namespace SE
