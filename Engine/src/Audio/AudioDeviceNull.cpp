#include "Engine/Audio/AudioDevice.h"
#include "Engine/Core/Logger.h"

// Builds without an audio library: Init fails, so callers skip sound.
namespace SE {

struct AudioDevice::Impl {};

AudioDevice::AudioDevice() = default;
AudioDevice::~AudioDevice() = default;
bool AudioDevice::Init(const AudioDeviceDesc&)
{
    SE_LOG_INFO("Audio: built without an audio backend (FOX_AUDIO=null); continuing without sound");
    return false;
}
void AudioDevice::Shutdown() {}
void AudioDevice::SetListener(const AudioListener& listener) { m_listener = listener; }
void AudioDevice::EnableLimiter() {}
void AudioDevice::Update() {}
float AudioDevice::OfflineBlockSeconds() const { return 0.0f; }
uint64_t AudioDevice::OfflineFrames() const { return 0; }
std::shared_ptr<FMOD::Sound> AudioDevice::LoadSample(const std::string&, bool, std::string*) { return nullptr; }
void AudioDevice::SetMasterVolume(float volume) { m_masterVolume = volume; }
FMOD::System* AudioDevice::GetCore() const { return nullptr; }

} // namespace SE
