#include "Engine/Audio/AudioDevice.h"

#include <algorithm>
#include <map>
#include <utility>
#include <vector>
#include <fmod.hpp>
#include <fmod_errors.h>
#include "Engine/Core/Logger.h"

// FMOD mixes, resamples and outputs; AudioPlacement does the 3D part, so every
// sound is 2D to FMOD and carries its own speaker matrix.
namespace SE {

namespace {

constexpr int   k_maxVoices        = 4095; // FMOD's limit; voices beyond the mixed ones run silently
constexpr int   k_mixedVoices      = 256;
constexpr float k_minPitch         = 1.0f / 1024.0f;
constexpr float k_limiterReleaseMs = 100.0f; // longer than an idling engine's firing period
constexpr float k_limiterCeilingDb = -0.3f;

} // namespace

struct AudioDevice::Impl
{
    FMOD::System*                   system   = nullptr;
    FMOD::ChannelGroup*             master   = nullptr;
    FMOD::DSP*                      limiter  = nullptr;
    uint32_t                        speakers = 2;
    float                           masterVolume = 1.0f;
    std::vector<AudioVoice::State*> voices;
    // Shared by the voices that play the same clip from the same loop start (-1 = once).
    std::map<std::pair<const AudioClip*, int64_t>, std::weak_ptr<FMOD::Sound>> sounds;

    std::shared_ptr<FMOD::Sound> GetSound(const AudioClip& clip, int64_t loopStart, FMOD_RESULT& result);

    ~Impl()
    {
        if (limiter)
        {
            master->removeDSP(limiter);
            limiter->release();
        }
        if (system)
            system->release();
    }
};

std::shared_ptr<FMOD::Sound> AudioDevice::Impl::GetSound(const AudioClip& clip, int64_t loopStart, FMOD_RESULT& result)
{
    std::weak_ptr<FMOD::Sound>& cached = sounds[{ &clip, loopStart }];
    if (auto sound = cached.lock())
    {
        result = FMOD_OK;
        return sound;
    }
    FMOD_CREATESOUNDEXINFO info = {};
    info.cbsize           = sizeof(info);
    info.length           = static_cast<unsigned>(clip.samples.size() * sizeof(int16_t));
    info.numchannels      = clip.channels;
    info.defaultfrequency = static_cast<int>(clip.sampleRate);
    info.format           = FMOD_SOUND_FORMAT_PCM16;
    // FMOD copies the samples: its resampler accesses memory past the last one, so FMOD_OPENMEMORY_POINT
    // on the clip's own buffer corrupts the heap.
    const FMOD_MODE mode = FMOD_OPENMEMORY | FMOD_OPENRAW | FMOD_CREATESAMPLE | FMOD_2D |
                           (loopStart >= 0 ? FMOD_LOOP_NORMAL : FMOD_LOOP_OFF);
    FMOD::Sound* created = nullptr;
    result = system->createSound(reinterpret_cast<const char*>(clip.samples.data()), mode, &info, &created);
    if (result != FMOD_OK)
    {
        sounds.erase({ &clip, loopStart });
        return nullptr;
    }
    std::shared_ptr<FMOD::Sound> sound(created, [this, key = std::make_pair(&clip, loopStart)](FMOD::Sound* s) {
        s->release();
        sounds.erase(key);
    });
    const int64_t lastFrame = static_cast<int64_t>(clip.FrameCount()) - 1;
    if (loopStart > 0 && lastFrame > 0)
        result = sound->setLoopPoints(static_cast<unsigned>((std::min)(loopStart, lastFrame - 1)), FMOD_TIMEUNIT_PCM,
                                      static_cast<unsigned>(lastFrame), FMOD_TIMEUNIT_PCM);
    cached = sound;
    return sound;
}

struct AudioVoice::State
{
    AudioDevice*                     device = nullptr;
    std::shared_ptr<const AudioClip> clip; // outlives `sound`, which is cached by its address
    std::shared_ptr<FMOD::Sound>     sound;
    FMOD::Channel*                   channel = nullptr;
    float matrix[k_maxSpeakers * 2] = {};  // speakers (rows) x clip channels
    float volume  = 0.0f;
    float pitch   = 1.0f;
    bool  running = false;
    bool  changed = false;

    ~State()
    {
        if (channel)
            channel->stop(); // fails harmlessly on a one-shot that has ended
        auto& voices = device->m_impl->voices;
        voices.erase(std::find(voices.begin(), voices.end(), this));
    }

    void Commit()
    {
        const int speakers = static_cast<int>(device->m_impl->speakers);
        channel->setMixMatrix(matrix, speakers, clip->channels, clip->channels);
        channel->setFrequency(static_cast<float>(clip->sampleRate) * std::clamp(pitch, k_minPitch, AudioDevice::k_maxPitch));
        channel->setVolume((std::max)(volume, 0.0f));
        channel->setPaused(!running);
        changed = false;
    }
};

// --- AudioVoice ----------------------------------------------------------------

AudioVoice::AudioVoice() = default;
AudioVoice::~AudioVoice() = default;
AudioVoice::AudioVoice(AudioVoice&&) noexcept = default;
AudioVoice& AudioVoice::operator=(AudioVoice&&) noexcept = default;

void AudioVoice::Update(const AudioEmitter& emitter, float volume, float pitch)
{
    if (!m_state)
        return;
    const AudioPlacement placement = PlaceEmitter(m_state->device->m_listener, emitter);
    float gains[k_maxSpeakers];
    const uint32_t speakers = m_state->device->m_impl->speakers;
    PanToSpeakers(placement.azimuth, speakers, gains);
    const uint32_t channels = m_state->clip->channels;
    for (uint32_t s = 0; s < speakers; ++s)
        for (uint32_t c = 0; c < channels; ++c)
            m_state->matrix[s * channels + c] = gains[s];
    m_state->volume  = volume * placement.gain;
    m_state->pitch   = pitch * placement.doppler;
    m_state->changed = true;
}

void AudioVoice::UpdateHeadLocked(float volume, float pitch)
{
    if (!m_state)
        return;
    // Mono feeds both front speakers at constant power; stereo maps left/right straight through.
    const uint32_t speakers = m_state->device->m_impl->speakers;
    const uint32_t channels = m_state->clip->channels;
    std::fill(std::begin(m_state->matrix), std::end(m_state->matrix), 0.0f);
    if (speakers == 1)
        std::fill_n(m_state->matrix, channels, 1.0f / static_cast<float>(channels));
    else if (channels == 1)
        m_state->matrix[0] = m_state->matrix[1] = 0.70710678f;
    else
        m_state->matrix[0] = m_state->matrix[channels + 1] = 1.0f;
    m_state->volume  = volume;
    m_state->pitch   = pitch;
    m_state->changed = true;
}

void AudioVoice::SetRunning(bool running)
{
    if (!m_state || running == m_state->running)
        return;
    m_state->running = running;
    m_state->changed = true;
}

bool AudioVoice::IsFinished() const
{
    bool playing = false; // a paused channel still counts as playing
    return !m_state || m_state->channel->isPlaying(&playing) != FMOD_OK || !playing;
}

// --- AudioDevice ---------------------------------------------------------------

AudioDevice::AudioDevice() = default;
AudioDevice::~AudioDevice() { Shutdown(); }

bool AudioDevice::Init()
{
    auto impl = std::make_unique<Impl>();
    int drivers = 0;
    FMOD_RESULT result = FMOD::System_Create(&impl->system);
    if (result == FMOD_OK)
        result = impl->system->getNumDrivers(&drivers);
    if (result == FMOD_OK && drivers == 0) // FMOD would run on without output
        result = FMOD_ERR_OUTPUT_NODRIVERS;
    if (result == FMOD_OK)
        result = impl->system->setSoftwareChannels(k_mixedVoices);
    // Audio interfaces may report raw channels without speaker positions; mix those in stereo.
    FMOD_SPEAKERMODE deviceMode = FMOD_SPEAKERMODE_DEFAULT;
    if (result == FMOD_OK)
        result = impl->system->getDriverInfo(0, nullptr, 0, nullptr, nullptr, &deviceMode, nullptr);
    if (result == FMOD_OK && (deviceMode == FMOD_SPEAKERMODE_RAW || deviceMode > FMOD_SPEAKERMODE_7POINT1POINT4))
        result = impl->system->setSoftwareFormat(0, FMOD_SPEAKERMODE_STEREO, 0);
    if (result == FMOD_OK)
        result = impl->system->init(k_maxVoices, FMOD_INIT_NORMAL, nullptr);
    if (result == FMOD_OK)
        result = impl->system->getMasterChannelGroup(&impl->master);
    int sampleRate = 0, speakers = 0;
    FMOD_SPEAKERMODE mode = FMOD_SPEAKERMODE_DEFAULT;
    if (result == FMOD_OK)
        result = impl->system->getSoftwareFormat(&sampleRate, &mode, nullptr);
    if (result == FMOD_OK)
        result = impl->system->getSpeakerModeChannels(mode, &speakers);
    if (result == FMOD_OK && (speakers < 1 || speakers > static_cast<int>(k_maxSpeakers)))
        result = FMOD_ERR_OUTPUT_FORMAT;
    if (result != FMOD_OK)
    {
        SE_LOG_WARN("Audio unavailable (FMOD: %s); continuing without sound", FMOD_ErrorString(result));
        return false;
    }
    impl->speakers = static_cast<uint32_t>(speakers);

    // Layered engine loops sum well above full scale; the limiter keeps the mix from clipping. It sits
    // before the master fader, so the master volume does not change how hard it works.
    if (impl->system->createDSPByType(FMOD_DSP_TYPE_LIMITER, &impl->limiter) != FMOD_OK ||
        impl->limiter->setParameterFloat(FMOD_DSP_LIMITER_RELEASETIME, k_limiterReleaseMs) != FMOD_OK ||
        impl->limiter->setParameterFloat(FMOD_DSP_LIMITER_CEILING, k_limiterCeilingDb) != FMOD_OK ||
        impl->limiter->setParameterBool(FMOD_DSP_LIMITER_MODE, true) != FMOD_OK ||
        impl->master->addDSP(FMOD_CHANNELCONTROL_DSP_TAIL, impl->limiter) != FMOD_OK)
    {
        SE_LOG_WARN("Audio: limiter unavailable");
        if (impl->limiter)
            impl->limiter->release();
        impl->limiter = nullptr;
    }

    m_impl = std::move(impl);
    SE_LOG_INFO("Audio: FMOD, %d output channels at %d Hz", speakers, sampleRate);
    return true;
}

void AudioDevice::Shutdown()
{
    m_clips.clear();
    m_impl.reset();
}

AudioVoice AudioDevice::CreateVoice(std::shared_ptr<const AudioClip> clip, bool loop, uint32_t loopStart)
{
    AudioVoice voice;
    if (!m_impl || !clip || clip->samples.empty())
        return voice;

    auto state = std::make_unique<AudioVoice::State>();
    state->device = this;
    state->clip   = std::move(clip);
    m_impl->voices.push_back(state.get());

    FMOD_RESULT result = FMOD_OK;
    state->sound = m_impl->GetSound(*state->clip, loop ? static_cast<int64_t>(loopStart) : -1, result);
    if (result == FMOD_OK)
        result = m_impl->system->playSound(state->sound.get(), nullptr, true, &state->channel);
    if (result != FMOD_OK)
    {
        SE_LOG_WARN("Audio: could not create a voice (%s)", FMOD_ErrorString(result));
        return voice;
    }
    state->channel->setVolume(0.0f);
    voice.m_state = std::move(state);
    return voice;
}

void AudioDevice::SetMasterVolume(float volume)
{
    if (m_impl)
        m_impl->masterVolume = (std::max)(volume, 0.0f);
}

void AudioDevice::CommitChanges()
{
    if (!m_impl)
        return;
    m_impl->master->setVolume(m_impl->masterVolume);
    const auto changed = [](const AudioVoice::State* voice) { return voice->changed; };
    if (std::any_of(m_impl->voices.begin(), m_impl->voices.end(), changed))
    {
        m_impl->system->lockDSP(); // one mixer block takes all changes, so layered loops start in phase
        for (AudioVoice::State* voice : m_impl->voices)
            if (voice->changed)
                voice->Commit();
        m_impl->system->unlockDSP();
    }
    m_impl->system->update();
}

} // namespace SE
