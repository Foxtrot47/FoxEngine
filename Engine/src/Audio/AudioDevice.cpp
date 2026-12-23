#include "Engine/Audio/AudioDevice.h"

namespace SE {

// The rest of AudioDevice and AudioVoice is in the backend: AudioDeviceFmod.cpp or AudioDeviceNull.cpp.
std::shared_ptr<const AudioClip> AudioDevice::LoadClip(const std::string& path, std::string* error)
{
    if (auto cached = m_clips[path].lock())
        return cached;
    auto clip = std::make_shared<AudioClip>();
    if (!LoadWav(path, *clip, error))
        return nullptr;
    m_clips[path] = clip;
    return clip;
}

} // namespace SE
