#include "Engine/Audio/AudioDevice.h"

#include <algorithm>
#include <cmath>
#include <xaudio2.h>
#include <x3daudio.h>
#include <xapofx.h>
#include "Engine/Core/Logger.h"

namespace SE {

using namespace DirectX;

namespace {

constexpr UINT32 k_operationSet = 1;
static_assert(sizeof(X3DAUDIO_HANDLE) == 20, "AudioDevice::m_x3d size");

X3DAUDIO_VECTOR ToX3D(const XMFLOAT3& v) { return { v.x, v.y, v.z }; }

// X3DAudio needs an orthonormal front/top pair.
void Orthonormalize(const XMFLOAT3& forward, const XMFLOAT3& up, X3DAUDIO_VECTOR& front, X3DAUDIO_VECTOR& top)
{
    XMVECTOR f = XMVector3Normalize(XMLoadFloat3(&forward));
    XMVECTOR u = XMLoadFloat3(&up);
    u = XMVectorSubtract(u, XMVectorMultiply(f, XMVector3Dot(u, f)));
    if (XMVectorGetX(XMVector3LengthSq(u)) < 1e-8f)
        u = XMVector3Orthogonal(f);
    u = XMVector3Normalize(u);
    XMFLOAT3 a, b;
    XMStoreFloat3(&a, f);
    XMStoreFloat3(&b, u);
    front = ToX3D(a);
    top = ToX3D(b);
}

} // namespace

// --- AudioVoice ----------------------------------------------------------------

AudioVoice::~AudioVoice() { Destroy(); }

AudioVoice::AudioVoice(AudioVoice&& other) noexcept { *this = std::move(other); }

AudioVoice& AudioVoice::operator=(AudioVoice&& other) noexcept
{
    if (this != &other)
    {
        Destroy();
        m_device  = other.m_device;
        m_voice   = other.m_voice;
        m_clip    = std::move(other.m_clip);
        m_running = other.m_running;
        other.m_device = nullptr;
        other.m_voice  = nullptr;
        other.m_running = false;
    }
    return *this;
}

void AudioVoice::Destroy()
{
    if (m_voice)
        m_voice->DestroyVoice(); // blocks until the audio thread releases it
    m_voice = nullptr;
    m_clip.reset();
}

void AudioVoice::Update(const AudioEmitter& emitter, float volume, float pitch)
{
    if (m_voice)
        m_device->Place(m_voice, m_clip->channels, emitter, volume, pitch);
}

void AudioVoice::UpdateHeadLocked(float volume, float pitch)
{
    if (m_voice)
        m_device->PlaceHeadLocked(m_voice, m_clip->channels, volume, pitch);
}

void AudioVoice::SetRunning(bool running)
{
    if (!m_voice || running == m_running)
        return;
    if (running)
        m_voice->Start(0, k_operationSet);
    else
        m_voice->Stop(0, k_operationSet);
    m_running = running;
}

bool AudioVoice::IsFinished() const
{
    if (!m_voice)
        return true;
    XAUDIO2_VOICE_STATE state;
    m_voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    return state.BuffersQueued == 0;
}

// --- AudioDevice ---------------------------------------------------------------

AudioDevice::AudioDevice() = default;
AudioDevice::~AudioDevice() { Shutdown(); }

bool AudioDevice::Init()
{
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    m_comInitialized = SUCCEEDED(com);

    HRESULT hr = XAudio2Create(&m_xaudio, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (SUCCEEDED(hr))
        hr = m_xaudio->CreateMasteringVoice(&m_master);
    if (FAILED(hr))
    {
        SE_LOG_WARN("Audio unavailable (XAudio2 0x%08X); continuing without sound",
                    static_cast<unsigned>(hr));
        Shutdown();
        return false;
    }

    XAUDIO2_VOICE_DETAILS details;
    m_master->GetVoiceDetails(&details);
    m_outputChannels = details.InputChannels;
    DWORD channelMask = 0;
    m_master->GetChannelMask(&channelMask);
    X3DAudioInitialize(channelMask, X3DAUDIO_SPEED_OF_SOUND, m_x3d.data());
    m_matrix.resize(2u * m_outputChannels);

    // Layered engine loops sum well above full scale; the limiter keeps the
    // mix from clipping.
    Microsoft::WRL::ComPtr<IUnknown> limiter;
    FXMASTERINGLIMITER_PARAMETERS limits = { FXMASTERINGLIMITER_DEFAULT_RELEASE,
                                             FXMASTERINGLIMITER_DEFAULT_LOUDNESS };
    if (SUCCEEDED(CreateFX(__uuidof(FXMasteringLimiter), &limiter, &limits, sizeof(limits))))
    {
        XAUDIO2_EFFECT_DESCRIPTOR effect = { limiter.Get(), TRUE, m_outputChannels };
        XAUDIO2_EFFECT_CHAIN chain = { 1, &effect };
        if (FAILED(m_master->SetEffectChain(&chain)))
            SE_LOG_WARN("Audio: mastering limiter unavailable");
    }
    SE_LOG_INFO("Audio: XAudio2, %u output channels at %u Hz", m_outputChannels, details.InputSampleRate);
    return true;
}

void AudioDevice::Shutdown()
{
    m_clips.clear();
    if (m_master)
        m_master->DestroyVoice();
    m_master = nullptr;
    if (m_xaudio)
        m_xaudio->StopEngine();
    m_xaudio.Reset();
    if (m_comInitialized)
        CoUninitialize();
    m_comInitialized = false;
}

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

AudioVoice AudioDevice::CreateVoice(std::shared_ptr<const AudioClip> clip, bool loop, uint32_t loopStart)
{
    AudioVoice voice;
    if (!m_xaudio || !clip || clip->samples.empty())
        return voice;

    WAVEFORMATEX format = {};
    format.wFormatTag      = WAVE_FORMAT_PCM;
    format.nChannels       = clip->channels;
    format.nSamplesPerSec  = clip->sampleRate;
    format.wBitsPerSample  = 16;
    format.nBlockAlign     = static_cast<WORD>(2 * clip->channels);
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;

    IXAudio2SourceVoice* source = nullptr;
    if (FAILED(m_xaudio->CreateSourceVoice(&source, &format, 0, k_maxPitch)))
    {
        SE_LOG_WARN("Audio: could not create a source voice");
        return voice;
    }
    XAUDIO2_BUFFER buffer = {};
    buffer.Flags      = XAUDIO2_END_OF_STREAM;
    buffer.AudioBytes = static_cast<UINT32>(clip->samples.size() * sizeof(int16_t));
    buffer.pAudioData = reinterpret_cast<const BYTE*>(clip->samples.data());
    if (loop)
    {
        buffer.LoopBegin = (std::min)(loopStart, clip->FrameCount() - 1);
        buffer.LoopCount = XAUDIO2_LOOP_INFINITE;
    }
    if (FAILED(source->SubmitSourceBuffer(&buffer)))
    {
        source->DestroyVoice();
        SE_LOG_WARN("Audio: could not queue a clip");
        return voice;
    }
    source->SetVolume(0.0f);
    voice.m_device = this;
    voice.m_voice  = source;
    voice.m_clip   = std::move(clip);
    return voice;
}

void AudioDevice::SetMasterVolume(float volume)
{
    if (m_master)
        m_master->SetVolume((std::max)(volume, 0.0f), k_operationSet);
}

void AudioDevice::CommitChanges()
{
    if (m_xaudio)
        m_xaudio->CommitChanges(k_operationSet);
}

void AudioDevice::Place(IXAudio2SourceVoice* voice, uint16_t channels, const AudioEmitter& emitter, float volume,
                        float pitch)
{
    X3DAUDIO_LISTENER listener = {};
    Orthonormalize(m_listener.forward, m_listener.up, listener.OrientFront, listener.OrientTop);
    listener.Position = ToX3D(m_listener.position);
    listener.Velocity = ToX3D(m_listener.velocity);

    X3DAUDIO_CONE cone = {};
    float azimuths[2] = {};
    X3DAUDIO_EMITTER source = {};
    if (emitter.cone)
    {
        cone.InnerAngle  = XMConvertToRadians(std::clamp(emitter.coneInnerDeg, 0.0f, 360.0f));
        cone.OuterAngle  = XMConvertToRadians(std::clamp(emitter.coneOuterDeg, emitter.coneInnerDeg, 360.0f));
        cone.InnerVolume = 1.0f;
        cone.OuterVolume = emitter.coneOuterGain;
        cone.InnerLPF = cone.OuterLPF = 1.0f;
        source.pCone = &cone;
    }
    Orthonormalize(emitter.forward, emitter.up, source.OrientFront, source.OrientTop);
    source.Position            = ToX3D(emitter.position);
    source.Velocity            = ToX3D(emitter.velocity);
    source.ChannelCount        = channels;
    source.pChannelAzimuths    = azimuths;
    source.CurveDistanceScaler = (std::max)(emitter.refDistance, 0.01f);
    source.DopplerScaler       = 1.0f;

    X3DAUDIO_DSP_SETTINGS dsp = {};
    dsp.SrcChannelCount     = channels;
    dsp.DstChannelCount     = m_outputChannels;
    dsp.pMatrixCoefficients = m_matrix.data();
    X3DAudioCalculate(m_x3d.data(), &listener, &source, X3DAUDIO_CALCULATE_MATRIX | X3DAUDIO_CALCULATE_DOPPLER,
                      &dsp);

    voice->SetOutputMatrix(m_master, channels, m_outputChannels, m_matrix.data(), k_operationSet);
    voice->SetFrequencyRatio(std::clamp(pitch * dsp.DopplerFactor, XAUDIO2_MIN_FREQ_RATIO, k_maxPitch),
                             k_operationSet);
    voice->SetVolume((std::max)(volume, 0.0f), k_operationSet);
}

void AudioDevice::PlaceHeadLocked(IXAudio2SourceVoice* voice, uint16_t channels, float volume, float pitch)
{
    // Mono feeds both front channels at the constant-power centre gain X3DAudio
    // gives a source straight ahead; stereo maps left/right straight through.
    std::fill(m_matrix.begin(), m_matrix.end(), 0.0f);
    const uint32_t front = (std::min)(m_outputChannels, 2u);
    for (uint32_t d = 0; d < front; ++d)
    {
        if (channels == 1)
            m_matrix[d] = front == 2 ? 0.70710678f : 1.0f;
        else
            m_matrix[d * channels + d] = 1.0f;
    }
    voice->SetOutputMatrix(m_master, channels, m_outputChannels, m_matrix.data(), k_operationSet);
    voice->SetFrequencyRatio(std::clamp(pitch, XAUDIO2_MIN_FREQ_RATIO, k_maxPitch), k_operationSet);
    voice->SetVolume((std::max)(volume, 0.0f), k_operationSet);
}

} // namespace SE
