#include "Engine/Audio/LmuVehicleSound.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <tuple>
#include "Audio/FmodUtil.h"
#include "Engine/Audio/AudioDevice.h"
#include "Engine/Core/Logger.h"
#include "Engine/Physics/Surface.h"
#include "Engine/Physics/Vehicle/Vehicle.h"

namespace SE {

using namespace DirectX;
using namespace LmuAudio;

namespace {

constexpr float k_throttleFilterSeconds = 0.025f; // `filteredThrottle`; LMU's own filter is not known
constexpr float k_absAttackSeconds      = 0.03f;
constexpr float k_absReleaseSeconds     = 0.12f;
constexpr float k_audible               = 1e-4f; // quieter loops stop
constexpr float k_rpmPerRad             = 9.5493f;
constexpr float k_minPitch              = 0.01f;
constexpr float k_filterHz              = 5000.0f; // OpenAL lowpass reference frequency
constexpr float k_filterQ               = 0.7071f;

float Decibels(float gain) { return 20.0f * log10f((std::max)(gain, 1e-4f)); }

// EAX reverb properties on FMOD's reverb. The two models differ, so this is
// the closest setting, not an identity.
FMOD::DSP* CreateReverb(FMOD::System& core, const Reverb& r)
{
    FMOD::DSP* dsp = nullptr;
    if (!FmodOk(core.createDSPByType(FMOD_DSP_TYPE_SFXREVERB, &dsp), "create a reverb"))
        return nullptr;
    const auto set = [dsp](int parameter, float value, float lo, float hi) {
        dsp->setParameterFloat(parameter, std::clamp(value, lo, hi));
    };
    set(FMOD_DSP_SFXREVERB_DECAYTIME, r.decayTime * 1000.0f, 100.0f, 20000.0f);
    set(FMOD_DSP_SFXREVERB_EARLYDELAY, r.reflectionsDelay * 1000.0f, 0.0f, 300.0f);
    set(FMOD_DSP_SFXREVERB_LATEDELAY, r.lateReverbDelay * 1000.0f, 0.0f, 100.0f);
    set(FMOD_DSP_SFXREVERB_HFREFERENCE, r.hfReference, 20.0f, 20000.0f);
    set(FMOD_DSP_SFXREVERB_HFDECAYRATIO, r.decayHfRatio * 100.0f, 10.0f, 100.0f);
    set(FMOD_DSP_SFXREVERB_DIFFUSION, r.diffusion * 100.0f, 10.0f, 100.0f);
    set(FMOD_DSP_SFXREVERB_DENSITY, r.density * 100.0f, 10.0f, 100.0f);
    set(FMOD_DSP_SFXREVERB_LOWSHELFFREQUENCY, r.lfReference, 20.0f, 1000.0f);
    set(FMOD_DSP_SFXREVERB_LOWSHELFGAIN, Decibels(r.gainLf), -36.0f, 12.0f);
    const float highCut = r.gainHf >= 1.0f ? 20000.0f : r.hfReference / sqrtf(1.0f / (r.gainHf * r.gainHf) - 1.0f);
    set(FMOD_DSP_SFXREVERB_HIGHCUT, highCut, 20.0f, 20000.0f);
    const float energy = r.reflectionsGain + r.lateReverbGain;
    set(FMOD_DSP_SFXREVERB_EARLYLATEMIX, energy > 0.0f ? 100.0f * r.lateReverbGain / energy : 50.0f, 0.0f, 100.0f);
    set(FMOD_DSP_SFXREVERB_WETLEVEL, Decibels(r.gain), -80.0f, 20.0f);
    set(FMOD_DSP_SFXREVERB_DRYLEVEL, 0.0f, -80.0f, 20.0f);
    return dsp;
}

} // namespace

struct LmuVehicleSound::Voice
{
    std::vector<Voice>           children; // parallel to the node's
    std::shared_ptr<FMOD::Sound> sound;    // leaves; null = silence
    uint32_t                     frames     = 0;
    FMOD::ChannelGroup*          group      = nullptr;
    float                        filterGain = 1.0f;
    FMOD::Channel*               channel    = nullptr;
    bool                         fire       = false; // bursts: play at the next evaluation
    bool                         settled    = false; // banks: a branch was selected before
    int                          selected   = -1;
    std::vector<float>           fades;              // crossfades: progress per child
};

struct LmuVehicleSound::Inherited
{
    float       volume = 1.0f;
    float       pitch  = 1.0f;
    XMFLOAT3    position = {}; // vehicle space
    const Node* direction = nullptr;
    const Node* cone      = nullptr;
    float       refDistance = k_defaultRefDistance;
    float       rolloff     = k_defaultRolloff;
};

struct LmuVehicleSound::State
{
    using GroupKey = std::tuple<int, std::string, std::string>; // bank, filter, effect

    FMOD::ChannelGroup*                    root = nullptr;
    std::map<GroupKey, FMOD::ChannelGroup*> groups;
    std::vector<FMOD::DSP*>                dsps;
    std::array<Voice, 2>                   banks;
    std::array<XMFLOAT3, k_wheelAvg + 1>   wheelPositions = {}; // vehicle space, at the ground

    // This frame:
    float       vars[static_cast<size_t>(Var::Count)][k_wheelAvg + 1] = {};
    const char* terrain[k_wheelAvg + 1] = {};
    std::string gear;
    XMFLOAT3    suspensionPosition = {};
    XMMATRIX    world = XMMatrixIdentity();
    XMFLOAT3    velocity = {};
    XMFLOAT3    listener = {};
    float       dt = 0.0f;

    int      bank     = Outside;
    int      lastGear = 0;
    float    throttle = 0.0f;
    float    abs      = 0.0f;
    bool     started  = false;
    uint32_t random   = 0x9E3779B9u;

    float Value(const Factor& f) const
    {
        if (f.var == Var::None)
            return f.constant;
        return EvaluateCurve(f.keys, vars[static_cast<size_t>(f.var)][f.wheel == k_noWheel ? 0 : f.wheel]);
    }

    ~State()
    {
        for (auto& [key, group] : groups)
        {
            group->stop();
            for (FMOD::DSP* dsp : dsps)
                group->removeDSP(dsp);
            group->release();
        }
        for (FMOD::DSP* dsp : dsps)
            dsp->release();
        if (root)
            root->release();
    }
};

namespace {

void Scale(Factor& factor, float gain)
{
    factor.constant *= gain;
    for (CurveKey& key : factor.keys)
        key.y *= gain;
}

// LMU's outside banks have no gear whine; race cars get the inside one there,
// through the outside bank's own filter and distance falloff.
void ApplyTransmissionGains(Tree& tree, const VehicleSoundDesc& desc)
{
    const auto find = [](Node& bank) {
        return std::find_if(bank.children.begin(), bank.children.end(),
                            [](const Node& event) { return event.name == "transmission"; });
    };
    for (Node& bank : tree.banks)
        if (const auto event = find(bank); event != bank.children.end())
            Scale(event->volume, desc.transmissionGain);

    Node &inside = tree.banks[Inside], &outside = tree.banks[Outside];
    const auto source = find(inside);
    if (desc.transmissionOutsideGain <= 0.0f || source == inside.children.end() ||
        find(outside) != outside.children.end())
        return;
    Node whine = *source;
    whine.filter.clear();
    whine.effect.clear();
    Scale(whine.volume, desc.transmissionOutsideGain);
    outside.children.push_back(std::move(whine));
}

} // namespace

LmuVehicleSound::LmuVehicleSound() = default;
LmuVehicleSound::~LmuVehicleSound() = default;

bool LmuVehicleSound::Init(AudioDevice& device, const VehicleSoundDesc& desc, const VehicleDesc& vehicle,
                           std::string* error)
{
    const std::string& treePath = desc.lmuTree;
    FMOD::System* core = device.GetCore();
    if (!core || !LoadTree(treePath, m_tree, error))
        return false;
    ApplyTransmissionGains(m_tree, desc);
    m_device = &device;
    m_state = std::make_unique<State>();
    State& state = *m_state;
    static uint32_t s_instance = 0; // cars side by side pick different sounds
    state.random += 0x6D2B79F5u * ++s_instance;
    core->createChannelGroup("lmu vehicle", &state.root);

    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const XMFLOAT3& center = vehicle.wheels[w].center;
        state.wheelPositions[w] = { center.x, 0.0f, center.z };
        state.wheelPositions[k_wheelAvg].x += center.x / VehicleDesc::WheelCount;
        state.wheelPositions[k_wheelAvg].z += center.z / VehicleDesc::WheelCount;
    }

    const std::filesystem::path directory = std::filesystem::path(treePath).parent_path();
    const auto groupFor = [&](int bank, const std::string& filterName, const std::string& effectName) {
        FMOD::ChannelGroup*& group = state.groups[{ bank, filterName, effectName }];
        if (group)
            return group;
        core->createChannelGroup(nullptr, &group);
        state.root->addGroup(group);
        const auto add = [&](FMOD::DSP* dsp) {
            if (!dsp)
                return;
            state.dsps.push_back(dsp);
            group->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, dsp);
        };
        for (const auto& [name, filter] : m_tree.filters)
        {
            if (name != filterName || filter.gainHf >= 1.0f)
                continue;
            FMOD::DSP* eq = nullptr;
            if (FmodOk(core->createDSPByType(FMOD_DSP_TYPE_MULTIBAND_EQ, &eq), "create a filter"))
            {
                eq->setParameterInt(FMOD_DSP_MULTIBAND_EQ_A_FILTER, FMOD_DSP_MULTIBAND_EQ_FILTER_HIGHSHELF);
                eq->setParameterFloat(FMOD_DSP_MULTIBAND_EQ_A_FREQUENCY, k_filterHz);
                eq->setParameterFloat(FMOD_DSP_MULTIBAND_EQ_A_Q, k_filterQ);
                eq->setParameterFloat(FMOD_DSP_MULTIBAND_EQ_A_GAIN, (std::max)(Decibels(filter.gainHf), -30.0f));
            }
            add(eq);
        }
        for (const auto& [name, effect] : m_tree.effects)
            if (name == effectName)
                add(CreateReverb(*core, effect));
        return group;
    };

    // Missing samples stay silent: the shared ones are extracted separately.
    int missing = 0;
    const auto build = [&](const auto& self, const Node& node, Voice& voice, int bank, std::string filter,
                           std::string effect) -> void {
        if (!node.filter.empty()) filter = node.filter;
        if (!node.effect.empty()) effect = node.effect;
        voice.children.resize(node.children.size());
        voice.fades.assign(node.type == NodeType::Crossfade ? node.children.size() : 0, 0.0f);
        for (size_t i = 0; i < node.children.size(); ++i)
            self(self, node.children[i], voice.children[i], bank, filter, effect);
        if (node.sample.empty())
            return;
        std::string sampleError;
        voice.sound = device.LoadSample((directory / node.sample).generic_string(), &sampleError);
        if (!voice.sound)
        {
            if (missing++ == 0)
                SE_LOG_WARN("Vehicle sound: %s", sampleError.c_str());
            return;
        }
        voice.sound->getLength(&voice.frames, FMOD_TIMEUNIT_PCM);
        voice.group = groupFor(bank, filter, effect);
        for (const auto& [name, f] : m_tree.filters)
            if (name == filter)
                voice.filterGain = f.gain;
    };
    for (int b = 0; b < 2; ++b)
        build(build, m_tree.banks[b], state.banks[b], b, {}, {});
    if (missing > 1)
        SE_LOG_WARN("Vehicle sound %s: %d samples are missing", treePath.c_str(), missing);
    device.EnableLimiter(); // LMU opens its device with OpenAL Soft's output limiter
    return true;
}

uint32_t LmuVehicleSound::Random()
{
    uint32_t& x = m_state->random;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

void LmuVehicleSound::Silence(Voice& voice)
{
    if (voice.channel)
        voice.channel->stop();
    voice.channel = nullptr;
    voice.fire    = false;
    voice.settled = false;
    for (Voice& child : voice.children)
        Silence(child);
}

void LmuVehicleSound::Trigger(const Node& node, Voice& voice)
{
    if (node.type == NodeType::Burst)
    {
        voice.fire = true;
        return;
    }
    if (node.type == NodeType::Random)
    {
        if (!node.children.empty())
        {
            const size_t pick = Random() % node.children.size();
            Trigger(node.children[pick], voice.children[pick]);
        }
        return;
    }
    for (size_t i = 0; i < node.children.size(); ++i)
        Trigger(node.children[i], voice.children[i]);
}

void LmuVehicleSound::PlayLeaf(const Node& node, Voice& voice, const Inherited& at)
{
    const bool fire = std::exchange(voice.fire, false);
    if (!voice.sound)
        return;
    const State& s = *m_state;
    const XMVECTOR position = XMVector3TransformCoord(XMLoadFloat3(&at.position), s.world);
    const float distance = XMVectorGetX(XMVector3Length(XMVectorSubtract(position, XMLoadFloat3(&s.listener))));
    const float volume = at.volume * voice.filterGain * DistanceGain(at.refDistance, at.rolloff, distance);

    bool playing = false;
    if (voice.channel && voice.channel->isPlaying(&playing) != FMOD_OK)
        playing = false;
    const bool burst = node.type == NodeType::Burst;
    const bool start = burst ? fire && !(playing && node.doNotRestart) : !playing && volume > k_audible;
    if (!burst && playing && volume <= k_audible)
    {
        voice.channel->stop();
        voice.channel = nullptr;
        return;
    }
    if (start)
    {
        if (playing)
            voice.channel->stop();
        voice.channel = nullptr;
        if (!FmodOk(m_device->GetCore()->playSound(voice.sound.get(), voice.group, true, &voice.channel),
                    "play a sample"))
            return;
        static FMOD_VECTOR s_flat[2] = { { 0.0f, 1.0f, 0.0f }, { 1.0e6f, 1.0f, 0.0f } };
        voice.channel->set3DCustomRolloff(s_flat, 2); // the gain above is the whole distance model
        if (burst)
            voice.channel->setLoopCount(0);
        else
        {
            if (node.loopSample > 0 && node.loopSample < voice.frames)
                voice.channel->setLoopPoints(node.loopSample, FMOD_TIMEUNIT_PCM, voice.frames - 1, FMOD_TIMEUNIT_PCM);
            if (node.randomSample > 0)
                voice.channel->setPosition(Random() % (std::min)(node.randomSample, voice.frames), FMOD_TIMEUNIT_PCM);
        }
        // The inside bank rides with the listener.
        voice.channel->set3DDopplerLevel(s.bank == Inside ? 0.0f : 1.0f);
    }
    else if (!playing)
        return;

    XMFLOAT3 p;
    XMStoreFloat3(&p, position);
    const FMOD_VECTOR fmodPosition = ToFmod(p), fmodVelocity = ToFmod(s.velocity);
    voice.channel->set3DAttributes(&fmodPosition, &fmodVelocity);
    if (at.cone && at.direction)
    {
        XMFLOAT3 d;
        XMStoreFloat3(&d, XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat3(&at.direction->direction), s.world)));
        FMOD_VECTOR orientation = ToFmod(d);
        voice.channel->set3DConeOrientation(&orientation);
        voice.channel->set3DConeSettings(at.cone->cone.x, at.cone->cone.y, at.cone->cone.z);
    }
    voice.channel->setPitch((std::max)(at.pitch, k_minPitch));
    voice.channel->setVolume((std::max)(volume, 0.0f));
    if (start)
        voice.channel->setPaused(false);
}

void LmuVehicleSound::Evaluate(const Node& node, Voice& voice, const Inherited& parent)
{
    const State& s = *m_state;
    Inherited at = parent;
    at.volume *= s.Value(node.volume);
    at.pitch  *= s.Value(node.pitch);
    XMFLOAT3 anchor = {};
    if (node.anchor == Anchor::Wheel)
        anchor = s.wheelPositions[node.anchorWheel];
    else if (node.anchor == Anchor::Suspension)
        anchor = s.suspensionPosition;
    at.position.x += node.offset.x + anchor.x;
    at.position.y += node.offset.y + anchor.y;
    at.position.z += node.offset.z + anchor.z;
    if (node.hasDirection)        at.direction = &node;
    if (node.hasCone)             at.cone = &node;
    if (node.refDistance >= 0.0f) at.refDistance = node.refDistance;
    if (node.rolloff >= 0.0f)     at.rolloff = node.rolloff;

    if (node.type == NodeType::Loop || node.type == NodeType::Burst)
        return PlayLeaf(node, voice, at);
    if (node.type != NodeType::Multibank && node.type != NodeType::Crossfade)
    {
        for (size_t i = 0; i < node.children.size(); ++i)
            Evaluate(node.children[i], voice.children[i], at);
        return;
    }

    const char* key = node.bankKey == BankKey::Gear ? s.gear.c_str()
                    : node.bankWheel != k_noWheel   ? s.terrain[node.bankWheel]
                                                    : nullptr;
    int match = -1;
    for (size_t i = 0; key && i < node.children.size(); ++i)
        if (node.children[i].name == key)
            match = static_cast<int>(i);
    if (match >= 0 || node.allowEmpty)
        voice.selected = match;
    for (int i = 0; i < static_cast<int>(node.children.size()); ++i)
    {
        const bool on = i == voice.selected;
        float gain = on ? 1.0f : 0.0f;
        if (node.type == NodeType::Crossfade)
        {
            float& fade = voice.fades[i];
            if (!voice.settled || node.time <= 0.0f)
                fade = gain;
            else
                fade = std::clamp(fade + (on ? s.dt : -s.dt) / node.time, 0.0f, 1.0f);
            gain = on ? CrossfadeGain(fade, node.exponent) : 1.0f - CrossfadeGain(1.0f - fade, node.exponent);
        }
        Inherited branch = at;
        branch.volume *= gain;
        Evaluate(node.children[i], voice.children[i], branch);
    }
    voice.settled = true;
}

void LmuVehicleSound::Update(const VehicleSoundFrame& frame)
{
    State& s = *m_state;
    s.root->setPaused(frame.paused);
    if (frame.paused || !frame.telemetry)
        return;
    const VehicleTelemetry& t = *frame.telemetry;
    s.dt       = frame.dt;
    s.world    = XMLoadFloat4x4(&frame.world);
    s.velocity = frame.velocity;
    s.listener = m_device->GetListener().position;

    s.throttle += (t.throttle - s.throttle) * (1.0f - expf(-frame.dt / k_throttleFilterSeconds));
    const float absTarget = t.absActive ? 1.0f : 0.0f;
    s.abs += (absTarget - s.abs) *
             (1.0f - expf(-frame.dt / (absTarget > s.abs ? k_absAttackSeconds : k_absReleaseSeconds)));

    const auto set = [&s](Var var, float value) { s.vars[static_cast<size_t>(var)][0] = value; };
    set(Var::EngineRpm, t.engineRpm);
    set(Var::FilteredThrottle, s.throttle);
    set(Var::Throttle, t.throttle);
    set(Var::TransmissionRpm, t.transmissionRpm);
    set(Var::TransmissionTorque, t.transmissionTorque);
    set(Var::Velocity, fabsf(t.speed));
    set(Var::Brake, t.brake);
    set(Var::Abs, s.abs);
    set(Var::TractionControlCut, t.tractionControlCut);

    const auto setWheel = [&s](Var var, int wheel, float value) {
        auto& row = s.vars[static_cast<size_t>(var)];
        if (wheel == 0)
            row[k_wheelAvg] = 0.0f;
        row[wheel] = value;
        row[k_wheelAvg] += 0.25f * value;
    };
    static const SurfaceTable s_defaultSurfaces;
    const SurfaceTable& surfaces = frame.surfaces ? *frame.surfaces : s_defaultSurfaces;
    int fastest = 0, loaded = 0;
    for (int w = 0; w < VehicleDesc::WheelCount; ++w)
    {
        const WheelTelemetry& wheel = t.wheels[w];
        setWheel(Var::WheelRpm, w, fabsf(wheel.angularVelocity) * k_rpmPerRad);
        setWheel(Var::SlipSpeed, w, wheel.slideSpeed);
        setWheel(Var::AvailForce, w, wheel.availableForce);
        setWheel(Var::BrakeTemp, w, 1.0f); // no brake temperature model: cold
        setWheel(Var::SuspVel, w, fabsf(wheel.suspensionVelocity));
        setWheel(Var::WaterDepth, w, 0.0f);
        setWheel(Var::Dirt, w, 0.0f);
        s.terrain[w] = surfaces.Get(wheel.surface).LmuSound();
        if (fabsf(wheel.suspensionVelocity) > fabsf(t.wheels[fastest].suspensionVelocity))
            fastest = w;
        if (wheel.load > t.wheels[loaded].load)
            loaded = w;
    }
    s.terrain[k_wheelAvg] = s.terrain[loaded];
    set(Var::SuspensionMax, fabsf(t.wheels[fastest].suspensionVelocity));
    s.suspensionPosition = s.wheelPositions[fastest];
    s.gear = t.gear < 0 ? "R" : t.gear == 0 ? "N" : std::to_string(t.gear);

    const bool riding = frame.view == VehicleListenerView::Cockpit || frame.view == VehicleListenerView::Bonnet ||
                        frame.view == VehicleListenerView::Bumper;
    const int bank = frame.focused && riding ? Inside : Outside;
    if (bank != s.bank)
        Silence(s.banks[s.bank]);
    s.bank = bank;

    const Node& tree = m_tree.banks[bank];
    Voice& voices = s.banks[bank];
    const auto trigger = [&](const char* event) {
        for (size_t i = 0; i < tree.children.size(); ++i)
            if (tree.children[i].name == event)
                Trigger(tree.children[i], voices.children[i]);
    };
    if (!s.started)
        trigger("starting");
    else if (t.gear != 0 && t.gear != s.lastGear)
        trigger(t.gear > s.lastGear ? "shiftUp" : "shiftDown");
    if (t.gear != 0)
        s.lastGear = t.gear;
    s.started = true;

    Evaluate(tree, voices, Inherited{});
}

} // namespace SE
