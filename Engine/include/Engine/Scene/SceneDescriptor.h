#pragma once
#include <string>
#include <vector>
#include <array>
#include <cstdint>
#include "Engine/Scene/ActorTypes.h"
#include "Engine/Scene/LevelTypes.h"

namespace SE {

struct SceneDescriptor
{
    std::string name = "Untitled";

    // Mesh
    struct MeshEntry {
        uint64_t sourceEntityID = 0;
        std::string name = "Mesh";
        std::string path;
        std::array<float, 3> position = { 0.0f, 0.0f, 0.0f };
        std::array<float, 3> rotation = { 0.0f, 0.0f, 0.0f }; // euler degrees (pitch, yaw, roll)
        std::array<float, 3> scale = { 1.0f, 1.0f, 1.0f };
        float alphaCutoff = 0.0f; // if > 0, force alpha-test on submeshes with alpha textures
        bool castShadows = true;
        bool receiveShadows = true;
        bool collision = false; // static triangle collision, built at level load
        bool visible = true;    // false: collider only, never drawn
        float emissiveIntensity = 1.0f;     // multiplies its emissive materials (0 = off)
        float emissiveExposureWeight = k_defaultEmissiveExposureWeight;
    };
    std::vector<MeshEntry> meshes;

    // Skybox
    std::string skybox;

    // Optional equirectangular HDR panorama used for environment lighting.
    std::string reflectionPanorama;

    // Camera
    using CameraDesc = LevelCameraDefinition;
    CameraDesc camera;

    // Directional light (sun)
    using SunDesc = LevelDirectionalLightDefinition;
    SunDesc sun;

    enum class SkyMode { Panorama = 0, Procedural = 1 };
    SkyMode skyMode = SkyMode::Panorama;
    float iblIntensity = 1.0f;
    float diffuseIBLSaturation = 1.0f;
    float skyIntensity = 1.0f;
    float skyRotation  = 0.0f;
    float skyTurbidity = 1.0f;

    // Range of the cascaded shadow maps in metres; 0 keeps the camera far plane.
    struct ShadowsDesc {
        float distance = 0.0f;
        bool  contactShadows = true;
    };
    ShadowsDesc shadows;

    // Point lights
    using PointLightDesc = LevelPointLightDefinition;
    std::vector<PointLightDesc> pointLights;

    // Physics
    struct PhysicsDesc {
        struct FloorDesc {
            std::array<float, 3> min = { -30.0f, -0.5f, -30.0f };
            std::array<float, 3> max = {  30.0f,  0.0f,  30.0f };
            float friction    = 0.6f;
            float restitution = 0.4f;
        };
        FloorDesc floor;
        std::array<float, 3> characterSpawn = { 0.0f, 5.0f, 0.0f };
        bool                 gravity        = true;
    };
    PhysicsDesc physics;

    // Tone mapping
    struct ToneMappingDesc {
        int   op             = 1; // 0=Reinhard, 1=ACES
        float exposure       = 1.0f;
        bool  autoExposure   = true;  // false: `exposure` is an absolute multiplier
        float minEV100       = -5.0f;  // auto-exposure adaptation limits
        float maxEV100       = 20.0f;
        // Compensation curve (EV100, EV) points, ascending; empty = engine default.
        std::vector<std::array<float, 2>> exposureCurve;
        float adaptSpeedUp   = 3.0f;
        float adaptSpeedDown = 1.5f;
        float purkinje       = 0.6f;
    };
    ToneMappingDesc toneMapping;

    // Bloom
    struct ColorGradingDesc {
        float temperature     = 0.0f; // -1 cool .. +1 warm
        float tint            = 0.0f; // -1 magenta .. +1 green
        float saturation      = 1.0f;
        float contrast        = 1.0f;
        float vignette        = 0.0f; // 0 off .. 1 strong
        float vignetteFeather = 0.5f;
    };
    ColorGradingDesc colorGrading;

    struct BloomDesc {
        bool  enabled   = true;
        float threshold = 1.0f;
        float intensity = 0.1f;
        float scatter   = 0.7f;
    };
    BloomDesc bloom;

    // Volumetric fog
    struct FogDesc {
        bool  enabled          = false;
        float density          = 0.03f;
        float anisotropy       = 0.76f;
        float scatterIntensity = 1.0f;
        int   steps            = 48;
        float maxDistance      = 60.0f;
        float ambientColor[3]  = { 0.42f, 0.44f, 0.42f };
        float ambientIntensity = 0.45f;
        float heightFalloff    = 0.0f;
        float heightBase       = 0.0f;
        float noiseStrength    = 0.35f;
        float noiseScale       = 0.035f;
        float noiseSpeed       = 0.45f;
        float nearClearDistance = 0.0f;
        float distanceDensity   = 0.0f;
    };
    FogDesc fog;
    struct MotionBlurDesc {
        bool  enabled       = false;
        float shutterAngle  = 180.0f;
        float maxBlurPixels = 32.0f;
        int   samples       = 12;
    };
    MotionBlurDesc motionBlur;
    // Box-projected reflection probes (settings.reflectionProbes); the first 8 are used.
    struct ReflectionProbeDesc {
        std::array<float, 3> position = { 0.0f, 0.0f, 0.0f };
        std::array<float, 3> extents  = { 1.0f, 1.0f, 1.0f }; // half extents, > 0
        float                blendDistance = 5.0f;            // >= 0
    };
    std::vector<ReflectionProbeDesc> reflectionProbes;

    // Optional array of scene objects with explicit geometry and PBR material paths.
    // Rendered in addition to the main mesh. Enables a fully JSON-driven PBR showcase.
    struct SceneObject
    {
        enum class Type { Sphere, Plane } type = Type::Sphere;

        // Stamped from the owning entity, not the component JSON.
        uint64_t sourceEntityID = 0;
        std::string name;

        std::array<float, 3> position = { 0.f, 0.f, 0.f };
        float radius    = 1.0f;   // sphere radius
        float halfSizeX = 10.0f;  // plane half-extents (plane only)
        float halfSizeZ = 10.0f;

        // PBR material texture paths (DDS, relative to working dir)
        std::string albedoPath;
        std::string normalPath;
        std::string roughnessPath;
        std::string metallicPath;
        std::string emissivePath;
        float emissiveIntensity = 1.0f;
        std::array<float, 3> emissiveColor = { 1.f, 1.f, 1.f };

        std::array<float, 3> tint = { 1.f, 1.f, 1.f };
        bool planarReflection = false;
        float reflectionStrength = 1.0f;
        float reflectionResolutionScale = 0.5f;
        float roughnessScale = 1.0f;
        float metallicScale = 1.0f;
    };
    std::vector<SceneObject> objects;

    // Entities with only a transform: named markers (spawn points, waypoints)
    // scripts look up with fox.scene.find. Rendered as nothing.
    struct EmptyEntity
    {
        uint64_t sourceEntityID = 0;
        std::string name = "Empty";
        std::array<float, 3> position = { 0.0f, 0.0f, 0.0f };
        std::array<float, 3> rotation = { 0.0f, 0.0f, 0.0f }; // euler degrees (pitch, yaw, roll)
        std::array<float, 3> scale = { 1.0f, 1.0f, 1.0f };
    };
    std::vector<EmptyEntity> empties;

    // Particle emitters
    using ParticleEmitterDesc = LevelParticleEmitterDefinition;
    std::vector<ParticleEmitterDesc> particles;

    // Actor placements. components/properties/scripts are the level's
    // overrides (what is saved); resolved is the class's components with
    // those overrides applied, filled by the level loader (not saved).
    struct ActorEntry
    {
        uint64_t sourceEntityID = 0;
        std::string name = "Actor";
        std::string actorClass;
        std::array<float, 3> position = { 0.0f, 0.0f, 0.0f };
        std::array<float, 3> rotation = { 0.0f, 0.0f, 0.0f }; // euler degrees (pitch, yaw, roll)
        std::array<float, 3> scale = { 1.0f, 1.0f, 1.0f };
        nlohmann::json components = nlohmann::json::object();
        nlohmann::json properties = nlohmann::json::object();
        std::vector<LevelScriptDefinition> scripts;

        std::vector<ActorComponentDefinition> resolved;
        std::string resolveError; // the class could not be loaded; the actor has no components
    };
    std::vector<ActorEntry> actors;
};

} // namespace SE
