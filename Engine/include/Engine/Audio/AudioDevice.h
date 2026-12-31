#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <DirectXMath.h>

namespace FMOD {
class Sound;
class System;
} // namespace FMOD

namespace SE {

// World-space ear: the camera.
struct AudioListener
{
    DirectX::XMFLOAT3 position = {};
    DirectX::XMFLOAT3 forward  = { 0.0f, 0.0f, 1.0f };
    DirectX::XMFLOAT3 up       = { 0.0f, 1.0f, 0.0f };
    DirectX::XMFLOAT3 velocity = {}; // m/s, for Doppler
};

struct AudioDeviceDesc
{
    // Renders to this WAV instead of the sound card, one mix block per Update.
    std::string offlineWav;
};

// FMOD Core output. Vectors are engine space (left-handed, FMOD's
// default). Without an audio endpoint Init fails and IsAvailable stays false;
// callers then skip sound.
class AudioDevice
{
public:
    AudioDevice();
    ~AudioDevice();
    AudioDevice(const AudioDevice&) = delete;
    AudioDevice& operator=(const AudioDevice&) = delete;

    bool Init(const AudioDeviceDesc& desc = {});
    // Every sound must be released first.
    void Shutdown();
    bool IsAvailable() const { return m_impl != nullptr; }

    void SetListener(const AudioListener& listener);
    const AudioListener& GetListener() const { return m_listener; }
    // Limits the mix to full scale. For layered loops that sum above it.
    void EnableLimiter();
    // Applies this frame's changes and advances playback.
    void Update();
    // Seconds one Update renders (offline output only).
    float OfflineBlockSeconds() const;
    // Frames rendered so far; loading can render some before the first Update.
    uint64_t OfflineFrames() const;

    // Looping WAV: with `stereo` played as recorded, else mixed down to mono
    // and 3D without FMOD's own distance attenuation. Shared while any caller
    // holds it.
    std::shared_ptr<FMOD::Sound> LoadSample(const std::string& path, bool stereo, std::string* error = nullptr);

    // Loudness of the whole mix, 0..1.
    void SetMasterVolume(float volume);
    float GetMasterVolume() const { return m_masterVolume; }

    FMOD::System* GetCore() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    AudioListener         m_listener;
    float                 m_masterVolume = 1.0f;
};

} // namespace SE
