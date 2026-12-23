#include "Engine/Audio/AudioPlacement.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace SE {

using namespace DirectX;

namespace {

constexpr float k_speedOfSound = 343.5f; // m/s

struct Speaker
{
    uint32_t channel;
    float    azimuthDeg;
};

// Panned speakers of a layout in ascending azimuth.
struct SpeakerRing
{
    uint32_t count;
    Speaker  speakers[7];
};

// Two speakers count as straight left and right, so a source at 90 degrees plays from one side only.
constexpr SpeakerRing k_stereo     = { 2, { { 0, -90.0f }, { 1, 90.0f } } };
constexpr SpeakerRing k_quad       = { 4, { { 2, -135.0f }, { 0, -45.0f }, { 1, 45.0f }, { 3, 135.0f } } };
constexpr SpeakerRing k_surround50 = { 5, { { 3, -110.0f }, { 0, -30.0f }, { 2, 0.0f }, { 1, 30.0f }, { 4, 110.0f } } };
constexpr SpeakerRing k_surround51 = { 5, { { 4, -110.0f }, { 0, -30.0f }, { 2, 0.0f }, { 1, 30.0f }, { 5, 110.0f } } };
constexpr SpeakerRing k_surround71 = { 7, { { 6, -150.0f }, { 4, -90.0f }, { 0, -30.0f }, { 2, 0.0f },
                                            { 1, 30.0f }, { 5, 90.0f }, { 7, 150.0f } } };

const SpeakerRing& RingFor(uint32_t speakerCount)
{
    switch (speakerCount)
    {
    case 4:  return k_quad;
    case 5:  return k_surround50;
    case 6:  return k_surround51;
    case 8:
    case 12: return k_surround71; // 7.1.4 adds height speakers after the 7.1 channels
    default: return k_stereo;
    }
}

} // namespace

AudioPlacement PlaceEmitter(const AudioListener& listener, const AudioEmitter& emitter)
{
    AudioPlacement placement;
    const XMVECTOR toEmitter = XMVectorSubtract(XMLoadFloat3(&emitter.position), XMLoadFloat3(&listener.position));
    const float distance = XMVectorGetX(XMVector3Length(toEmitter));
    const float refDistance = (std::max)(emitter.refDistance, 0.01f);
    placement.gain = refDistance / (std::max)(distance, refDistance);
    if (distance < 1e-4f)
        return placement;
    const XMVECTOR toListener = XMVectorScale(toEmitter, -1.0f / distance);

    const float inner = std::clamp(emitter.coneInnerDeg, 0.0f, 360.0f);
    if (emitter.cone && inner < 360.0f)
    {
        const float outer = std::clamp(emitter.coneOuterDeg, inner, 360.0f);
        const float cosInner = std::cos(XMConvertToRadians(inner * 0.5f));
        const float cosOuter = std::cos(XMConvertToRadians(outer * 0.5f));
        const float cosAngle = XMVectorGetX(XMVector3Dot(XMVector3Normalize(XMLoadFloat3(&emitter.forward)), toListener));
        float outside = 0.0f;
        if (cosAngle < cosInner)
            outside = cosAngle <= cosOuter ? 1.0f : (cosInner - cosAngle) / (cosInner - cosOuter);
        placement.gain *= 1.0f + (emitter.coneOuterGain - 1.0f) * outside;
    }

    // Speeds along the line from source to listener, kept below the speed of sound.
    const float limit = 0.9f * k_speedOfSound;
    const float listenerSpeed = std::clamp(XMVectorGetX(XMVector3Dot(XMLoadFloat3(&listener.velocity), toListener)), -limit, limit);
    const float emitterSpeed  = std::clamp(XMVectorGetX(XMVector3Dot(XMLoadFloat3(&emitter.velocity), toListener)), -limit, limit);
    placement.doppler = (k_speedOfSound - listenerSpeed) / (k_speedOfSound - emitterSpeed);

    XMVECTOR forward = XMLoadFloat3(&listener.forward);
    if (XMVectorGetX(XMVector3LengthSq(forward)) < 1e-12f)
        return placement; // a camera without a direction hears everything ahead
    forward = XMVector3Normalize(forward);
    XMVECTOR right = XMVector3Cross(XMLoadFloat3(&listener.up), forward);
    if (XMVectorGetX(XMVector3LengthSq(right)) < 1e-8f)
        right = XMVector3Orthogonal(forward);
    right = XMVector3Normalize(right);
    placement.azimuth = std::atan2(XMVectorGetX(XMVector3Dot(toEmitter, right)),
                                   XMVectorGetX(XMVector3Dot(toEmitter, forward)));
    return placement;
}

void PanToSpeakers(float azimuth, uint32_t speakerCount, float (&gains)[k_maxSpeakers])
{
    std::fill(std::begin(gains), std::end(gains), 0.0f);
    if (speakerCount < 2)
    {
        gains[0] = 1.0f;
        return;
    }
    const SpeakerRing& ring = RingFor(speakerCount);
    const float degrees = XMConvertToDegrees(azimuth);
    uint32_t next = 0;
    while (next < ring.count && ring.speakers[next].azimuthDeg <= degrees)
        ++next;
    const Speaker& a = ring.speakers[(next + ring.count - 1) % ring.count];
    const Speaker& b = ring.speakers[next % ring.count];
    float span = b.azimuthDeg - a.azimuthDeg;
    if (span <= 0.0f)
        span += 360.0f;
    float offset = degrees - a.azimuthDeg;
    if (offset < 0.0f)
        offset += 360.0f;
    // Tangent law around the middle of the pair.
    const float side = std::tan(XMConvertToRadians((offset - span * 0.5f) * 0.5f)) / std::tan(XMConvertToRadians(span * 0.25f));
    gains[b.channel] = std::clamp(0.5f + 0.5f * side, 0.0f, 1.0f);
    gains[a.channel] = 1.0f - gains[b.channel];
}

} // namespace SE
