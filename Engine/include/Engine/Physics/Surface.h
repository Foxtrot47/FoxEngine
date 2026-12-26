#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace SE {

// Ground surface of a collider (triangle or whole body): asphalt, kerb, grass...
// Ids are interned per process from surface names, so colliders cached by one
// level stay valid in another; a level's SurfaceTable gives them properties.
using SurfaceId = uint16_t;
inline constexpr SurfaceId k_defaultSurface = 0; // unnamed: default properties

// "" -> k_defaultSurface. Thread-safe; the same name always returns the same id.
SurfaceId InternSurface(const std::string& name);
// Name of an interned id ("" for k_defaultSurface or unknown ids).
std::string SurfaceName(SurfaceId id);

enum class SurfaceType : uint8_t { Road, Runoff, Kerb, Grass, Gravel, Dirt, Other };
const char* SurfaceTypeName(SurfaceType type);

// What a wheel feels on the surface (rFactor terrain feedback semantics).
struct SurfaceProperties
{
    SurfaceType type = SurfaceType::Road;
    float grip = 1.0f;              // multiplies tire friction
    float rollingResistance = 0.0f; // drag against the contact patch's motion per N of wheel load
    float bumpAmplitude = 0.0f;     // m, procedural surface roughness felt by the tires
    float bumpWavelength = 1.0f;    // m
    float sink = 0.0f;              // m the tires sink into a loose surface
    bool  legal = true;             // inside track limits
    std::string soundLmu;           // terrain branch of LMU vehicle sounds; empty = by type

    // soundLmu with the by-type fallback applied.
    const char* LmuSound() const;
};

// Procedural bump height (m) of a surface at a world X/Z position: smooth
// value noise with the surface's wavelength, within +-bumpAmplitude.
float SurfaceBumpHeight(const SurfaceProperties& surface, float x, float z);

// Properties by SurfaceId, loaded from a FoxSurfaces file:
//   { "format": "FoxSurfaces", "version": 1,
//     "surfaces": { "<name>": { "type": "kerb", "grip": 0.98, "rollingResistance": 0,
//                               "bump": [amplitude, wavelength], "sink": 0, "legal": false,
//                               "sounds": { "lmu": "rumbleflat" } } } }
// Every key of a surface is optional. Ids without an entry get the defaults.
class SurfaceTable
{
public:
    bool Load(const std::string& path, std::string* error = nullptr);
    void Set(const std::string& name, const SurfaceProperties& properties);
    const SurfaceProperties& Get(SurfaceId id) const
    {
        return id < m_properties.size() ? m_properties[id] : m_default;
    }
    bool Contains(SurfaceId id) const { return id < m_defined.size() && m_defined[id]; }

private:
    SurfaceProperties m_default;
    std::vector<SurfaceProperties> m_properties; // by SurfaceId
    std::vector<bool> m_defined;
};

} // namespace SE
