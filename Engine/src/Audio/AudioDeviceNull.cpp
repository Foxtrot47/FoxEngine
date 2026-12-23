#include "Engine/Audio/AudioDevice.h"
#include "Engine/Core/Logger.h"

// Builds without an audio library: Init fails, so callers skip sound and no voice is ever created.
namespace SE {

struct AudioVoice::State {};
struct AudioDevice::Impl {};

AudioVoice::AudioVoice() = default;
AudioVoice::~AudioVoice() = default;
AudioVoice::AudioVoice(AudioVoice&&) noexcept = default;
AudioVoice& AudioVoice::operator=(AudioVoice&&) noexcept = default;
void AudioVoice::Update(const AudioEmitter&, float, float) {}
void AudioVoice::UpdateHeadLocked(float, float) {}
void AudioVoice::SetRunning(bool) {}
bool AudioVoice::IsFinished() const { return true; }

AudioDevice::AudioDevice() = default;
AudioDevice::~AudioDevice() = default;
bool AudioDevice::Init()
{
    SE_LOG_INFO("Audio: built without an audio backend (FOX_AUDIO=null); continuing without sound");
    return false;
}
void AudioDevice::Shutdown() { m_clips.clear(); }
AudioVoice AudioDevice::CreateVoice(std::shared_ptr<const AudioClip>, bool, uint32_t) { return {}; }
void AudioDevice::SetMasterVolume(float) {}
void AudioDevice::CommitChanges() {}

} // namespace SE
