#include "Engine/Audio/LmuVehicleSound.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <utility>
#include <nlohmann/json.hpp>
#include "Engine/Core/Logger.h"

// Parser and formulas of LMU's sound trees, after `Le Mans Ultimate.exe`.
namespace SE::LmuAudio {

using namespace DirectX;
using json = nlohmann::json;

namespace {

// Events driven by state the engine does not simulate.
constexpr const char* k_unsupportedEvents[] = { "rain", "wiper", "collision", "scraping", "seat", "mirror",
                                                "limiterToggle", "shiftPrevented" };

struct VarName
{
    const char* name;
    Var         var;
};
constexpr VarName k_vars[] = {
    { "engineRPM", Var::EngineRpm },
    { "filteredThrottle", Var::FilteredThrottle },
    { "throttle", Var::Throttle },
    { "transmissionRPM", Var::TransmissionRpm },
    { "transmissionTorque", Var::TransmissionTorque },
    { "velocity", Var::Velocity },
    { "brake", Var::Brake },
    { "ABS", Var::Abs },
    { "tractionControlCut", Var::TractionControlCut },
    { "pitLimiterCut", Var::PitLimiterCut },
    { "suspensionMax", Var::SuspensionMax },
    { "MGU_RPM", Var::MguRpm },
    { "MGUTorque", Var::MguTorque },
};
constexpr VarName k_wheelVars[] = {
    { "wheelRPM_", Var::WheelRpm },     { "slipSpeed", Var::SlipSpeed },   { "availForce", Var::AvailForce },
    { "brakeTemp", Var::BrakeTemp },    { "suspVel", Var::SuspVel },       { "waterDepth", Var::WaterDepth },
    { "dirt", Var::Dirt },
};
constexpr const char* k_wheelSuffixes[] = { "FL", "FR", "RL", "RR", "Avg" };

int WheelOf(const std::string& suffix)
{
    for (int w = 0; w < static_cast<int>(std::size(k_wheelSuffixes)); ++w)
        if (suffix == k_wheelSuffixes[w])
            return w;
    return k_noWheel;
}

// The wheel of `<prefix><FL|FR|RL|RR|Avg>`, or k_noWheel.
int WheelAfter(const std::string& name, const std::string& prefix)
{
    return name.compare(0, prefix.size(), prefix) == 0 ? WheelOf(name.substr(prefix.size())) : k_noWheel;
}

json Substitute(const json& value, const std::string& find, const std::string& replacement)
{
    if (value.is_string())
    {
        std::string s = value.get<std::string>();
        for (size_t at = s.find(find); at != std::string::npos; at = s.find(find, at + replacement.size()))
            s.replace(at, find.size(), replacement);
        return s;
    }
    json out = value;
    if (value.is_structured())
        for (auto& item : out)
            item = Substitute(item, find, replacement);
    return out;
}

// Keeps the first failure, naming the event path.
struct Parser
{
    std::string error;

    void Error(const std::string& at, const std::string& message)
    {
        if (error.empty())
            error = at + ": " + message;
    }

    Factor ParseFactor(const json& body, const char* key, const std::string& at)
    {
        Factor factor;
        if (!body.contains(key))
            return factor;
        const json& v = body.at(key);
        if (v.is_number())
        {
            factor.constant = v.get<float>();
            return factor;
        }
        const std::string name = v.at("key").get<std::string>();
        for (const VarName& candidate : k_vars)
            if (name == candidate.name)
                factor.var = candidate.var;
        for (const VarName& candidate : k_wheelVars)
            if (const int wheel = WheelAfter(name, candidate.name); wheel != k_noWheel)
            {
                factor.var   = candidate.var;
                factor.wheel = wheel;
            }
        if (factor.var == Var::None)
            Error(at, std::string(key) + ": unknown variable \"" + name + "\"");
        // LMU's prototypes misspell some skid curves' "value"; a curve without keys changes nothing.
        for (const json& point : v.value("value", json::array()))
            factor.keys.push_back({ point.at(0).get<float>(), point.at(1).get<float>(),
                                    point.size() > 2 ? point.at(2).get<float>() : 0.0f });
        std::stable_sort(factor.keys.begin(), factor.keys.end(),
                         [](const CurveKey& a, const CurveKey& b) { return a.x < b.x; });
        return factor;
    }

    void ParsePlacement(const json& body, const std::string& at, Node& node)
    {
        if (body.contains("position"))
        {
            const json& p = body.at("position");
            if (p.is_string())
            {
                const std::string name = p.get<std::string>();
                node.anchorWheel = WheelAfter(name, "wheel");
                if (node.anchorWheel != k_noWheel)
                    node.anchor = Anchor::Wheel;
                else if (name == "suspensionPos")
                    node.anchor = Anchor::Suspension;
                else
                    Error(at, "unknown position \"" + name + "\"");
            }
            else // rF2 vehicle space: +X left, +Z rearward
                node.offset = { -p.at(0).get<float>(), p.at(1).get<float>(), -p.at(2).get<float>() };
        }
        if (body.contains("direction"))
        {
            const float yaw = XMConvertToRadians(body.at("direction").at(0).get<float>());
            node.hasDirection = true;
            node.direction = { sinf(yaw), 0.0f, cosf(yaw) };
        }
        if (body.contains("cone"))
        {
            const json& c = body.at("cone");
            node.hasCone = true;
            node.cone = { c.at(0).get<float>(), c.at(1).get<float>(), c.at(2).get<float>() };
        }
        node.refDistance = body.value("refDistance", node.refDistance);
        node.rolloff     = body.value("rolloff", node.rolloff);
    }

    void ParseBankKey(const json& body, const std::string& at, Node& node)
    {
        const std::string key = body.at("bankKey").get<std::string>();
        node.bankWheel = WheelAfter(key, "terrain");
        // LMU ships a literal "terrainXX" outside its template: no wheel, so no branch ever matches.
        if (node.bankWheel != k_noWheel || key == "terrainXX")
            node.bankKey = BankKey::Terrain;
        else if (key == "gear")
            node.bankKey = BankKey::Gear;
        else
            Error(at, "unknown bankKey \"" + key + "\"");
        node.time       = body.value("time", 0.0f);
        node.exponent   = body.value("exponent", 0.0f);
        node.allowEmpty = body.value("allowEmpty", false);
    }

    // `entry` is one { "<type>": { ... } } object; a template adds several nodes.
    void ParseEvent(const json& entry, const std::string& parent, std::vector<Node>& out)
    {
        if (!entry.is_object() || entry.size() != 1)
            return Error(parent, "expected one event type");
        const std::string type = entry.begin().key();
        const json& body = entry.begin().value();
        const std::string name = body.value("name", "");
        const std::string at = parent + "/" + (name.empty() ? type : name);
        if (type == "template")
        {
            const std::string find = body.at("find").get<std::string>();
            for (const json& replacement : body.at("replace"))
                ParseEvent(Substitute(body.at("event"), find,
                                      replacement.is_string() ? replacement.get<std::string>() : replacement.dump()),
                           at, out);
            return;
        }

        Node node;
        node.name = name;
        if (type == "multi")          node.type = NodeType::Multi;
        else if (type == "random")    node.type = NodeType::Random;
        else if (type == "multibank") node.type = NodeType::Multibank;
        else if (type == "crossfade") node.type = NodeType::Crossfade;
        else if (type == "loop")      node.type = NodeType::Loop;
        else if (type == "burst")     node.type = NodeType::Burst;
        else return Error(at, "unknown event type");

        ParseCommon(body, at, node);
        if (node.type == NodeType::Multibank || node.type == NodeType::Crossfade)
            ParseBankKey(body, at, node);
        if (node.type == NodeType::Loop || node.type == NodeType::Burst)
        {
            node.sample       = body.value("sample", "");
            node.loopSample   = body.value("loopSample", 0u);
            node.randomSample = body.value("randomSample", 0u);
            node.doNotRestart = body.value("doNotRestart", false);
        }
        else
            ParseChildren(body, at, node);
        out.push_back(std::move(node));
    }

    void ParseCommon(const json& body, const std::string& at, Node& node)
    {
        node.volume = ParseFactor(body, "volume", at);
        node.pitch  = ParseFactor(body, "pitch", at);
        node.filter = body.value("filter", "");
        node.effect = body.value("effect", "");
        ParsePlacement(body, at, node);
    }

    void ParseChildren(const json& body, const std::string& at, Node& node)
    {
        if (body.contains("events"))
            for (const json& child : body.at("events"))
                ParseEvent(child, at, node.children);
    }

    void ParseBank(const json& body, Node& bank)
    {
        bank.type = NodeType::Bank;
        bank.name = body.at("name").get<std::string>();
        ParseCommon(body, bank.name, bank);
        for (const json& event : body.at("events"))
        {
            const std::string name = event.begin().value().value("name", "");
            if (std::none_of(std::begin(k_unsupportedEvents), std::end(k_unsupportedEvents),
                             [&](const char* skipped) { return name == skipped; }))
                ParseEvent(event, bank.name, bank.children);
        }
    }
};

Reverb ParseReverb(const json& j)
{
    Reverb r;
    r.density          = j.value("Density", r.density);
    r.diffusion        = j.value("Diffusion", r.diffusion);
    r.gain             = j.value("Gain", r.gain);
    r.gainHf           = j.value("GainHF", r.gainHf);
    r.gainLf           = j.value("GainLF", r.gainLf);
    r.decayTime        = j.value("DecayTime", r.decayTime);
    r.decayHfRatio     = j.value("DecayHFRatio", r.decayHfRatio);
    r.reflectionsGain  = j.value("ReflectionsGain", r.reflectionsGain);
    r.reflectionsDelay = j.value("ReflectionsDelay", r.reflectionsDelay);
    r.lateReverbGain   = j.value("LateReverbGain", r.lateReverbGain);
    r.lateReverbDelay  = j.value("LateReverbDelay", r.lateReverbDelay);
    r.hfReference      = j.value("HFReference", r.hfReference);
    r.lfReference      = j.value("LFReference", r.lfReference);
    return r;
}

} // namespace

float EvaluateCurve(const std::vector<CurveKey>& keys, float x)
{
    if (keys.empty())
        return 1.0f;
    size_t i = 0;
    while (i < keys.size() && x >= keys[i].x)
        ++i;
    if (i == 0)
        return keys.front().y;
    if (i == keys.size())
        return keys.back().y;
    const CurveKey& a = keys[i - 1];
    const CurveKey& b = keys[i];
    const float dy = b.y - a.y;
    const float s  = dy < 0.0f ? -b.shape : b.shape;
    float t = (x - a.x) / (b.x - a.x);
    if (s != 0.0f)
        t = (sqrtf((s - 1.0f) * (s - 1.0f) * 0.25f + s * t) + (s - 1.0f) * 0.5f) / s;
    return (2.0f * t * (1.0f - t) * (s + 1.0f) * 0.5f + t * t) * dy + a.y;
}

float DistanceGain(float refDistance, float rolloff, float distance)
{
    constexpr float k_minDenominator = 0.01f; // the model has no upper bound close to the source
    const float reference = 3.0f * (refDistance > 0.0f ? refDistance : k_defaultRefDistance);
    const float factor    = 45.0f * (rolloff > 0.0f ? rolloff : k_defaultRolloff);
    return reference / (std::max)(reference + factor * (distance - reference), k_minDenominator);
}

float CrossfadeGain(float u, float exponent)
{
    u = std::clamp(u, 0.0f, 1.0f);
    return (1.0f - exponent) * u + exponent * u * u;
}

bool LoadTree(const std::string& path, Tree& out, std::string* error)
{
    const auto fail = [&](const std::string& message) {
        if (error)
            *error = path + ": " + message;
        return false;
    };
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return fail("cannot open");
    const json root = json::parse(file, nullptr, false, true);
    if (!root.is_object())
        return fail("invalid JSON");
    Tree tree;
    Parser parser;
    try
    {
        bool found[2] = {};
        for (const json& entry : root.at("events"))
        {
            const json& body = entry.at("bank");
            const std::string name = body.at("name").get<std::string>();
            const int index = name == "inside" ? Inside : name == "outside" ? Outside : -1;
            if (index < 0)
                continue;
            parser.ParseBank(body, tree.banks[index]);
            found[index] = true;
        }
        if (!found[Inside] || !found[Outside])
            return fail("needs an \"inside\" and an \"outside\" bank");
        if (root.contains("filters"))
            for (const auto& item : root.at("filters").items())
                tree.filters.emplace_back(item.key(), Filter{ item.value().value("Gain", 1.0f),
                                                              item.value().value("GainHF", 1.0f) });
        if (root.contains("effects"))
            for (const auto& item : root.at("effects").items())
            {
                if (item.value().value("type", "") == "reverb")
                    tree.effects.emplace_back(item.key(), ParseReverb(item.value()));
                else // e.g. { "$ref": "rfsnd:global/..." }, kept inside the game's executable data
                    SE_LOG_INFO("Vehicle sound %s: effect \"%s\" is not in the file and is skipped", path.c_str(),
                                item.key().c_str());
            }
    }
    catch (const json::exception& e)
    {
        return fail(e.what());
    }
    if (!parser.error.empty())
        return fail(parser.error);
    out = std::move(tree);
    return true;
}

} // namespace SE::LmuAudio
