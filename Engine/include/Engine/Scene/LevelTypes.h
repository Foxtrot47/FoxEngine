#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace SE {

// A script component: a Lua class (fox.script) instantiated on an actor
// when the scene plays. properties holds only overrides of the defaults the
// script declares; entity references are LevelEntityID integers.
struct LevelScriptDefinition
{
    std::string    script;                                 // "Assets/Scripts/Spinner.lua"
    nlohmann::json properties = nlohmann::json::object();
};

// An actor placement: an instance of a Lua actor class (fox.actor). Only
// overrides are stored; the class supplies components and property defaults.
struct LevelActorDefinition
{
    std::string    actorClass;                             // "Assets/Scripts/Actors/Door.lua"
    // Per-component overrides keyed by the class's component name:
    // { "mesh": { "mesh": "Assets/Props/Door2.fbx" } }.
    nlohmann::json components = nlohmann::json::object();
    nlohmann::json properties = nlohmann::json::object();  // class property overrides
};

struct LevelTransformDefinition
{
    std::array<float, 3> position = { 0.0f, 0.0f, 0.0f };
    std::array<float, 3> rotationDegrees = { 0.0f, 0.0f, 0.0f };
    std::array<float, 3> scale = { 1.0f, 1.0f, 1.0f };
};

// Default meshRenderer emissiveExposureWeight (ToneMap::k_defaultEmissiveExposureWeight).
inline constexpr float k_defaultEmissiveExposureWeight = 0.1f;

struct LevelMeshRendererDefinition
{
    std::string mesh;
    float alphaCutoff = 0.0f;
    bool castShadows = true;
    bool receiveShadows = true;
    bool collision = false; // static triangle-mesh collider for physics
    bool visible = true;    // false keeps only the collider (invisible walls)
    // Multiplies the mesh's emissive materials (0 switches its lamps off).
    float emissiveIntensity = 1.0f;
    // How physically its emission follows exposure (ToneMap::SelfLitScale weight).
    float emissiveExposureWeight = k_defaultEmissiveExposureWeight;
};

struct LevelCameraDefinition
{
    // Stamped from the owning entity, not the component JSON.
    uint64_t sourceEntityID = 0;
    std::string name;

    std::array<float, 3> eye = { 0.0f, 5.0f, -10.0f };
    float yaw = 0.0f;
    float pitch = 0.0f;
    float nearZ = 0.15f;
    float farZ = 4000.0f;
    bool primary = true;
};

struct LevelDirectionalLightDefinition
{
    // Stamped from the owning entity, not the component JSON.
    uint64_t sourceEntityID = 0;
    std::string name;

    float elevation = 63.0f;
    float azimuth = -134.6f;
    float intensity = 1.0f;
    std::array<float, 3> color = { 1.0f, 1.0f, 1.0f };
};

struct LevelPointLightDefinition
{
    // Stamped from the owning entity, not the component JSON.
    uint64_t sourceEntityID = 0;
    std::string name;

    std::array<float, 3> position = { 0.0f, 5.0f, 0.0f };
    std::array<float, 3> color = { 1.0f, 1.0f, 1.0f };
    float radius = 50.0f;
    bool castShadow = false;
    bool flicker = false;
    float flickerAmplitude = 0.15f;
    float flickerFrequency = 7.0f;
    uint32_t flickerSeed = 0;
};

struct LevelSpotLightDefinition
{
    // Stamped from the owning entity, not the component JSON.
    uint64_t sourceEntityID = 0;
    std::string name;

    bool enabled = true;
    std::array<float, 3> position = { 0.0f, 5.0f, 0.0f };
    std::array<float, 3> direction = { 0.0f, -1.0f, 0.0f };
    std::array<float, 3> color = { 1.0f, 1.0f, 1.0f };
    float range = 50.0f;
    float innerAngle = 20.0f;
    float outerAngle = 35.0f;
    float intensity = 50.0f;
    float volumetricIntensity = 1.0f;
    float shadowBias = 0.0005f;
};

// A projected box decal (`decal` component). The entity transform places the box:
// the unit cube [-0.5, 0.5]^3 scaled by transform.scale (metres), projecting along
// its local -Y onto whatever opaque surface lies inside it. Texture u runs along
// local +X, v along local -Z.
struct LevelDecalDefinition
{
    std::string albedo;  // sRGB colour, alpha = coverage; empty = white
    std::string normal;  // tangent-space normal map (RG); empty = keep the surface normal
    std::array<float, 3> color = { 1.0f, 1.0f, 1.0f }; // linear tint of the albedo
    float opacity = 1.0f;          // 0..1, multiplies the albedo alpha
    float roughness = 0.5f;        // replaces the surface roughness by coverage
    float metallic = 0.0f;         // replaces the surface metallic by coverage
    float normalStrength = 1.0f;   // 0..1 weight of the normal map
    // Receiver normals within angleFadeStart degrees of the decal's +Y take the full
    // decal; it fades out by angleFadeEnd (> start, <= 90).
    float angleFadeStart = 60.0f;
    float angleFadeEnd = 80.0f;
    int   sortOrder = 0;           // higher draws over lower where decals overlap
    bool  affectAlbedo = true;     // colour (off: only normal/roughness/metallic)
    bool  affectMaterial = true;   // roughness and metallic
};

struct LevelMaterialDefinition
{
    std::string albedo;
    std::string normal;
    std::string roughness;
    std::string metallic;
    std::string emissive;
    float emissiveIntensity = 1.0f;
    std::array<float, 3> emissiveColor = { 1.0f, 1.0f, 1.0f };
    std::array<float, 3> tint = { 1.0f, 1.0f, 1.0f };
    bool planarReflection = false;
    float reflectionStrength = 1.0f;
    float reflectionResolutionScale = 0.5f;
    float roughnessScale = 1.0f;
    float metallicScale = 1.0f;
};

enum class LevelPrimitiveType { Sphere, Plane };

struct LevelPrimitiveRendererDefinition
{
    LevelPrimitiveType type = LevelPrimitiveType::Sphere;
    std::array<float, 3> position = { 0.0f, 0.0f, 0.0f };
    float radius = 1.0f;
    float halfSizeX = 10.0f;
    float halfSizeZ = 10.0f;
    LevelMaterialDefinition material;
};

struct LevelParticleEmitterDefinition
{
    // Stamped from the owning entity, not the component JSON.
    uint64_t sourceEntityID = 0;
    std::string name;

    std::array<float, 3> position = { 0.0f, 0.0f, 0.0f };
    float emitRate = 50.0f;
    int maxParticles = 1000;
    float lifetimeMin = 1.0f;
    float lifetimeMax = 3.0f;
    std::array<float, 3> velocityMin = { -1.0f, 1.0f, -1.0f };
    std::array<float, 3> velocityMax = { 1.0f, 5.0f, 1.0f };
    float sizeStart = 0.2f;
    float sizeEnd = 0.05f;
    std::array<float, 4> colorStart = { 1.0f, 0.8f, 0.2f, 1.0f };
    std::array<float, 4> colorEnd = { 1.0f, 0.2f, 0.0f, 0.0f };
    std::array<float, 3> gravity = { 0.0f, -2.0f, 0.0f };
    float spawnRadius = 0.0f;
    int spawnShape = 0; // 0=sphere, 1=box
    std::array<float, 3> spawnBoxExtents = { 1.0f, 1.0f, 1.0f };
    std::string texture;
    int atlasColumns = 1;
    int atlasRows = 1;
    int atlasFrameCount = 0;
    float atlasSpeed = 1.0f;
    float textureRotationDegrees = 0.0f;
    float softDistance = 0.5f;
    float aspectRatio = 1.0f;
    int blendMode = 0;
    float drag = 0.0f;
    int shaderMode = 0;
    int emitMode = 0;
    float rotationDegrees = 0.0f;
    bool randomRotation = true;
    float tracerStretch = 0.0f;
    float lightingInfluence = 0.0f;
};

} // namespace SE
