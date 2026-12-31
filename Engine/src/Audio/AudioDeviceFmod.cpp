#include "Engine/Audio/AudioDevice.h"

#include <algorithm>
#include <filesystem>
#include <unordered_map>
#include <fmod_errors.h>
#include "Audio/FmodUtil.h"
#include "Engine/Audio/AudioClip.h"
#include "Engine/Core/Logger.h"

namespace SE {

using namespace DirectX;

namespace {

constexpr int   k_maxChannels      = 2048;
constexpr int   k_softwareChannels = 256;
constexpr float k_virtualVolume    = 0.0005f; // quieter channels stop mixing

constexpr int          k_offlineRate  = 48000;
constexpr unsigned int k_offlineBlock = 512; // frames per Update

bool Fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

std::string CacheKey(const std::string& path)
{
    std::error_code ec;
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
    return ec ? path : canonical.generic_string();
}

} // namespace

bool FmodOk(FMOD_RESULT result, const char* what)
{
    if (result == FMOD_OK)
        return true;
    SE_LOG_WARN("Audio: %s: %s", what, FMOD_ErrorString(result));
    return false;
}

struct AudioDevice::Impl
{
    FMOD::System* core    = nullptr;
    FMOD::DSP*    limiter = nullptr;
    // By canonical path, mono and stereo.
    std::unordered_map<std::string, std::weak_ptr<FMOD::Sound>> samples[2];

    ~Impl()
    {
        if (limiter)
        {
            FMOD::ChannelGroup* master = nullptr;
            if (core->getMasterChannelGroup(&master) == FMOD_OK)
                master->removeDSP(limiter);
            limiter->release();
        }
        if (core)
            core->release();
    }
};

AudioDevice::AudioDevice() = default;
AudioDevice::~AudioDevice() { Shutdown(); }

bool AudioDevice::Init(const AudioDeviceDesc& desc)
{
    auto impl = std::make_unique<Impl>();
    if (!FmodOk(FMOD::System_Create(&impl->core), "create the FMOD system"))
        return false;

    FMOD_ADVANCEDSETTINGS coreSettings = {};
    coreSettings.cbSize         = sizeof(coreSettings);
    coreSettings.vol0virtualvol = k_virtualVolume;
    impl->core->setAdvancedSettings(&coreSettings);
    impl->core->setSoftwareChannels(k_softwareChannels);

    void* driverData = nullptr;
    if (!desc.offlineWav.empty())
    {
        impl->core->setOutput(FMOD_OUTPUTTYPE_WAVWRITER_NRT);
        impl->core->setSoftwareFormat(k_offlineRate, FMOD_SPEAKERMODE_STEREO, 0);
        impl->core->setDSPBufferSize(k_offlineBlock, 4);
        driverData = const_cast<char*>(desc.offlineWav.c_str());
    }
    FMOD_RESULT result = FMOD_OK;
    if (desc.offlineWav.empty())
    {
        int drivers = 0;
        FMOD_SPEAKERMODE deviceMode = FMOD_SPEAKERMODE_DEFAULT;
        result = impl->core->getNumDrivers(&drivers);
        if (result == FMOD_OK && drivers == 0) // FMOD would run on without output
            result = FMOD_ERR_OUTPUT_NODRIVERS;
        if (result == FMOD_OK)
            result = impl->core->getDriverInfo(0, nullptr, 0, nullptr, nullptr, &deviceMode, nullptr);
        // Audio interfaces may report raw channels without speaker positions; mix those in stereo.
        if (result == FMOD_OK && (deviceMode == FMOD_SPEAKERMODE_RAW || deviceMode > FMOD_SPEAKERMODE_7POINT1POINT4))
            result = impl->core->setSoftwareFormat(0, FMOD_SPEAKERMODE_STEREO, 0);
    }
    if (result == FMOD_OK)
        result = impl->core->init(k_maxChannels, FMOD_INIT_VOL0_BECOMES_VIRTUAL, driverData);
    if (result != FMOD_OK)
    {
        SE_LOG_WARN("Audio unavailable (%s); continuing without sound", FMOD_ErrorString(result));
        return false;
    }

    int rate = 0;
    FMOD_SPEAKERMODE mode = FMOD_SPEAKERMODE_DEFAULT;
    int channels = 0;
    impl->core->getSoftwareFormat(&rate, &mode, nullptr);
    impl->core->getSpeakerModeChannels(mode, &channels);
    SE_LOG_INFO("Audio: FMOD %x.%02x.%02x, %d output channels at %d Hz", FMOD_VERSION >> 16,
                (FMOD_VERSION >> 8) & 0xFF, FMOD_VERSION & 0xFF, channels, rate);
    m_impl = std::move(impl);
    return true;
}

void AudioDevice::Shutdown() { m_impl.reset(); }

FMOD::System* AudioDevice::GetCore() const { return m_impl ? m_impl->core : nullptr; }

void AudioDevice::SetListener(const AudioListener& listener)
{
    m_listener = listener;
    if (!m_impl)
        return;
    // FMOD needs an orthonormal pair.
    const XMVECTOR forward = XMVector3Normalize(XMLoadFloat3(&listener.forward));
    XMVECTOR up = XMLoadFloat3(&listener.up);
    up = XMVectorSubtract(up, XMVectorMultiply(forward, XMVector3Dot(up, forward)));
    if (XMVectorGetX(XMVector3LengthSq(up)) < 1e-8f)
        up = XMVector3Orthogonal(forward);
    XMStoreFloat3(&m_listener.forward, forward);
    XMStoreFloat3(&m_listener.up, XMVector3Normalize(up));

    const FMOD_3D_ATTRIBUTES attributes = { ToFmod(m_listener.position), ToFmod(m_listener.velocity),
                                            ToFmod(m_listener.forward), ToFmod(m_listener.up) };
    m_impl->core->set3DListenerAttributes(0, &attributes.position, &attributes.velocity, &attributes.forward,
                                          &attributes.up);
}

void AudioDevice::EnableLimiter()
{
    FMOD::ChannelGroup* master = nullptr;
    if (!m_impl || m_impl->limiter || m_impl->core->getMasterChannelGroup(&master) != FMOD_OK)
        return;
    if (!FmodOk(m_impl->core->createDSPByType(FMOD_DSP_TYPE_LIMITER, &m_impl->limiter), "create the limiter"))
        return;
    m_impl->limiter->setParameterFloat(FMOD_DSP_LIMITER_CEILING, 0.0f);
    m_impl->limiter->setParameterFloat(FMOD_DSP_LIMITER_RELEASETIME, 10.0f);
    master->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, m_impl->limiter);
}

void AudioDevice::Update()
{
    if (m_impl)
        m_impl->core->update();
}

float AudioDevice::OfflineBlockSeconds() const
{
    return static_cast<float>(k_offlineBlock) / static_cast<float>(k_offlineRate);
}

uint64_t AudioDevice::OfflineFrames() const
{
    FMOD::ChannelGroup* master = nullptr;
    unsigned long long clock = 0;
    if (m_impl && m_impl->core->getMasterChannelGroup(&master) == FMOD_OK)
        master->getDSPClock(&clock, nullptr);
    return clock;
}

std::shared_ptr<FMOD::Sound> AudioDevice::LoadSample(const std::string& path, bool stereo, std::string* error)
{
    if (!m_impl)
        return nullptr;
    const std::string key = CacheKey(path);
    auto& cache = m_impl->samples[stereo ? 1 : 0];
    if (auto cached = cache[key].lock())
        return cached;

    AudioClip clip;
    if (!LoadWav(path, clip, error))
        return nullptr;
    if (clip.samples.empty())
    {
        Fail(error, path + ": no samples");
        return nullptr;
    }
    if (clip.channels == 2 && !stereo)
    {
        const size_t frames = clip.samples.size() / 2;
        for (size_t i = 0; i < frames; ++i)
            clip.samples[i] = static_cast<int16_t>((clip.samples[2 * i] + clip.samples[2 * i + 1]) / 2);
        clip.samples.resize(frames);
        clip.channels = 1;
    }

    FMOD_CREATESOUNDEXINFO info = {};
    info.cbsize           = sizeof(info);
    info.length           = static_cast<unsigned int>(clip.samples.size() * sizeof(int16_t));
    info.numchannels      = clip.channels;
    info.defaultfrequency = static_cast<int>(clip.sampleRate);
    info.format           = FMOD_SOUND_FORMAT_PCM16;
    FMOD::Sound* sound = nullptr;
    const FMOD_RESULT result = m_impl->core->createSound(
        reinterpret_cast<const char*>(clip.samples.data()),
        FMOD_OPENMEMORY | FMOD_OPENRAW | FMOD_CREATESAMPLE | FMOD_LOOP_NORMAL |
            (stereo ? FMOD_2D : FMOD_3D | FMOD_3D_CUSTOMROLLOFF),
        &info, &sound);
    if (result != FMOD_OK)
    {
        Fail(error, path + ": " + FMOD_ErrorString(result));
        return nullptr;
    }
    std::shared_ptr<FMOD::Sound> shared(sound, [](FMOD::Sound* s) { s->release(); });
    cache[key] = shared;
    return shared;
}

void AudioDevice::SetMasterVolume(float volume)
{
    m_masterVolume = (std::max)(volume, 0.0f);
    FMOD::ChannelGroup* master = nullptr;
    if (m_impl && m_impl->core->getMasterChannelGroup(&master) == FMOD_OK)
        master->setVolume(m_masterVolume);
}

} // namespace SE
