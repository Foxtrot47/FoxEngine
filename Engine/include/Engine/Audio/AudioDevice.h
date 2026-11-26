#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <DirectXMath.h>
#include <wrl/client.h>
#include "Engine/Audio/AudioClip.h"

struct IXAudio2;
struct IXAudio2MasteringVoice;
struct IXAudio2SourceVoice;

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

class AudioDevice;

// One playing clip. Changes apply together at the device's next CommitChanges.
class AudioVoice
{
public:
    AudioVoice() = default;
    ~AudioVoice();
    AudioVoice(AudioVoice&& other) noexcept;
    AudioVoice& operator=(AudioVoice&& other) noexcept;
    AudioVoice(const AudioVoice&) = delete;
    AudioVoice& operator=(const AudioVoice&) = delete;

    explicit operator bool() const { return m_voice != nullptr; }

    // pitch is the playback rate before Doppler (1 = recorded pitch).
    void Update(const AudioEmitter& emitter, float volume, float pitch);
    // Plays from the listener's head: no distance, panning or Doppler.
    void UpdateHeadLocked(float volume, float pitch);
    void SetRunning(bool running);
    // A one-shot voice that has played to its end.
    bool IsFinished() const;

private:
    friend class AudioDevice;
    void Destroy();

    AudioDevice*                     m_device  = nullptr;
    IXAudio2SourceVoice*             m_voice   = nullptr;
    std::shared_ptr<const AudioClip> m_clip; // the voice reads its samples in place
    bool                             m_running = false;
};

// XAudio2 output with a mastering limiter and X3DAudio placement. Without an
// audio endpoint Init fails and IsAvailable stays false; callers then skip
// sound.
class AudioDevice
{
public:
    static constexpr float k_maxPitch = 4.0f;

    AudioDevice();
    ~AudioDevice();
    AudioDevice(const AudioDevice&) = delete;
    AudioDevice& operator=(const AudioDevice&) = delete;

    bool Init();
    // Every AudioVoice must be destroyed first.
    void Shutdown();
    bool IsAvailable() const { return m_xaudio != nullptr; }

    // Shared while any voice or caller holds the clip.
    std::shared_ptr<const AudioClip> LoadClip(const std::string& path, std::string* error = nullptr);
    // Stopped voice for the clip: loops from loopStart (frames) to the end
    // when `loop`, otherwise plays once.
    AudioVoice CreateVoice(std::shared_ptr<const AudioClip> clip, bool loop, uint32_t loopStart = 0);

    void SetListener(const AudioListener& listener) { m_listener = listener; }
    void SetMasterVolume(float volume);
    void CommitChanges();

private:
    friend class AudioVoice;
    void Place(IXAudio2SourceVoice* voice, uint16_t channels, const AudioEmitter& emitter, float volume,
               float pitch);
    void PlaceHeadLocked(IXAudio2SourceVoice* voice, uint16_t channels, float volume, float pitch);

    Microsoft::WRL::ComPtr<IXAudio2> m_xaudio;
    IXAudio2MasteringVoice*          m_master = nullptr;
    uint32_t                         m_outputChannels = 0;
    std::array<uint8_t, 20>          m_x3d = {}; // X3DAUDIO_HANDLE
    AudioListener                    m_listener;
    std::vector<float>               m_matrix;
    std::unordered_map<std::string, std::weak_ptr<const AudioClip>> m_clips;
    bool                             m_comInitialized = false;
};

} // namespace SE
