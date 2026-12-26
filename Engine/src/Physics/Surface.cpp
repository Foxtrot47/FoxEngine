#include "Engine/Physics/Surface.h"

#include <cmath>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <nlohmann/json.hpp>

namespace SE {

namespace {

std::mutex s_surfaceMutex;
std::vector<std::string>& SurfaceNames()
{
    static std::vector<std::string> names { "" }; // id 0 = default
    return names;
}
std::unordered_map<std::string, SurfaceId>& SurfaceIds()
{
    static std::unordered_map<std::string, SurfaceId> ids;
    return ids;
}

const char* const k_typeNames[] = { "road", "runoff", "kerb", "grass", "gravel", "dirt", "other" };

bool Fail(std::string* error, const std::string& message)
{
    if (error) *error = message;
    return false;
}

uint32_t Hash(int32_t x, int32_t z)
{
    uint32_t h = static_cast<uint32_t>(x) * 0x8DA6B343u ^ static_cast<uint32_t>(z) * 0xD8163841u;
    h ^= h >> 13;
    h *= 0x85EBCA6Bu;
    h ^= h >> 16;
    return h;
}

float Lattice(int32_t x, int32_t z)
{
    return static_cast<float>(Hash(x, z) & 0xFFFFu) * (2.0f / 65535.0f) - 1.0f;
}

float Fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

} // namespace

SurfaceId InternSurface(const std::string& name)
{
    if (name.empty())
        return k_defaultSurface;
    std::lock_guard<std::mutex> lock(s_surfaceMutex);
    auto& ids = SurfaceIds();
    const auto found = ids.find(name);
    if (found != ids.end())
        return found->second;
    auto& names = SurfaceNames();
    const SurfaceId id = static_cast<SurfaceId>(names.size());
    names.push_back(name);
    ids.emplace(name, id);
    return id;
}

std::string SurfaceName(SurfaceId id)
{
    std::lock_guard<std::mutex> lock(s_surfaceMutex);
    const auto& names = SurfaceNames();
    return id < names.size() ? names[id] : std::string();
}

const char* SurfaceTypeName(SurfaceType type)
{
    return k_typeNames[static_cast<size_t>(type)];
}

float SurfaceBumpHeight(const SurfaceProperties& surface, float x, float z)
{
    if (surface.bumpAmplitude <= 0.0f)
        return 0.0f;
    const float u = x / surface.bumpWavelength, v = z / surface.bumpWavelength;
    const float fu = std::floor(u), fv = std::floor(v);
    const int32_t iu = static_cast<int32_t>(fu), iv = static_cast<int32_t>(fv);
    const float tu = Fade(u - fu), tv = Fade(v - fv);
    const float a = Lattice(iu, iv), b = Lattice(iu + 1, iv);
    const float c = Lattice(iu, iv + 1), d = Lattice(iu + 1, iv + 1);
    const float top = a + (b - a) * tu, bottom = c + (d - c) * tu;
    return surface.bumpAmplitude * (top + (bottom - top) * tv);
}

void SurfaceTable::Set(const std::string& name, const SurfaceProperties& properties)
{
    const SurfaceId id = InternSurface(name);
    if (m_properties.size() <= id)
    {
        m_properties.resize(id + 1u, m_default);
        m_defined.resize(id + 1u, false);
    }
    m_properties[id] = properties;
    m_defined[id] = id != k_defaultSurface;
}

const char* SurfaceProperties::LmuSound() const
{
    if (!soundLmu.empty())
        return soundLmu.c_str();
    switch (type)
    {
    case SurfaceType::Kerb:   return "rumble";
    case SurfaceType::Grass:  return "grass";
    case SurfaceType::Gravel:
    case SurfaceType::Dirt:   return "gravel";
    default:                  return "road";
    }
}

bool SurfaceTable::Load(const std::string& path, std::string* error)
{
    using json = nlohmann::json;
    std::ifstream file(path);
    if (!file)
        return Fail(error, path + ": cannot open");
    const json root = json::parse(file, nullptr, false, true);
    if (root.is_discarded() || !root.is_object())
        return Fail(error, path + ": invalid JSON");
    for (const auto& item : root.items())
        if (item.key() != "format" && item.key() != "version" && item.key() != "surfaces" && item.key() != "_notes")
            return Fail(error, path + ": " + item.key() + ": unknown key");
    if (!root.contains("format") || root["format"] != "FoxSurfaces")
        return Fail(error, path + ": format: expected \"FoxSurfaces\"");
    if (!root.contains("version") || root["version"] != 1)
        return Fail(error, path + ": version: expected 1");
    if (!root.contains("surfaces") || !root["surfaces"].is_object())
        return Fail(error, path + ": surfaces: expected an object of named surfaces");

    SurfaceTable table;
    for (const auto& entry : root["surfaces"].items())
    {
        const std::string at = path + ": surfaces." + entry.key();
        const json& s = entry.value();
        if (entry.key().empty() || !s.is_object())
            return Fail(error, at + ": expected a named object");
        SurfaceProperties p;
        for (const auto& field : s.items())
        {
            const std::string& key = field.key();
            const json& value = field.value();
            auto number = [&](float& out, float min) {
                if (!value.is_number() || !std::isfinite(value.get<double>()) || value.get<float>() < min)
                    return Fail(error, at + "." + key + ": expected a number >= " + std::to_string(min));
                out = value.get<float>();
                return true;
            };
            if (key == "type")
            {
                bool found = false;
                for (size_t t = 0; t < std::size(k_typeNames); ++t)
                    if (value == k_typeNames[t])
                    {
                        p.type = static_cast<SurfaceType>(t);
                        found = true;
                    }
                if (!found)
                    return Fail(error, at + ".type: expected road, runoff, kerb, grass, gravel, dirt or other");
            }
            else if (key == "grip") { if (!number(p.grip, 0.0f)) return false; }
            else if (key == "rollingResistance") { if (!number(p.rollingResistance, 0.0f)) return false; }
            else if (key == "sink") { if (!number(p.sink, 0.0f)) return false; }
            else if (key == "legal")
            {
                if (!value.is_boolean())
                    return Fail(error, at + ".legal: expected a boolean");
                p.legal = value.get<bool>();
            }
            else if (key == "sounds")
            {
                if (!value.is_object())
                    return Fail(error, at + ".sounds: expected an object");
                for (const auto& sound : value.items())
                {
                    if (sound.key() != "lmu" || !sound.value().is_string())
                        return Fail(error, at + ".sounds." + sound.key() + ": expected \"lmu\" with a name");
                    p.soundLmu = sound.value().get<std::string>();
                }
            }
            else if (key == "bump")
            {
                if (!value.is_array() || value.size() != 2 || !value[0].is_number() || !value[1].is_number() ||
                    value[0].get<float>() < 0.0f || value[1].get<float>() <= 0.0f)
                    return Fail(error, at + ".bump: expected [amplitude >= 0, wavelength > 0] in metres");
                p.bumpAmplitude = value[0].get<float>();
                p.bumpWavelength = value[1].get<float>();
            }
            else
                return Fail(error, at + "." + key + ": unknown key");
        }
        table.Set(entry.key(), p);
    }
    *this = std::move(table);
    return true;
}

} // namespace SE
