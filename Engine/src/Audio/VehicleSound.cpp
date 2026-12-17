#include "Engine/Audio/VehicleSound.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include "Engine/Physics/Vehicle/Vehicle.h"

namespace SE {

using namespace DirectX;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr float k_throttleFilterSeconds = 0.025f;
constexpr float k_absAttackSeconds  = 0.03f;
constexpr float k_absReleaseSeconds = 0.12f;

bool Fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

// Keeps the first failure, naming the JSON path.
struct Reader
{
    std::string file;
    std::string error;

    bool Failed() const { return !error.empty(); }
    void Error(const std::string& at, const std::string& message)
    {
        if (error.empty())
            error = file + ": " + at + ": " + message;
    }
    bool Keys(const json& o, const std::string& at, std::initializer_list<const char*> keys)
    {
        if (!o.is_object())
        {
            Error(at, "expected an object");
            return false;
        }
        for (const auto& item : o.items())
            if (std::none_of(keys.begin(), keys.end(), [&](const char* k) { return item.key() == k; }))
                Error(at, "unknown key \"" + item.key() + "\"");
        return !Failed();
    }
    float Number(const json& v, const std::string& at)
    {
        if (!v.is_number())
        {
            Error(at, "expected a number");
            return 0.0f;
        }
        return v.get<float>();
    }
    XMFLOAT3 Vec3(const json& v, const std::string& at)
    {
        if (!v.is_array() || v.size() != 3)
        {
            Error(at, "expected [x, y, z]");
            return {};
        }
        return { Number(v[0], at), Number(v[1], at), Number(v[2], at) };
    }

    SoundFactor Factor(const json& v, const std::string& at)
    {
        SoundFactor f;
        if (v.is_number())
        {
            f.constant = v.get<float>();
            return f;
        }
        if (!Keys(v, at, { "key", "points" }))
            return f;
        f.curve = true;
        const std::string key = v.value("key", "");
        if (key == "rpm")
            f.key = SoundKey::Rpm;
        else if (key == "throttle")
            f.key = SoundKey::Throttle;
        else if (key == "speed")
            f.key = SoundKey::Speed;
        else if (key == "transmissionRpm")
            f.key = SoundKey::TransmissionRpm;
        else if (key == "transmissionTorque")
            f.key = SoundKey::TransmissionTorque;
        else if (key == "slipSpeed")
            f.key = SoundKey::SlipSpeed;
        else if (key == "availForce")
            f.key = SoundKey::AvailForce;
        else if (key == "abs")
            f.key = SoundKey::Abs;
        else
            Error(at + ".key", "expected \"rpm\", \"throttle\", \"speed\", \"transmissionRpm\", "
                               "\"transmissionTorque\", \"slipSpeed\", \"availForce\" or \"abs\"");
        const json& points = v.contains("points") ? v.at("points") : json();
        if (!points.is_array() || points.empty())
        {
            Error(at + ".points", "expected a non-empty array of [x, y, shape]");
            return f;
        }
        for (size_t i = 0; i < points.size(); ++i)
        {
            const XMFLOAT3 p = Vec3(points[i], at + ".points[" + std::to_string(i) + "]");
            if (!f.points.empty() && p.x < f.points.back().x)
                Error(at + ".points", "x must not decrease");
            f.points.push_back({ p.x, p.y, p.z });
        }
        return f;
    }

    std::vector<SoundFactor> Factors(const json& clip, const char* key, const std::string& at)
    {
        std::vector<SoundFactor> factors;
        if (!clip.contains(key))
            return factors;
        const json& list = clip.at(key);
        if (!list.is_array())
        {
            Error(at + "." + key, "expected an array of factors");
            return factors;
        }
        for (size_t i = 0; i < list.size(); ++i)
            factors.push_back(Factor(list[i], at + "." + key + "[" + std::to_string(i) + "]"));
        return factors;
    }

    // The array at o[key], or null when absent (an error when not an array).
    const json* Array(const json& o, const char* key, const std::string& at)
    {
        if (!o.contains(key))
            return nullptr;
        const json& list = o.at(key);
        if (!list.is_array())
        {
            Error(at + "." + key, "expected an array");
            return nullptr;
        }
        return &list;
    }

    void Clip(const json& c, const std::string& at, const fs::path& dir, bool loop, std::vector<VehicleSoundClip>& out)
    {
        if (loop ? !Keys(c, at, { "sample", "loopStart", "position", "direction", "cone", "volume", "pitch", "gear",
                                  "wheel" })
                 : !Keys(c, at, { "sample", "position", "direction", "cone", "volume", "pitch" }))
            return;
        VehicleSoundClip clip;
        if (!c.contains("sample") || !c.at("sample").is_string())
        {
            Error(at + ".sample", "expected a file name relative to the sound definition");
            return;
        }
        clip.sample = (dir / c.at("sample").get<std::string>()).generic_string();
        if (c.contains("loopStart"))
        {
            const json& v = c.at("loopStart");
            if (!v.is_number_unsigned())
                Error(at + ".loopStart", "expected a frame index");
            else
                clip.loopStart = v.get<uint32_t>();
        }
        if (c.contains("position"))
            clip.position = Vec3(c.at("position"), at + ".position");
        if (c.contains("direction"))
            clip.direction = Vec3(c.at("direction"), at + ".direction");
        if (c.contains("cone"))
        {
            clip.cone = true;
            clip.coneParams = Vec3(c.at("cone"), at + ".cone");
        }
        if (c.contains("gear"))
        {
            if (!c.at("gear").is_number_integer())
                Error(at + ".gear", "expected a gear number (-1 reverse)");
            else
                clip.gear = c.at("gear").get<int>();
        }
        if (c.contains("wheel"))
        {
            if (!c.at("wheel").is_number_integer() || c.at("wheel").get<int>() < 0 ||
                c.at("wheel").get<int>() >= VehicleDesc::WheelCount)
                Error(at + ".wheel", "expected a wheel index 0..3 (FL, FR, RL, RR); omit for the mean of all four");
            else
                clip.wheel = c.at("wheel").get<int>();
        }
        clip.volume = Factors(c, "volume", at);
        clip.pitch  = Factors(c, "pitch", at);
        out.push_back(std::move(clip));
    }

    void Loops(const json& bank, const char* key, const std::string& at, const fs::path& dir,
               std::vector<VehicleSoundClip>& out)
    {
        if (const json* list = Array(bank, key, at))
            for (size_t i = 0; i < list->size(); ++i)
                Clip((*list)[i], at + "." + key + "[" + std::to_string(i) + "]", dir, true, out);
    }

    void Choices(const json& bank, const char* key, const std::string& at, const fs::path& dir,
                 std::vector<VehicleSoundChoice>& out)
    {
        const json* list = Array(bank, key, at);
        if (!list)
            return;
        for (size_t i = 0; i < list->size(); ++i)
        {
            const json& c = (*list)[i];
            const std::string cat = at + "." + key + "[" + std::to_string(i) + "]";
            if (!Keys(c, cat, { "options", "silent" }))
                return;
            VehicleSoundChoice choice;
            const json* options = Array(c, "options", cat);
            if (!options || options->empty())
            {
                Error(cat + ".options", "expected a non-empty array of clips");
                return;
            }
            for (size_t o = 0; o < options->size(); ++o)
                Clip((*options)[o], cat + ".options[" + std::to_string(o) + "]", dir, false, choice.options);
            if (c.contains("silent"))
            {
                if (!c.at("silent").is_number_unsigned())
                    Error(cat + ".silent", "expected a count of silent outcomes");
                else
                    choice.silent = c.at("silent").get<int>();
            }
            out.push_back(std::move(choice));
        }
    }

    void Bank(const json& b, const std::string& at, const fs::path& dir, VehicleSoundBank& out)
    {
        if (!Keys(b, at, { "volume", "refDistance", "engine", "transmission", "tires", "starter", "shiftUp",
                           "shiftDown" }))
            return;
        if (b.contains("volume"))
            out.volume = Number(b.at("volume"), at + ".volume");
        if (b.contains("refDistance"))
        {
            out.refDistance = Number(b.at("refDistance"), at + ".refDistance");
            if (out.refDistance <= 0.0f)
                Error(at + ".refDistance", "must be greater than 0");
        }
        Loops(b, "engine", at, dir, out.loops);
        Loops(b, "transmission", at, dir, out.loops);
        Loops(b, "tires", at, dir, out.loops);
        Choices(b, "starter", at, dir, out.starter);
        Choices(b, "shiftUp", at, dir, out.shiftUp);
        Choices(b, "shiftDown", at, dir, out.shiftDown);
    }
};

XMVECTOR LoadPoint(const XMFLOAT3& p) { return XMVectorSet(p.x, p.y, p.z, 1.0f); }

} // namespace

float EvaluateSoundCurve(const std::vector<SoundCurvePoint>& points, float x)
{
    if (points.empty())
        return 1.0f;
    if (x <= points.front().x)
        return points.front().y;
    if (x >= points.back().x)
        return points.back().y;
    size_t i = 1;
    while (x >= points[i].x)
        ++i;
    const SoundCurvePoint& a = points[i - 1];
    const SoundCurvePoint& b = points[i];
    const float t = (x - a.x) / (b.x - a.x);
    // Exponent 4^-shape: shape 1 -> t^0.25, -1 -> t^4. Mirrored on falling
    // segments so a positive shape always bulges above the straight line.
    const float exponent = powf(4.0f, -std::clamp(b.shape, -1.0f, 1.0f));
    const float h = b.y >= a.y ? powf(t, exponent) : 1.0f - powf(1.0f - t, exponent);
    return a.y + (b.y - a.y) * h;
}

float EvaluateSoundFactors(const std::vector<SoundFactor>& factors, const SoundInputs& inputs)
{
    float value = 1.0f;
    for (const SoundFactor& f : factors)
    {
        if (!f.curve)
        {
            value *= f.constant;
            continue;
        }
        float x = inputs.rpm;
        switch (f.key)
        {
        case SoundKey::Rpm:                x = inputs.rpm; break;
        case SoundKey::Throttle:           x = inputs.throttle; break;
        case SoundKey::Speed:              x = inputs.speed; break;
        case SoundKey::TransmissionRpm:    x = inputs.transmissionRpm; break;
        case SoundKey::TransmissionTorque: x = inputs.transmissionTorque; break;
        case SoundKey::SlipSpeed:          x = inputs.slipSpeed; break;
        case SoundKey::AvailForce:         x = inputs.availForce; break;
        case SoundKey::Abs:                x = inputs.abs; break;
        }
        value *= EvaluateSoundCurve(f.points, x);
    }
    return value;
}

bool LoadVehicleSoundDesc(const std::string& path, VehicleSoundDesc& out, std::string* error)
{
    std::ifstream file(path);
    const json j = json::parse(file, nullptr, false);
    if (!file || j.is_discarded())
        return Fail(error, "Cannot read " + path);

    Reader r{ path, {} };
    out = VehicleSoundDesc{};
    if (!r.Keys(j, "root", { "format", "version", "source", "banks" }))
        return Fail(error, r.error);
    if (j.value("format", "") != "FoxVehicleSound" || j.value("version", 0) != 2)
        return Fail(error, path + ": expected \"format\": \"FoxVehicleSound\", \"version\": 2 "
                                  "(re-export with Tools/External/LMU/export_lmu_audio.py)");
    const json& banks = j.contains("banks") ? j.at("banks") : json();
    if (!r.Keys(banks, "banks", { "outside", "inside" }) || !banks.contains("outside"))
        return Fail(error, r.Failed() ? r.error : path + ": banks.outside is required");

    const fs::path dir = fs::path(path).parent_path();
    r.Bank(banks.at("outside"), "banks.outside", dir, out.banks[VehicleSoundDesc::Outside]);
    if (banks.contains("inside"))
        r.Bank(banks.at("inside"), "banks.inside", dir, out.banks[VehicleSoundDesc::Inside]);
    if (r.Failed())
        return Fail(error, r.error);
    return true;
}

// --- VehicleSound -----------------------------------------------------------------

bool VehicleSound::Init(AudioDevice& device, const VehicleSoundDesc& desc, std::string* error)
{
    m_device = &device;
    m_desc = desc;

    for (int b = 0; b < VehicleSoundDesc::BankCount; ++b)
    {
        const VehicleSoundBank& bank = m_desc.banks[b];
        for (const VehicleSoundClip& clip : bank.loops)
        {
            std::shared_ptr<const AudioClip> samples = device.LoadClip(clip.sample, error);
            if (!samples)
                return false;
            if (clip.loopStart >= samples->FrameCount())
                return Fail(error, clip.sample + ": loopStart " + std::to_string(clip.loopStart) +
                                       " is past the last frame");
            AudioVoice voice = device.CreateVoice(std::move(samples), true, clip.loopStart);
            if (!voice)
                return Fail(error, clip.sample + ": no audio voice");
            m_loops[b].push_back(std::move(voice));
        }
        for (const auto* event : { &bank.starter, &bank.shiftUp, &bank.shiftDown })
            for (const VehicleSoundChoice& choice : *event)
                for (const VehicleSoundClip& clip : choice.options)
                {
                    std::shared_ptr<const AudioClip> samples = device.LoadClip(clip.sample, error);
                    if (!samples)
                        return false;
                    m_clips.push_back(std::move(samples));
                }
    }
    return true;
}

void VehicleSound::Place(AudioVoice& voice, const VehicleSoundClip& clip, int bank, const Frame& frame,
                         float volume, float pitch) const
{
    if (bank == VehicleSoundDesc::Inside)
    {
        voice.UpdateHeadLocked(volume, pitch);
        return;
    }
    const XMMATRIX world = XMLoadFloat4x4(&frame.world);
    AudioEmitter emitter;
    XMStoreFloat3(&emitter.position, XMVector3Transform(LoadPoint(clip.position), world));
    XMStoreFloat3(&emitter.forward, XMVector3TransformNormal(XMLoadFloat3(&clip.direction), world));
    XMStoreFloat3(&emitter.up, XMVector3TransformNormal(XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), world));
    emitter.velocity      = frame.velocity;
    emitter.cone          = clip.cone;
    emitter.coneInnerDeg  = clip.coneParams.x;
    emitter.coneOuterDeg  = clip.coneParams.y;
    emitter.coneOuterGain = clip.coneParams.z;
    emitter.refDistance   = m_desc.banks[bank].refDistance;
    voice.Update(emitter, volume, pitch);
}

void VehicleSound::PlayOneShot(const std::vector<VehicleSoundChoice>& event, const Frame& frame,
                               const SoundInputs& inputs)
{
    for (const VehicleSoundChoice& choice : event)
    {
        m_random ^= m_random << 13;
        m_random ^= m_random >> 17;
        m_random ^= m_random << 5;
        const size_t pick = m_random % (choice.options.size() + static_cast<size_t>(choice.silent));
        if (pick >= choice.options.size())
            continue;
        const VehicleSoundClip& clip = choice.options[pick];
        OneShot shot;
        shot.voice = m_device->CreateVoice(m_device->LoadClip(clip.sample), false);
        if (!shot.voice)
            continue;
        shot.clip   = &clip;
        shot.bank   = m_bank;
        shot.volume = m_desc.banks[m_bank].volume * EvaluateSoundFactors(clip.volume, inputs);
        shot.pitch  = EvaluateSoundFactors(clip.pitch, inputs);
        Place(shot.voice, clip, shot.bank, frame, shot.volume, shot.pitch);
        shot.voice.SetRunning(true);
        m_oneShots.push_back(std::move(shot));
    }
}

void VehicleSound::Update(const Frame& frame)
{
    if (!m_device)
        return;
    if (frame.paused)
    {
        for (auto& bank : m_loops)
            for (AudioVoice& voice : bank)
                voice.SetRunning(false);
        for (OneShot& shot : m_oneShots)
            shot.voice.SetRunning(false);
        return;
    }

    const VehicleTelemetry& telemetry = *frame.telemetry;
    m_throttle += (telemetry.throttle - m_throttle) * (1.0f - expf(-frame.dt / k_throttleFilterSeconds));
    const float absTarget = telemetry.absActive ? 1.0f : 0.0f;
    m_abs += (absTarget - m_abs) *
             (1.0f - expf(-frame.dt / (absTarget > m_abs ? k_absAttackSeconds : k_absReleaseSeconds)));
    SoundInputs inputs = { telemetry.engineRpm, m_throttle, fabsf(telemetry.speed),
                           telemetry.transmissionRpm, telemetry.transmissionTorque, telemetry.gear };
    inputs.abs = m_abs;
    const bool hasInside = !m_desc.banks[VehicleSoundDesc::Inside].loops.empty();
    m_bank = hasInside && frame.onboard ? VehicleSoundDesc::Inside : VehicleSoundDesc::Outside;
    const VehicleSoundBank& bank = m_desc.banks[m_bank];

    if (!m_started)
    {
        m_started = true;
        m_gear = telemetry.gear;
        PlayOneShot(bank.starter, frame, inputs);
    }
    else if (telemetry.gear != m_gear)
    {
        PlayOneShot(telemetry.gear > m_gear ? bank.shiftUp : bank.shiftDown, frame, inputs);
        m_gear = telemetry.gear;
    }

    for (int b = 0; b < VehicleSoundDesc::BankCount; ++b)
    {
        const std::vector<VehicleSoundClip>& clips = m_desc.banks[b].loops;
        for (size_t i = 0; i < clips.size(); ++i)
        {
            const VehicleSoundClip& clip = clips[i];
            const bool audible = b == m_bank && (!clip.gear || *clip.gear == inputs.gear);
            SoundInputs clipInputs = inputs;
            if (clip.wheel >= 0)
            {
                clipInputs.slipSpeed  = telemetry.wheels[clip.wheel].slideSpeed;
                clipInputs.availForce = telemetry.wheels[clip.wheel].availableForce;
            }
            else
            {
                // One loop for the whole car: the sliding wheel sets the level (a mean over four would halve a
                // donut, where only the rears slide), the available force is the mean.
                for (const WheelTelemetry& wheel : telemetry.wheels)
                {
                    clipInputs.slipSpeed = (std::max)(clipInputs.slipSpeed, wheel.slideSpeed);
                    clipInputs.availForce += wheel.availableForce * 0.25f;
                }
            }
            const float volume = audible ? bank.volume * EvaluateSoundFactors(clip.volume, clipInputs) : 0.0f;
            Place(m_loops[b][i], clip, b, frame, volume, EvaluateSoundFactors(clip.pitch, clipInputs));
            m_loops[b][i].SetRunning(true);
        }
    }

    m_oneShots.erase(std::remove_if(m_oneShots.begin(), m_oneShots.end(),
                                    [](const OneShot& shot) { return shot.voice.IsFinished(); }),
                     m_oneShots.end());
    for (OneShot& shot : m_oneShots)
    {
        Place(shot.voice, *shot.clip, shot.bank, frame, shot.volume, shot.pitch);
        shot.voice.SetRunning(true);
    }
}

} // namespace SE
