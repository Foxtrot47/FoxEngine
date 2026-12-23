#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include "Engine/Audio/AudioClip.h"
#include "Engine/Audio/AudioPlacement.h"

namespace SE {

class AudioDevice;

// One playing clip. Changes apply together at the device's next CommitChanges.
class AudioVoice
{
public:
    AudioVoice();
    ~AudioVoice();
    AudioVoice(AudioVoice&& other) noexcept;
    AudioVoice& operator=(AudioVoice&& other) noexcept;

    explicit operator bool() const { return m_state != nullptr; }

    // pitch is the playback rate before Doppler (1 = recorded pitch).
    void Update(const AudioEmitter& emitter, float volume, float pitch);
    // Plays from the listener's head: no distance, panning or Doppler.
    void UpdateHeadLocked(float volume, float pitch);
    void SetRunning(bool running);
    // A one-shot voice that has played to its end.
    bool IsFinished() const;

private:
    friend class AudioDevice;
    struct State; // backend
    std::unique_ptr<State> m_state;
};

// Sound output with a limiter on the mix. The backend is chosen at build time
// (CMake FOX_AUDIO): FMOD Core, or null, which has no output. Without an output
// Init fails and IsAvailable stays false; callers then skip sound. Main thread
// only, voices included.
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
    bool IsAvailable() const { return m_impl != nullptr; }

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
    struct Impl; // backend

    std::unique_ptr<Impl> m_impl;
    AudioListener         m_listener;
    std::unordered_map<std::string, std::weak_ptr<const AudioClip>> m_clips;
};

} // namespace SE
