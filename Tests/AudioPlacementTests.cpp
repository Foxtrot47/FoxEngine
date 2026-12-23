#include "Engine/Audio/AudioPlacement.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

using namespace SE;

namespace {
void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// Reference values are X3DAudio's for the same scene (0.5 = half amplitude per speaker straight ahead).
void TestPlacement()
{
    struct Case { const char* name; DirectX::XMFLOAT3 position; float left, right; };
    const Case cases[] = {
        { "ahead at 10 m", { 0, 0, 10 }, 0.05f, 0.05f },      { "inside refDistance", { 0, 0, 0.5f }, 0.5f, 0.5f },
        { "right", { 10, 0, 0 }, 0.0f, 0.1f },                { "left", { -10, 0, 0 }, 0.1f, 0.0f },
        { "front right", { 7.0711f, 0, 7.0711f }, 0.0293f, 0.0707f },
        { "back right", { 7.0711f, 0, -7.0711f }, 0.0293f, 0.0707f },
        { "behind", { 0, 0, -10 }, 0.05f, 0.05f },
    };
    AudioListener listener;
    float gains[k_maxSpeakers];
    for (const Case& test : cases)
    {
        AudioEmitter emitter;
        emitter.position = test.position;
        const AudioPlacement placement = PlaceEmitter(listener, emitter);
        PanToSpeakers(placement.azimuth, 2, gains);
        Require(Near(placement.gain * gains[0], test.left) && Near(placement.gain * gains[1], test.right), test.name);
    }

    AudioEmitter cone;
    cone.position = { 0, 0, 10 };
    cone.cone = true;
    cone.coneInnerDeg = 90.0f;
    cone.coneOuterDeg = 180.0f;
    cone.coneOuterGain = 0.3f;
    cone.forward = { 0, 0, -1 };
    Require(Near(PlaceEmitter(listener, cone).gain, 0.1f), "full volume inside the cone");
    cone.forward = { 0, 0, 1 };
    Require(Near(PlaceEmitter(listener, cone).gain, 0.03f), "outer gain behind the cone");
    cone.forward = { std::sin(1.178097f), 0, -std::cos(1.178097f) };
    Require(std::fabs(PlaceEmitter(listener, cone).gain - 0.0678f) < 1e-3f, "gain blends between the cone angles");
    cone.coneInnerDeg = cone.coneOuterDeg = 360.0f;
    cone.forward = { 0, 0, 1 };
    Require(Near(PlaceEmitter(listener, cone).gain, 0.1f), "a full-circle cone attenuates nowhere");

    AudioEmitter moving;
    moving.position = { 0, 0, 100 };
    moving.velocity = { 0, 0, -50 };
    Require(std::fabs(PlaceEmitter(listener, moving).doppler - 1.1704f) < 1e-3f, "an approaching source sounds higher");
    listener.velocity = moving.velocity;
    Require(Near(PlaceEmitter(listener, moving).doppler, 1.0f), "no Doppler when both move together");

    // The listener's own axes decide left and right, whatever way it faces or leans.
    AudioListener turned;
    turned.forward = { 5, 0, 0 };
    AudioEmitter source;
    source.position = { 0, 0, 10 };
    Require(Near(PlaceEmitter(turned, source).azimuth, -DirectX::XM_PIDIV2), "facing +X puts +Z on the left");
    turned.up = { 0, -1, 0 };
    Require(Near(PlaceEmitter(turned, source).azimuth, DirectX::XM_PIDIV2), "upside down swaps the sides");
    for (const DirectX::XMFLOAT3& forward : { DirectX::XMFLOAT3{ 0, 0, 0 }, DirectX::XMFLOAT3{ 0, 1, 0 } })
        for (const DirectX::XMFLOAT3& position : { DirectX::XMFLOAT3{ 0, 0, 0 }, DirectX::XMFLOAT3{ 0, 10, 0 }, DirectX::XMFLOAT3{ 3, 0, 4 } })
        {
            AudioListener odd;
            odd.forward = forward;
            source.position = position;
            const AudioPlacement placement = PlaceEmitter(odd, source);
            Require(std::isfinite(placement.azimuth) && std::isfinite(placement.gain) && std::isfinite(placement.doppler),
                    "degenerate directions stay finite");
        }

    cone.coneInnerDeg = cone.coneOuterDeg = 90.0f;
    Require(Near(PlaceEmitter(AudioListener{}, cone).gain, 0.03f), "equal cone angles switch without a blend");
}

void TestLayouts()
{
    float gains[k_maxSpeakers];
    // The speakers around the source share it on every layout; LFE (channel 3 of 5.1 and 7.1) stays silent.
    for (uint32_t speakers : { 1u, 2u, 4u, 5u, 6u, 8u, 12u })
        for (float degrees = -180.0f; degrees <= 180.0f; degrees += 7.5f)
        {
            PanToSpeakers(DirectX::XMConvertToRadians(degrees), speakers, gains);
            float sum = 0.0f;
            for (uint32_t s = 0; s < k_maxSpeakers; ++s)
            {
                Require(gains[s] >= 0.0f && (s < speakers || gains[s] == 0.0f), "pan gains stay on the layout's speakers");
                sum += gains[s];
            }
            Require(Near(sum, 1.0f), "pan gains sum to one");
            Require(speakers < 6 || gains[3] == 0.0f, "nothing is panned to LFE");
        }
    PanToSpeakers(DirectX::XMConvertToRadians(-110.0f), 6, gains);
    Require(Near(gains[4], 1.0f), "5.1 plays a source at the left surround from that speaker only");

    // A source at a speaker's own angle plays from that channel only (FMOD channel order).
    struct Position { uint32_t speakers; float degrees; uint32_t channel; };
    for (const Position& p : { Position{ 4, 45, 1 }, { 4, -135, 2 }, { 4, 135, 3 }, { 5, 0, 2 }, { 5, -110, 3 }, { 5, 110, 4 },
                               { 6, -30, 0 }, { 6, 0, 2 }, { 6, 110, 5 }, { 8, 30, 1 }, { 8, -90, 4 }, { 8, 90, 5 },
                               { 8, -150, 6 }, { 8, 150, 7 }, { 12, 90, 5 }, { 12, 150, 7 } })
    {
        PanToSpeakers(DirectX::XMConvertToRadians(p.degrees), p.speakers, gains);
        Require(Near(gains[p.channel], 1.0f), "a source at a speaker plays from that speaker");
    }
}
} // namespace

int main()
{
    TestPlacement();
    TestLayouts();
    std::puts("AudioPlacementTests passed");
    return 0;
}
