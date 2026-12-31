#include "Engine/Audio/SoundTree.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>

namespace SE::SoundTree {

using namespace DirectX;
using json = nlohmann::json;

namespace {

struct InputName
{
    const char* name;
    Input       input;
    bool        perWheel;
};
constexpr InputName k_inputs[] = {
    { "engineRpm", Input::EngineRpm, false },
    { "throttle", Input::Throttle, false }, // after the limiter and driver aids
    { "throttleSmoothed", Input::ThrottleSmoothed, false },
    { "throttlePedal", Input::ThrottlePedal, false },
    { "transmissionRpm", Input::TransmissionRpm, false },
    { "transmissionTorque", Input::TransmissionTorque, false },
    { "speed", Input::Speed, false },
    { "brake", Input::Brake, false },
    { "abs", Input::Abs, false },
    { "tractionControlCut", Input::TractionControlCut, false },
    { "maxSuspensionSpeed", Input::MaxSuspensionSpeed, false },
    { "wheelRpm", Input::WheelRpm, true },
    { "slideSpeed", Input::SlideSpeed, true },
    { "gripForce", Input::GripForce, true },
    { "suspensionSpeed", Input::SuspensionSpeed, true },
};
constexpr const char* k_wheelNames[] = { "FL", "FR", "RL", "RR", "Avg" };

struct TypeName
{
    const char* name;
    NodeType    type;
};
constexpr TypeName k_types[] = {
    { "multi", NodeType::Multi },         { "random", NodeType::Random }, { "switch", NodeType::Switch },
    { "crossfade", NodeType::Crossfade }, { "loop", NodeType::Loop },     { "burst", NodeType::Burst },
};

int WheelOf(const std::string& name)
{
    for (int w = 0; w < static_cast<int>(std::size(k_wheelNames)); ++w)
        if (name == k_wheelNames[w])
            return w;
    return k_noWheel;
}

using Keys = std::initializer_list<const char*>;
constexpr Keys k_commonKeys = { "volume", "pitch", "filter", "reverb", "anchor", "position",
                                "yaw", "cone", "refDistance", "rolloff", "gainLimit" };

std::string UnknownKey(const json& object, Keys known, Keys alsoKnown = {})
{
    for (const auto& item : object.items())
    {
        const auto matches = [&](const char* key) { return item.key() == key; };
        if (std::none_of(known.begin(), known.end(), matches) &&
            std::none_of(alsoKnown.begin(), alsoKnown.end(), matches))
            return "unknown key \"" + item.key() + "\"";
    }
    return {};
}

// Keeps the first failure, naming the event path.
struct Parser
{
    const Tree&           tree; // its filters and reverbs
    std::filesystem::path directory;
    std::string           error;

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
        if (const std::string unknown = UnknownKey(v, { "input", "wheel", "curve" }); !unknown.empty())
            Error(at, std::string(key) + ": " + unknown);
        const std::string name = v.at("input").get<std::string>();
        const auto input = std::find_if(std::begin(k_inputs), std::end(k_inputs),
                                        [&](const InputName& candidate) { return name == candidate.name; });
        if (input == std::end(k_inputs))
        {
            Error(at, std::string(key) + ": unknown input \"" + name + "\"");
            return factor;
        }
        factor.input = input->input;
        factor.wheel = WheelOf(v.value("wheel", ""));
        if (input->perWheel != (factor.wheel != k_noWheel))
            Error(at, std::string(key) + ": \"" + name + (input->perWheel ? "\" needs a wheel" : "\" takes no wheel"));
        for (const json& point : v.at("curve"))
            factor.keys.push_back({ point.at(0).get<float>(), point.at(1).get<float>(),
                                    point.size() > 2 ? point.at(2).get<float>() : 0.0f });
        std::stable_sort(factor.keys.begin(), factor.keys.end(),
                         [](const CurveKey& a, const CurveKey& b) { return a.x < b.x; });
        return factor;
    }

    template <typename List>
    std::string ParseReference(const json& body, const char* key, const List& list, const std::string& at)
    {
        const std::string name = body.value(key, "");
        if (!name.empty() &&
            std::none_of(list.begin(), list.end(), [&](const auto& entry) { return entry.first == name; }))
            Error(at, std::string("no ") + key + " \"" + name + "\"");
        return name;
    }

    void ParseCommon(const json& body, const std::string& at, Node& node)
    {
        node.volume = ParseFactor(body, "volume", at);
        node.pitch  = ParseFactor(body, "pitch", at);
        node.filter = ParseReference(body, "filter", tree.filters, at);
        node.reverb = ParseReference(body, "reverb", tree.reverbs, at);
        if (body.contains("anchor"))
        {
            const std::string anchor = body.at("anchor").get<std::string>();
            node.anchorWheel = anchor.compare(0, 5, "wheel") == 0 ? WheelOf(anchor.substr(5)) : k_noWheel;
            node.anchor = node.anchorWheel != k_noWheel ? Anchor::Wheel : Anchor::Suspension;
            if (node.anchor == Anchor::Suspension && anchor != "suspension")
                Error(at, "unknown anchor \"" + anchor + "\"");
        }
        if (body.contains("position"))
        {
            const json& p = body.at("position");
            node.offset = { p.at(0).get<float>(), p.at(1).get<float>(), p.at(2).get<float>() };
        }
        if (body.contains("yaw"))
        {
            const float yaw = XMConvertToRadians(body.at("yaw").get<float>());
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
        node.gainLimit   = body.value("gainLimit", node.gainLimit);
    }

    void ParseEvents(const json& body, const std::string& at, Node& node)
    {
        for (const json& child : body.value("events", json::array()))
            node.children.push_back(ParseEvent(child, at));
    }

    Node ParseEvent(const json& body, const std::string& parent)
    {
        Node node;
        node.name = body.value("name", "");
        const std::string type = body.at("type").get<std::string>();
        const std::string at = parent + "/" + (node.name.empty() ? type : node.name);
        const auto known = std::find_if(std::begin(k_types), std::end(k_types),
                                        [&](const TypeName& candidate) { return type == candidate.name; });
        if (known == std::end(k_types))
        {
            Error(at, "unknown type \"" + type + "\"");
            return node;
        }
        node.type = known->type;
        const bool leaf = node.type == NodeType::Loop || node.type == NodeType::Burst;
        const bool selects = node.type == NodeType::Switch || node.type == NodeType::Crossfade;
        std::string unknown;
        if (leaf)
            unknown = UnknownKey(body, k_commonKeys, { "type", "name", "sample", "stereo", "loopStart", "randomStart",
                                                       "doNotRestart" });
        else if (selects)
            unknown = UnknownKey(body, k_commonKeys, { "type", "name", "events", "select", "wheel", "fadeTime",
                                                       "fadeExponent", "allowEmpty" });
        else
            unknown = UnknownKey(body, k_commonKeys, { "type", "name", "events" });
        if (!unknown.empty())
            Error(at, unknown);

        ParseCommon(body, at, node);
        if (leaf)
        {
            node.sample = body.value("sample", "");
            if (!node.sample.empty())
                node.sample = (directory / node.sample).lexically_normal().generic_string();
            node.stereo       = body.value("stereo", false);
            node.loopStart    = body.value("loopStart", 0u);
            node.randomStart  = body.value("randomStart", 0u);
            node.doNotRestart = body.value("doNotRestart", false);
            return node;
        }
        if (selects)
        {
            const std::string select = body.at("select").get<std::string>();
            if (select == "gear")
                node.select = Selector::Gear;
            else if (select == "surface")
                node.select = Selector::Surface;
            else
                Error(at, "unknown select \"" + select + "\"");
            node.selectWheel = WheelOf(body.value("wheel", ""));
            if ((node.select == Selector::Surface) != (node.selectWheel != k_noWheel))
                Error(at, "select \"surface\" needs a wheel, \"gear\" takes none");
            node.fadeTime     = body.value("fadeTime", 0.0f);
            node.fadeExponent = body.value("fadeExponent", 0.0f);
            node.allowEmpty   = body.value("allowEmpty", false);
        }
        ParseEvents(body, at, node);
        return node;
    }

    void ParseBank(const json& root, const char* name, Node& bank)
    {
        const json& body = root.at(name);
        if (const std::string unknown = UnknownKey(body, k_commonKeys, { "events" }); !unknown.empty())
            Error(name, unknown);
        bank.type = NodeType::Bank;
        bank.name = name;
        ParseCommon(body, name, bank);
        ParseEvents(body, name, bank);
    }
};

std::string ParseReverb(const json& j, Reverb& r)
{
    const std::pair<const char*, float*> fields[] = {
        { "density", &r.density },
        { "diffusion", &r.diffusion },
        { "gain", &r.gain },
        { "gainHf", &r.gainHf },
        { "gainLf", &r.gainLf },
        { "decayTime", &r.decayTime },
        { "decayHfRatio", &r.decayHfRatio },
        { "reflectionsGain", &r.reflectionsGain },
        { "reflectionsDelay", &r.reflectionsDelay },
        { "lateReverbGain", &r.lateReverbGain },
        { "lateReverbDelay", &r.lateReverbDelay },
        { "hfReference", &r.hfReference },
        { "lfReference", &r.lfReference },
    };
    for (const auto& item : j.items())
    {
        const auto field = std::find_if(std::begin(fields), std::end(fields),
                                        [&](const auto& candidate) { return item.key() == candidate.first; });
        if (field == std::end(fields))
            return "unknown key \"" + item.key() + "\"";
        *field->second = item.value().get<float>();
    }
    return {};
}

// Applies a sound set to its base tree. Returns the error, empty on success.
std::string ApplySoundSet(const json& set, const std::filesystem::path& directory, Tree& tree)
{
    if (std::string unknown = UnknownKey(set, { "format", "version", "base", "inside", "outside", "samples" });
        !unknown.empty())
        return unknown;
    for (Node& bank : tree.banks)
    {
        if (!set.contains(bank.name))
            continue;
        const json& view = set.at(bank.name);
        if (std::string unknown = UnknownKey(view, { "volume", "events" }); !unknown.empty())
            return bank.name + ": " + unknown;
        Scale(bank.volume, view.value("volume", 1.0f));
        const json events = view.value("events", json::object());
        for (const auto& item : events.items())
        {
            const std::string at = bank.name + "/" + item.key();
            if (std::string unknown = UnknownKey(item.value(), { "volume", "pitch" }); !unknown.empty())
                return at + ": " + unknown;
            bool found = false;
            for (Node& event : bank.children)
                if (event.name == item.key())
                {
                    Scale(event.volume, item.value().value("volume", 1.0f));
                    Scale(event.pitch, item.value().value("pitch", 1.0f));
                    found = true;
                }
            if (!found)
                return at + ": the base has no such event";
        }
    }

    const auto samples = set.value("samples", json::object()).get<std::map<std::string, std::string>>();
    std::map<std::string, bool> used;
    const auto replace = [&](const auto& self, Node& node) -> void {
        const std::string name = std::filesystem::path(node.sample).filename().string();
        if (const auto replacement = samples.find(name); replacement != samples.end())
        {
            used[name]       = true;
            node.sample      = (directory / replacement->second).lexically_normal().generic_string();
            node.loopStart   = 0; // points into the recording that went
            node.randomStart = 0;
        }
        for (Node& child : node.children)
            self(self, child);
    };
    for (Node& bank : tree.banks)
        replace(replace, bank);
    for (const auto& [name, replacement] : samples)
        if (!used.count(name))
            return "samples: the base does not play \"" + name + "\"";
    return {};
}

} // namespace

void Scale(Factor& factor, float gain)
{
    factor.constant *= gain;
    for (CurveKey& key : factor.keys)
        key.y *= gain;
}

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
    return refDistance / (std::max)(refDistance + rolloff * (distance - refDistance), k_minDenominator);
}

float CrossfadeGain(float u, float exponent)
{
    u = std::clamp(u, 0.0f, 1.0f);
    return (1.0f - exponent) * u + exponent * u * u;
}

bool Load(const std::string& path, Tree& out, std::string* error, std::vector<std::string>* files)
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
    const std::filesystem::path directory = std::filesystem::path(path).parent_path();
    Tree tree;
    try
    {
        const std::string format = root.value("format", "");
        if (format != "FoxSound" && format != "FoxSoundSet")
            return fail("format: expected \"FoxSound\" or \"FoxSoundSet\"");
        if (root.at("version").get<int>() != 1)
            return fail("unsupported version");
        if (files)
            files->push_back(path);
        if (format == "FoxSoundSet")
        {
            const std::string base = (directory / root.at("base").get<std::string>()).lexically_normal().generic_string();
            if (base == std::filesystem::path(path).lexically_normal().generic_string())
                return fail("base: names the set itself");
            if (!Load(base, tree, error, files))
                return false;
            if (const std::string message = ApplySoundSet(root, directory, tree); !message.empty())
                return fail(message);
            out = std::move(tree);
            return true;
        }
        if (const std::string unknown = UnknownKey(root, { "format", "version", "filters", "reverbs", "inside",
                                                           "outside" });
            !unknown.empty())
            return fail(unknown);
        const json filters = root.value("filters", json::object()), reverbs = root.value("reverbs", json::object());
        for (const auto& item : filters.items())
        {
            if (const std::string unknown = UnknownKey(item.value(), { "gain", "gainHf" }); !unknown.empty())
                return fail("filters/" + item.key() + ": " + unknown);
            tree.filters.emplace_back(item.key(), Filter{ item.value().value("gain", 1.0f),
                                                          item.value().value("gainHf", 1.0f) });
        }
        for (const auto& item : reverbs.items())
        {
            tree.reverbs.emplace_back(item.key(), Reverb{});
            if (const std::string message = ParseReverb(item.value(), tree.reverbs.back().second); !message.empty())
                return fail("reverbs/" + item.key() + ": " + message);
        }
        Parser parser{ tree, directory, {} };
        parser.ParseBank(root, "inside", tree.banks[Inside]);
        parser.ParseBank(root, "outside", tree.banks[Outside]);
        if (!parser.error.empty())
            return fail(parser.error);
    }
    catch (const json::exception& e)
    {
        return fail(e.what());
    }
    out = std::move(tree);
    return true;
}

void Merge(Tree& tree, Tree other)
{
    const std::string prefix = "merged/"; // keeps equally named filters and reverbs apart
    for (auto& [name, filter] : other.filters)
        tree.filters.emplace_back(prefix + name, filter);
    for (auto& [name, reverb] : other.reverbs)
        tree.reverbs.emplace_back(prefix + name, reverb);
    const auto rename = [&](const auto& self, Node& node) -> void {
        if (!node.filter.empty()) node.filter = prefix + node.filter;
        if (!node.reverb.empty()) node.reverb = prefix + node.reverb;
        for (Node& child : node.children)
            self(self, child);
    };
    for (size_t b = 0; b < tree.banks.size(); ++b)
    {
        rename(rename, other.banks[b]);
        std::vector<Node>& events = tree.banks[b].children;
        const std::vector<Node>& added = other.banks[b].children;
        events.erase(std::remove_if(events.begin(), events.end(),
                                    [&](const Node& event) {
                                        return !event.name.empty() &&
                                               std::any_of(added.begin(), added.end(),
                                                           [&](const Node& a) { return a.name == event.name; });
                                    }),
                     events.end());
        // The other bank's own volume, filter and distance model stay with its events.
        other.banks[b].type = NodeType::Multi;
        other.banks[b].name.clear();
        events.push_back(std::move(other.banks[b]));
    }
}

} // namespace SE::SoundTree
