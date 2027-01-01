#include "Engine/Scene/SceneRuntime.h"
#include "Engine/Core/CacheFile.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

#include "Engine/Core/Logger.h"
#include "Engine/Physics/Ray.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneExtension.h"
#include "Engine/Scene/SceneLoader.h"
#include "Engine/Scene/LevelDependencyPlan.h"
#include "Engine/Scene/LevelRuntimeComponents.h"

using namespace DirectX;

namespace SE {

namespace {

// Actor classes are Lua modules, so they resolve here on the main thread and
// the load worker then plans their meshes. Levels without actors skip the parse;
// unreadable or malformed levels resolve nothing and the worker reports why.
ActorClassMap ResolvePlacedActorClasses(const std::string& scenePath, const std::string& levelJson,
                                        const std::function<ResolvedActorClass(const std::string&)>& resolver)
{
    ActorClassMap classes;
    if (!resolver)
        return classes;
    std::string text = levelJson;
    if (text.empty())
    {
        std::ifstream file(scenePath, std::ios::binary);
        if (!file)
            return classes;
        text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    if (text.find("\"actor\"") == std::string::npos)
        return classes;
    const nlohmann::json level = nlohmann::json::parse(text, nullptr, false);
    if (!level.is_object())
        return classes;
    const auto entities = level.find("entities");
    if (entities == level.end() || !entities->is_array())
        return classes;
    for (const auto& entity : *entities)
    {
        if (!entity.is_object())
            continue;
        const auto actor = entity.find("actor");
        if (actor == entity.end() || !actor->is_string())
            continue;
        const std::string path = LevelDependencyPlan::NormalizePath(actor->get<std::string>());
        if (classes.find(path) == classes.end())
            classes.emplace(path, resolver(path));
    }
    return classes;
}

bool NearlyEqual(float a, float b, float eps = 0.0001f)
{
    return std::fabs(a - b) <= eps;
}

bool EqualFloat3(const std::array<float, 3>& a, const std::array<float, 3>& b, float eps = 0.0001f)
{
    return NearlyEqual(a[0], b[0], eps) && NearlyEqual(a[1], b[1], eps) && NearlyEqual(a[2], b[2], eps);
}

bool EqualFloat4(const std::array<float, 4>& a, const std::array<float, 4>& b, float eps = 0.0001f)
{
    return NearlyEqual(a[0], b[0], eps) && NearlyEqual(a[1], b[1], eps) &&
           NearlyEqual(a[2], b[2], eps) && NearlyEqual(a[3], b[3], eps);
}

bool IsSameParticlePreset(const SceneDescriptor::ParticleEmitterDesc& a,
                          const SceneDescriptor::ParticleEmitterDesc& b)
{
    // Position is scene placement, not part of the preset's look — excluded from comparison.
    return NearlyEqual(a.emitRate, b.emitRate) &&
           a.maxParticles == b.maxParticles &&
           NearlyEqual(a.lifetimeMin, b.lifetimeMin) &&
           NearlyEqual(a.lifetimeMax, b.lifetimeMax) &&
           EqualFloat3(a.velocityMin, b.velocityMin) &&
           EqualFloat3(a.velocityMax, b.velocityMax) &&
           NearlyEqual(a.sizeStart, b.sizeStart) &&
           NearlyEqual(a.sizeEnd, b.sizeEnd) &&
           EqualFloat4(a.colorStart, b.colorStart) &&
           EqualFloat4(a.colorEnd, b.colorEnd) &&
           EqualFloat3(a.gravity, b.gravity) &&
           NearlyEqual(a.spawnRadius, b.spawnRadius) &&
           a.spawnShape == b.spawnShape &&
           EqualFloat3(a.spawnBoxExtents, b.spawnBoxExtents) &&
           a.texture == b.texture &&
           a.atlasColumns == b.atlasColumns &&
           a.atlasRows == b.atlasRows &&
           a.atlasFrameCount == b.atlasFrameCount &&
           NearlyEqual(a.atlasSpeed, b.atlasSpeed) &&
           NearlyEqual(a.textureRotationDegrees, b.textureRotationDegrees) &&
           NearlyEqual(a.softDistance, b.softDistance) &&
           NearlyEqual(a.aspectRatio, b.aspectRatio) &&
           a.blendMode == b.blendMode &&
           NearlyEqual(a.drag, b.drag) &&
           a.shaderMode == b.shaderMode &&
           a.emitMode == b.emitMode &&
           NearlyEqual(a.rotationDegrees, b.rotationDegrees) &&
           a.randomRotation == b.randomRotation &&
           NearlyEqual(a.tracerStretch, b.tracerStretch) &&
           NearlyEqual(a.lightingInfluence, b.lightingInfluence);
}


DirectX::XMMATRIX SceneObjectModel(const SceneDescriptor::SceneObject& object)
{
    using namespace DirectX;
    const XMMATRIX translate = XMMatrixTranslation(
        object.position[0], object.position[1], object.position[2]);
    if (object.type == SceneDescriptor::SceneObject::Type::Plane)
        return XMMatrixScaling(object.halfSizeX, 1.0f, object.halfSizeZ) * translate;
    return XMMatrixScaling(object.radius, object.radius, object.radius) * translate;
}

SpotLight MakeSpotLight(const SceneDescriptor::SpotLightDesc& def)
{
    SpotLight sl;
    sl.enabled = def.enabled;
    sl.position = { def.position[0], def.position[1], def.position[2] };
    sl.direction = { def.direction[0], def.direction[1], def.direction[2] };
    sl.color = { def.color[0], def.color[1], def.color[2] };
    sl.range = def.range;
    sl.innerAngle = def.innerAngle;
    sl.outerAngle = def.outerAngle;
    sl.intensity = def.intensity;
    sl.volumetricIntensity = def.volumetricIntensity;
    sl.shadowBias = def.shadowBias;
    return sl;
}

void StoreSpotLight(const SpotLight& sl, SceneDescriptor::SpotLightDesc& out)
{
    out.enabled = sl.enabled;
    out.position = { sl.position.x, sl.position.y, sl.position.z };
    out.direction = { sl.direction.x, sl.direction.y, sl.direction.z };
    out.color = { sl.color.x, sl.color.y, sl.color.z };
    out.range = sl.range;
    out.innerAngle = sl.innerAngle;
    out.outerAngle = sl.outerAngle;
    out.intensity = sl.intensity;
    out.volumetricIntensity = sl.volumetricIntensity;
    out.shadowBias = sl.shadowBias;
}

} // namespace

std::vector<ShadowSubMesh> SceneRuntime::BuildShadowSubMeshes(
    const std::vector<ForwardPipeline::SubMat>& materials)
{
    std::vector<ShadowSubMesh> shadowSubMeshes;
    shadowSubMeshes.reserve(materials.size());
    for (const auto& material : materials)
    {
        ShadowSubMesh subMesh;
        subMesh.cast = material.alphaMode != AlphaMode::Transparent;
        subMesh.billboard = material.billboard;
        if (material.alphaMode == AlphaMode::Cutout &&
            material.albedo && material.albedo->HasAlpha())
        {
            const ForwardPipeline::SlotTransform& slot = material.slots[ForwardPipeline::SlotAlbedo];
            subMesh.albedo      = material.albedo.get();
            subMesh.alphaCutoff = material.alphaCutoff;
            subMesh.uvSet       = slot.uvSet;
            subMesh.uvScale[0]  = slot.scale[0];
            subMesh.uvScale[1]  = slot.scale[1];
            subMesh.uvOffset[0] = slot.offset[0];
            subMesh.uvOffset[1] = slot.offset[1];
        }
        shadowSubMeshes.push_back(subMesh);
    }
    return shadowSubMeshes;
}

SceneRuntime::SceneRuntime() = default;

SceneRuntime::~SceneRuntime()
{
    m_levelLoad.Cancel();
    m_extension.reset();
    CancelRacingLines();
}

bool SceneRuntime::Init(Renderer& renderer, AssetManager& assets,
                        InputManager& input, AudioDevice& audio, uint32_t width, uint32_t height)
{
    m_renderer = &renderer;
    m_assets   = &assets;
    m_input    = &input;
    m_audio    = &audio;
    m_outputWidth  = width;
    m_outputHeight = height;

    Rhi::Device& device = renderer.GetRhi();

    if (!skybox.Init(device)) return false;
    if (!proceduralSky.Init(device)) return false;
    if (!m_mirrorRenderer.Init(device)) return false;
    if (!environmentLighting.Init(device)) return false;
    if (!pipeline.Init(device, assets)) return false;
    if (!decalRenderer.Init(device)) return false;
    pipeline.SetDecals(&decalRenderer);
    if (!m_shadowBatcher.Init(device)) return false;
    if (!shadowMap.Init(device, 2048)) return false;

    // Forward HDR render target with readable depth for screen-space effects.
    if (!m_forwardHDR_RT.Init(device, width, height, Rhi::Format::RGBA16_Float,
            /*withDepth=*/true))
        return false;

    // Normal + roughness MRT target (view-space normal xyz + roughness w)
    if (!m_normalRT.Init(device, width, height, Rhi::Format::RGBA16_Float))
        return false;

    if (!toneMap.Init(device)) return false;

    if (!localShadowAtlas.Init(device)) return false;
    if (!contactShadows.Init(device)) return false;
    if (!farSunShadow.Init(device)) return false;
    if (!occlusionCuller.Init(device)) return false;
    m_rayScene.Init(device);
    if (m_rayScene.IsSupported())
        pathTracer.Init(device);

    if (!bloom.Init(device, width, height)) return false;
    if (!m_motionBlur.Init(device, width, height)) return false;
    if (!m_reflectionProbes.Init(device)) return false;
    if (!ssao.Init(device, width, height)) return false;
    if (!gtao.Init(device, width, height)) return false;
    if (m_rayScene.IsSupported())
    {
        rtao.Init(device, width, height);
        rayReflections.Init(device, width, height);
        globalIllumination.Init(device);
    }
    if (!volFog.Init(device, width, height)) return false;
    if (!fxaa.Init(device)) return false;

    // Velocity buffer (UV-space motion vectors) + TAA
    if (!m_velocityRT.Init(device, width, height, Rhi::Format::RG16_Float))
        return false;
    if (!taa.Init(device, width, height)) return false;
    fxaa.enabled = false; // temporal AA is the default AA path

    // LDR intermediate RT for FXAA input
    if (!m_ldrRT.Init(device, width, height, device.BackBufferFormat()))
        return false;


    RefreshParticlePresets();
    return true;
}

void SceneRuntime::SetGameModule(GameModule* module)
{
    m_levelLoad.Cancel(); // a failed load may still hold data of the old module
    RemoveVehicles();
    m_extension.reset();
    m_gameModule = module;
    if (module)
        m_extension = module->CreateSceneExtension(*this);
}

void SceneRuntime::Shutdown()
{
    // The worker may still be creating D3D resources. Join it before the
    // device is released.
    m_levelLoad.Cancel();
    // Voices must go before the base engine shuts the audio device down.
    for (const auto& instance : vehicles)
        instance->sound.reset();
}

// --- Async scene loading -----------------------------------------------------

void SceneRuntime::RequestSceneLoad(const std::string& scenePath, std::string levelJson)
{
    m_pendingSceneLoad = scenePath;
    lastRequestedScenePath = scenePath;
    // Also the pending request's JSON: BeginAsyncSceneLoad reads it, and a
    // retry via RequestSceneLoad(lastRequestedScenePath, lastRequestedSceneJson)
    // reloads the same in-memory level.
    lastRequestedSceneJson = std::move(levelJson);
}

void SceneRuntime::BeginAsyncSceneLoad(const std::string& scenePath)
{
    m_levelLoad.Cancel();
    sceneLoadError.clear();
    m_lastLoadFailure.clear();
    m_completeSceneLoadNextFrame = false;
    m_loadingScenePath = scenePath;
    // What earlier scenes left behind. Not after the load: actors that spawn later need what it prepares for them.
    m_assets->ReleaseUnused();
    m_levelLoad.Start(scenePath, m_assets->CaptureSnapshot(), lastRequestedSceneJson,
                      ResolvePlacedActorClasses(scenePath, lastRequestedSceneJson, actorClassResolver), m_gameModule);
}

bool SceneRuntime::TickSceneLoad(const std::function<bool()>& pumpMessages)
{
    bool becameReady = false;
    if (m_completeSceneLoadNextFrame)
    {
        m_completeSceneLoadNextFrame = false;
        m_loadingScenePath.clear();
        ResetTemporalHistory(); // camera jumps on scene load
        globalIllumination.Reset();
        localShadowAtlas.InvalidateCache();
        SE_LOG_INFO("Scene ready — %s", currentDesc.name.c_str());
        becameReady = true;
    }

    bool startedLoadThisFrame = false;
    if (m_loadingScenePath.empty() && !m_pendingSceneLoad.empty())
    {
        const std::string scenePath = std::move(m_pendingSceneLoad);
        m_pendingSceneLoad.clear();
        BeginAsyncSceneLoad(scenePath);
        startedLoadThisFrame = true;
    }

    if (!startedLoadThisFrame && !m_loadingScenePath.empty())
    {
        m_levelLoad.PumpUploads(m_renderer->GetRhi(), *m_assets);
        const LevelLoadStatus operationStatus = m_levelLoad.GetStatus();
        if (operationStatus.state == LevelLoadState::Failed ||
            operationStatus.state == LevelLoadState::Cancelled)
        {
            sceneLoadError = operationStatus.failureReason.empty()
                ? "LEVEL LOAD FAILED" : operationStatus.failureReason;
            m_lastLoadFailure = sceneLoadError;
            m_loadingScenePath.clear();
        }
        else if (operationStatus.state == LevelLoadState::Complete)
        {
            auto prepared = m_levelLoad.TakePreparedLevel();
            if (prepared)
            {
                const bool loaded = ApplyScene(m_loadingScenePath, std::move(*prepared),
                                               pumpMessages);
                if (!loaded)
                    m_lastLoadFailure = sceneLoadError = "LEVEL LOAD FAILED";
                else
                    m_completeSceneLoadNextFrame = true;
            }
            m_loadingScenePath.clear();
        }
    }
    return becameReady;
}

// --- Scene apply (transactional) --------------------------------------------

bool SceneRuntime::ImportSceneMeshes(const SceneDescriptor& desc, PreparedLevel& prepared,
                                     const std::function<bool()>& pumpMessages,
                                     std::vector<LoadedMesh>& outMeshes)
{
    // Keep the active level alive until every replacement mesh has imported successfully.
    outMeshes.reserve(desc.meshes.size());
    for (size_t meshIndex = 0; meshIndex < desc.meshes.size(); ++meshIndex)
    {
        const auto& meshDesc = desc.meshes[meshIndex];
        if (meshDesc.path.empty())
            continue;

        LoadedMesh loaded;
        loaded.def = meshDesc;
        loaded.mesh = meshIndex < prepared.meshes.size()
            ? std::move(prepared.meshes[meshIndex]) : nullptr;
        if (!loaded.mesh)
        {
            sceneLoadError = "Mesh import failed or was cancelled";
            SE_LOG_WARN("Failed to load mesh: %s", meshDesc.path.c_str());
            return false;
        }

        loaded.materials = meshIndex < prepared.materials.size()
            ? std::move(prepared.materials[meshIndex])
            : std::vector<ForwardPipeline::SubMat>{};
        if (meshIndex < prepared.colliders.size())
            loaded.collider = std::move(prepared.colliders[meshIndex]);
        if (!pumpMessages())
            return false;

        for (auto& sm : loaded.materials)
        {
            sm.receiveShadows = meshDesc.receiveShadows;
            sm.emissiveIntensity = meshDesc.emissiveIntensity;
            sm.emissiveExposureWeight = meshDesc.emissiveExposureWeight;
            if (meshDesc.alphaCutoff > 0.0f &&
                sm.alphaMode == AlphaMode::Opaque &&
                sm.albedo && sm.albedo->HasAlpha())
            {
                sm.alphaMode   = AlphaMode::Cutout;
                sm.alphaCutoff = meshDesc.alphaCutoff;
            }
        }
        static_assert(k_defaultEmissiveExposureWeight == ToneMap::k_defaultEmissiveExposureWeight,
                      "level and renderer default emissive exposure weights must match");
        loaded.shadowSubMeshes = BuildShadowSubMeshes(loaded.materials);
        outMeshes.push_back(std::move(loaded));
    }
    return true;
}

bool SceneRuntime::CreateParticleSystems(const SceneDescriptor& desc, PreparedLevel& prepared,
                                         const std::function<bool()>& pumpMessages,
                                         std::vector<std::unique_ptr<ParticleSystem>>& outSystems,
                                         std::vector<SceneDescriptor::ParticleEmitterDesc>& outDescs)
{
    Rhi::Device& device = m_renderer->GetRhi();
    outSystems.reserve(desc.particles.size());
    outDescs.reserve(desc.particles.size());
    for (size_t particleIndex = 0; particleIndex < desc.particles.size(); ++particleIndex)
    {
        const auto& pe = desc.particles[particleIndex];
        if (!pumpMessages())
            return false;

        auto ps = std::make_unique<ParticleSystem>();
        ApplyParticleDescToSystem(pe, *ps);
        if (!ps->Init(device))
        {
            sceneLoadError = "Could not initialize particle emitter";
            return false;
        }
        if (particleIndex < prepared.particleTextures.size())
            ps->SetTexture(prepared.particleTextures[particleIndex]);
        outSystems.push_back(std::move(ps));
        outDescs.push_back(pe);
    }
    return true;
}

std::vector<int> SceneRuntime::MatchParticlePresets(
    const std::vector<SceneDescriptor::ParticleEmitterDesc>& descs) const
{
    std::vector<int> selected(descs.size(), -1);
    for (int i = 0; i < (int)descs.size(); ++i)
    {
        for (int p = 0; p < (int)particlePresetFiles.size(); ++p)
        {
            SceneDescriptor::ParticleEmitterDesc preset;
            if (!SceneLoader::LoadParticlePreset(particlePresetFiles[p], preset))
                continue;
            if (IsSameParticlePreset(descs[i], preset))
            {
                selected[i] = p;
                break;
            }
        }
    }
    return selected;
}

void SceneRuntime::SetupPlanarReflection(Rhi::Device& device)
{
    m_planarObjectIndex = -1;
    m_planarReflectionScale = 0.5f;
    for (size_t objectIndex = 0; objectIndex < sceneObjects.size(); ++objectIndex)
    {
        const auto& object = sceneObjects[objectIndex].def;
        if (object.type == SceneDescriptor::SceneObject::Type::Plane && object.planarReflection)
        {
            m_planarObjectIndex = static_cast<int>(objectIndex);
            m_planarReflectionY = object.position[1];
            m_planarReflectionStrength = object.reflectionStrength;
            m_planarReflectionScale = (std::max)(0.25f, (std::min)(1.0f, object.reflectionResolutionScale));
            break;
        }
    }
    m_planarReflectionRT.Shutdown();
    if (m_planarObjectIndex >= 0)
    {
        const uint32_t reflectionWidth = (std::max)(1u, static_cast<uint32_t>(m_outputWidth * m_planarReflectionScale));
        const uint32_t reflectionHeight = (std::max)(1u, static_cast<uint32_t>(m_outputHeight * m_planarReflectionScale));
        if (!m_planarReflectionRT.Init(device, reflectionWidth, reflectionHeight,
                Rhi::Format::RGBA16_Float, /*withDepth=*/true, /*generateMips=*/true))
        {
            SE_LOG_WARN("Planar reflection target creation failed; using environment reflection");
            m_planarObjectIndex = -1;
        }
    }
}

void SceneRuntime::ApplySceneSettings(const SceneDescriptor& desc)
{
    lights.sunEnabled = true;
    lights.elevDeg = desc.sun.elevation;
    lights.azimDeg = desc.sun.azimuth;
    lights.lightIntensity = desc.sun.intensity;
    lights.lightColor[0] = desc.sun.color[0];
    lights.lightColor[1] = desc.sun.color[1];
    lights.lightColor[2] = desc.sun.color[2];
    lights.iblIntensity = desc.iblIntensity;
    lights.diffuseIBLSaturation = desc.diffuseIBLSaturation;
    skyMode = desc.skyMode;
    skyTurbidity = desc.skyTurbidity;
    skybox.intensity = desc.skyIntensity;
    skybox.rotationDegrees = desc.skyRotation;
    lights.numLights = (std::min)(static_cast<int>(desc.pointLights.size()), 8);
    pointLightDescs = desc.pointLights;
    std::fill(std::begin(lightCastsShadow), std::end(lightCastsShadow), false);
    for (int i = 0; i < lights.numLights; ++i)
    {
        const auto& light = desc.pointLights[i];
        lights.lights[i].position = { light.position[0], light.position[1], light.position[2] };
        lights.lights[i].color = { light.color[0], light.color[1], light.color[2] };
        lights.lights[i].radius = light.radius;
        lights.lights[i].enabled = true;
        lightCastsShadow[i] = light.castShadow;
    }
    spotLights.clear();
    spotLightDescs.clear();
    const int spotCount = (std::min)(static_cast<int>(desc.spotLights.size()), SpotLight::k_maxSpotLights);
    spotLights.reserve(spotCount);
    spotLightDescs.reserve(spotCount);
    for (int i = 0; i < spotCount; ++i)
    {
        spotLights.push_back(MakeSpotLight(desc.spotLights[i]));
        spotLightDescs.push_back(desc.spotLights[i]);
    }
    ApplyGraphicsSettings();
    toneMap.ResetAutoExposure();
    m_preExposure = ToneMap::k_initialPreExposure; // the sky is built before the next frame begins
    toneMap.temperature = desc.colorGrading.temperature;
    toneMap.tint = desc.colorGrading.tint;
    toneMap.saturation = desc.colorGrading.saturation;
    toneMap.contrast = desc.colorGrading.contrast;
    toneMap.vignette = desc.colorGrading.vignette;
    toneMap.vignetteFeather = desc.colorGrading.vignetteFeather;
    volFog.enabled = desc.fog.enabled;
    volFog.density = desc.fog.density;
    volFog.anisotropy = desc.fog.anisotropy;
    volFog.scatterIntensity = desc.fog.scatterIntensity;
    volFog.steps = desc.fog.steps;
    volFog.maxDistance = desc.fog.maxDistance;
    std::copy(std::begin(desc.fog.ambientColor), std::end(desc.fog.ambientColor), volFog.ambientColor);
    volFog.ambientIntensity = desc.fog.ambientIntensity;
    volFog.heightFalloff = desc.fog.heightFalloff;
    volFog.heightBase = desc.fog.heightBase;
    volFog.noiseStrength = desc.fog.noiseStrength;
    volFog.noiseScale = desc.fog.noiseScale;
    volFog.noiseSpeed = desc.fog.noiseSpeed;
    volFog.nearClearDistance = desc.fog.nearClearDistance;
    volFog.distanceDensity = desc.fog.distanceDensity;
    m_reflectionProbeDescs = desc.reflectionProbes;
}

void SceneRuntime::ApplyGraphicsSettings()
{
    const GraphicsSettings& g = graphics;

    m_shadowDistance = g.shadows.distance;
    contactShadows.enabled = g.shadows.contactShadows;

    const auto& tm = g.toneMapping;
    toneMap.op = static_cast<ToneMap::Operator>(tm.op);
    toneMap.exposure = tm.exposure;
    toneMap.autoExposure = tm.autoExposure;
    toneMap.minEV100 = tm.minEV100;
    toneMap.maxEV100 = tm.maxEV100;
    toneMap.exposureCurve = tm.exposureCurve;
    toneMap.adaptSpeedUp = tm.adaptSpeedUp;
    toneMap.adaptSpeedDown = tm.adaptSpeedDown;
    toneMap.purkinje = tm.purkinje;

    bloom.enabled = g.bloom.enabled;
    bloom.threshold = g.bloom.threshold;
    bloom.intensity = g.bloom.intensity;
    bloom.scatter = g.bloom.scatter;

    motionBlur.enabled = g.motionBlur.enabled;
    motionBlur.shutterAngle = g.motionBlur.shutterAngle;
    motionBlur.maxBlurPixels = g.motionBlur.maxBlurPixels;
    motionBlur.samples = g.motionBlur.samples;

    const auto& ao = g.ambientOcclusion;
    aoEnabled = ao.enabled;
    aoTechnique = static_cast<AOTechnique>(ao.technique);
    ssao.radius = ao.ssao.radius;
    ssao.bias = ao.ssao.bias;
    ssao.power = ao.ssao.power;
    gtao.radius = ao.gtao.radius;
    gtao.falloff = ao.gtao.falloff;
    gtao.power = ao.gtao.power;
    gtao.slices = ao.gtao.slices;
    gtao.steps = ao.gtao.steps;
    gtao.thinOccluder = ao.gtao.thinOccluder;
    gtao.temporalFrames = ao.gtao.temporalFrames;
    gtao.denoisePasses = ao.gtao.denoisePasses;
    gtao.bounceAlbedo = ao.gtao.bounceAlbedo;
    rtao.radius = ao.rtao.radius;
    rtao.power = ao.rtao.power;
    rtao.samples = ao.rtao.samples;
    rtao.bounceAlbedo = ao.rtao.bounceAlbedo;
    rtao.halfRate = ao.rtao.halfRate;
    rayTracing = g.rayTracing;
    rayReflections.maxRoughness = g.reflections.maxRoughness;
    rayReflections.halfRate = g.reflections.halfRate;
    globalIllumination.spacing = g.globalIllumination.probeSpacing;

    using Method = GraphicsSettings::AntiAliasing::Method;
    const auto& aa = g.antiAliasing;
    const bool newFsr = aa.method == Method::FSR;
    const bool newTaa = aa.method == Method::TAA;
    if (newFsr != fsrEnabled || newTaa != taa.enabled)
        taa.ResetHistory();
    fsrEnabled = newFsr;
    taa.enabled = newTaa;
    frameGenerationEnabled = g.frameGeneration;
    fsrQuality = static_cast<int>(aa.fsr.quality);
    // FSR 4 keeps state across a reset, so its output depends on what ran before; not every GPU
    // has it either.
    fsrMachineLearning = aa.fsr.machineLearning && !m_deterministic;
    fsrSharpen = aa.fsr.sharpen;
    fsrSharpness = aa.fsr.sharpness;
    fsrVelocityFactor = aa.fsr.velocityFactor;
    fsr.SetVelocityFactor(fsrVelocityFactor);
    taa.blendFactor = aa.taa.blendFactor;
    taa.clampGamma = aa.taa.clampGamma;
    fxaa.enabled = aa.fxaa.enabled;
    fxaa.subpixQuality = aa.fxaa.subpixQuality;
    fxaa.edgeThreshold = aa.fxaa.edgeThreshold;
    fxaa.edgeThresholdMin = aa.fxaa.edgeThresholdMin;
}

bool SceneRuntime::ApplyScene(const std::string& scenePath, PreparedLevel&& prepared,
                              const std::function<bool()>& pumpMessages)
{
    LevelAsset level = std::move(prepared.level);
    SceneDescriptor desc = std::move(prepared.descriptor);

    if (!pumpMessages())
        return false;

    Rhi::Device& device = m_renderer->GetRhi();

    // --- Mesh entities ---
    std::vector<LoadedMesh> newLoadedMeshes;
    if (!ImportSceneMeshes(desc, prepared, pumpMessages, newLoadedMeshes))
        return false;

    // --- Runtime world (transactional rebuild) ---
    LevelWorld newWorld;
    if (!newWorld.Instantiate(level))
    {
        sceneLoadError = "Could not instantiate level world";
        return false;
    }
    CameraComponent* newCamera = newWorld.GetPrimaryCamera();
    if (!newCamera)
    {
        Entity* cameraEntity = newWorld.GetScene().CreateEntity("Fallback Camera");
        newCamera = cameraEntity->AddComponent<CameraComponent>();
        newCamera->nearZ = desc.camera.nearZ;
        newCamera->farZ = desc.camera.farZ;
    }
    {
        // Initial look direction from the authored yaw/pitch (degrees).
        const float yaw   = XMConvertToRadians(desc.camera.yaw);
        const float pitch = XMConvertToRadians(desc.camera.pitch);
        const XMFLOAT3 forward = {
            sinf(yaw) * cosf(pitch),
            sinf(pitch),
            cosf(yaw) * cosf(pitch)
        };
        newCamera->eye = { desc.camera.eye[0], desc.camera.eye[1], desc.camera.eye[2] };
        newCamera->target = {
            newCamera->eye.x + forward.x,
            newCamera->eye.y + forward.y,
            newCamera->eye.z + forward.z
        };
        newCamera->up = { 0.0f, 1.0f, 0.0f };
    }

    for (auto& loaded : newLoadedMeshes)
    {
        Entity* meshEntity = newWorld.FindBySourceID(loaded.def.sourceEntityID);
        if (!meshEntity || !(loaded.transform = meshEntity->GetComponent<TransformComponent>()))
        {
            sceneLoadError = "Mesh entity was not instantiated";
            return false;
        }
    }

    std::vector<LoadedDecal> newDecals;
    newDecals.reserve(desc.decals.size());
    for (size_t decalIndex = 0; decalIndex < desc.decals.size(); ++decalIndex)
    {
        const auto& def = desc.decals[decalIndex];
        Entity* decalEntity = newWorld.FindBySourceID(def.sourceEntityID);
        LoadedDecal loaded;
        loaded.def = def;
        if (!decalEntity || !(loaded.transform = decalEntity->GetComponent<TransformComponent>()))
        {
            sceneLoadError = "Decal entity was not instantiated";
            return false;
        }
        if (decalIndex < prepared.decalTextures.size())
        {
            loaded.albedo = std::move(prepared.decalTextures[decalIndex].first);
            loaded.normal = std::move(prepared.decalTextures[decalIndex].second);
        }
        newDecals.push_back(std::move(loaded));
    }

    std::vector<LoadedEmpty> newEmptyEntities;
    newEmptyEntities.reserve(desc.empties.size());
    for (const auto& def : desc.empties)
    {
        Entity* emptyEntity = newWorld.FindBySourceID(def.sourceEntityID);
        LoadedEmpty loaded;
        loaded.def = def;
        if (!emptyEntity || !(loaded.transform = emptyEntity->GetComponent<TransformComponent>()))
        {
            sceneLoadError = "Empty entity was not instantiated";
            return false;
        }
        newEmptyEntities.push_back(std::move(loaded));
    }

    // --- Physics world (rebuild) ---
    PhysicsWorld newPhysicsWorld;
    const float newFloorY = desc.physics.floor.max[1];
    const OBB newFloor = OBB::FromAABB(
        { desc.physics.floor.min[0], desc.physics.floor.min[1], desc.physics.floor.min[2] },
        { desc.physics.floor.max[0], desc.physics.floor.max[1], desc.physics.floor.max[2] });
    const BodyHandle newFloorBody = newPhysicsWorld.AddStaticBox(
        newFloor, desc.physics.floor.friction, desc.physics.floor.restitution,
        InternSurface(desc.physics.floor.surface));
    // Level geometry collision (meshes flagged "collision"); placed once at
    // load, so editor moves of these meshes do not move their colliders.
    for (auto& loaded : newLoadedMeshes)
        if (loaded.collider)
        {
            newPhysicsWorld.AddStaticMesh(loaded.collider, loaded.transform->position,
                                          loaded.transform->eulerDeg, loaded.transform->scale);
            XMStoreFloat4x4(&loaded.colliderWorld, loaded.transform->GetWorldMatrix());
        }

    // Character controller
    CharacterController newCharacterController;
    newCharacterController.position = {
        desc.physics.characterSpawn[0], desc.physics.characterSpawn[1],
        desc.physics.characterSpawn[2]
    };
    newCharacterController.gravityEnabled = desc.physics.gravity;

    // --- JSON scene objects (spheres / planes with explicit PBR textures) ---
    std::vector<LoadedObject> newSceneObjects;
    newSceneObjects.reserve(desc.objects.size());
    for (size_t objectIndex = 0; objectIndex < desc.objects.size(); ++objectIndex)
    {
        if (!pumpMessages())
            return false;

        LoadedObject lo;
        lo.def = desc.objects[objectIndex];
        if (objectIndex < prepared.objectMaterials.size())
            lo.mat = std::move(prepared.objectMaterials[objectIndex]);
        newSceneObjects.push_back(std::move(lo));
    }

    // --- Particle emitters (from scene JSON) ---
    std::vector<std::unique_ptr<ParticleSystem>> newParticleSystems;
    std::vector<SceneDescriptor::ParticleEmitterDesc> newParticleEmitterDescs;
    if (!CreateParticleSystems(desc, prepared, pumpMessages,
                               newParticleSystems, newParticleEmitterDescs))
        return false;
    std::vector<int> newSelectedParticlePreset = MatchParticlePresets(newParticleEmitterDescs);

    // --- Actors: parts, entities and bodies go into the incoming world ---
    std::vector<LoadedActor> newActors;
    newActors.reserve(desc.actors.size());
    for (const auto& def : desc.actors)
    {
        Entity* root = newWorld.FindBySourceID(def.sourceEntityID);
        if (!root)
        {
            sceneLoadError = "Actor entity was not instantiated";
            return false;
        }
        LoadedActor actor;
        actor.def = def;
        BuildActor(actor, newWorld.GetScene(), *root, newPhysicsWorld, false);
        if (auto* rigidBody = root->GetComponent<RigidBodyComponent>())
            rigidBody->useGravity = desc.physics.gravity;
        newActors.push_back(std::move(actor));
    }

    // The track corridor's edges come from the new world's colliders (level
    // meshes and actor parts) and the level's surface table.
    if (prepared.track)
    {
        const TrackProbeStats stats = prepared.track->Probe(newPhysicsWorld, *prepared.surfaces);
        SE_LOG_INFO("Track '%s': %.0f m, %zu corners, probed %d stations in %.2f s (%d without ground)",
                    prepared.track->Name().c_str(), prepared.track->Main().Length(),
                    prepared.track->Corners().size(), stats.stations, stats.seconds, stats.missingGround);
    }

    // Commit only after every replacement mesh has completed its import.
    if (onSceneUnloading && HasScene())
        onSceneUnloading();
    // Vehicles, balls and actors reference the outgoing world/physics, so they
    // go first (their entities and bodies die with the outgoing world).
    RemoveVehicles();
    CancelRacingLines(/*keepReady=*/true);
    balls.clear();
    actors.clear();
    world            = std::move(newWorld);
    camera           = newCamera;
    physicsWorld     = std::move(newPhysicsWorld);
    surfaces         = prepared.surfaces ? prepared.surfaces : std::make_shared<const SurfaceTable>();
    track            = prepared.track;
    RevalidateRacingLines(); // an unchanged track keeps its lines (editor play sessions)
    floorBody        = newFloorBody;
    floorY           = newFloorY;
    obbFloor         = newFloor;
    cc               = std::move(newCharacterController);
    gravityEnabled   = desc.physics.gravity;
    sceneObjects     = std::move(newSceneObjects);
    particleSystems  = std::move(newParticleSystems);
    particleEmitterDescs = std::move(newParticleEmitterDescs);
    selectedParticlePreset = std::move(newSelectedParticlePreset);
    loadedMeshes     = std::move(newLoadedMeshes);
    emptyEntities    = std::move(newEmptyEntities);
    decals           = std::move(newDecals);
    m_runtimeDecals.clear();
    actors           = std::move(newActors);
    environmentTexture = std::move(prepared.environment);
    iblTexture = std::move(prepared.iblEnvironment);
    levelDiagnostics = std::move(prepared.diagnostics);
    for (const LevelDiagnostic& diagnostic : levelDiagnostics)
        if (diagnostic.severity == LevelDiagnosticSeverity::Warning)
            SE_LOG_WARN("%s: %s: %s", scenePath.c_str(), diagnostic.path.c_str(), diagnostic.message.c_str());
    ApplySceneSettings(desc);
    UpdateEnvironmentLighting(/*forceRebuild=*/true, /*markProbesDirty=*/true);
    SetupPlanarReflection(device);

    currentScenePath = scenePath;
    currentDesc      = desc;
    sceneLoadError.clear();
    farSunShadow.Reset(); // cached from the previous level's meshes
    occlusionCuller.Reset();
    shadowMap.Reset();
    if (m_extension)
        m_extension->OnLevelLoaded(std::move(prepared.game));
    return true;
}

void SceneRuntime::ApplyParticleDescToSystem(const SceneDescriptor::ParticleEmitterDesc& d, ParticleSystem& ps)
{
    ps.config.position = { d.position[0], d.position[1], d.position[2] };
    ps.config.emitRate = d.emitRate;
    ps.config.maxParticles = d.maxParticles;
    ps.config.lifetimeMin = d.lifetimeMin;
    ps.config.lifetimeMax = d.lifetimeMax;
    ps.config.velocityMin = { d.velocityMin[0], d.velocityMin[1], d.velocityMin[2] };
    ps.config.velocityMax = { d.velocityMax[0], d.velocityMax[1], d.velocityMax[2] };
    ps.config.sizeStart = d.sizeStart;
    ps.config.sizeEnd = d.sizeEnd;
    ps.config.colorStart = { d.colorStart[0], d.colorStart[1], d.colorStart[2], d.colorStart[3] };
    ps.config.colorEnd = { d.colorEnd[0], d.colorEnd[1], d.colorEnd[2], d.colorEnd[3] };
    ps.config.gravity = { d.gravity[0], d.gravity[1], d.gravity[2] };
    ps.config.spawnRadius = d.spawnRadius;
    ps.config.spawnShape = d.spawnShape;
    ps.config.spawnBoxExtents = { d.spawnBoxExtents[0], d.spawnBoxExtents[1], d.spawnBoxExtents[2] };
    ps.config.atlasColumns = d.atlasColumns;
    ps.config.atlasRows = d.atlasRows;
    ps.config.atlasFrameCount = d.atlasFrameCount;
    ps.config.atlasSpeed = d.atlasSpeed;
    ps.config.textureRotationDegrees = d.textureRotationDegrees;
    ps.config.softDistance = d.softDistance;
    ps.config.aspectRatio = d.aspectRatio;
    ps.config.blendMode = d.blendMode;
    ps.config.drag = d.drag;
    ps.config.shaderMode = d.shaderMode;
    ps.config.emitMode = d.emitMode;
    ps.config.rotationDegrees = d.rotationDegrees;
    ps.config.randomRotation = d.randomRotation;
    ps.config.tracerStretch = d.tracerStretch;
    ps.config.lightingInfluence = d.lightingInfluence;
}

void SceneRuntime::SyncParticleDescFromSystem(const ParticleSystem& ps,
                                              SceneDescriptor::ParticleEmitterDesc& d)
{
    const ParticleEmitterConfig& c = ps.config;
    d.position = { c.position.x, c.position.y, c.position.z };
    d.emitRate = c.emitRate;
    d.maxParticles = c.maxParticles;
    d.lifetimeMin = c.lifetimeMin;
    d.lifetimeMax = c.lifetimeMax;
    d.velocityMin = { c.velocityMin.x, c.velocityMin.y, c.velocityMin.z };
    d.velocityMax = { c.velocityMax.x, c.velocityMax.y, c.velocityMax.z };
    d.sizeStart = c.sizeStart;
    d.sizeEnd = c.sizeEnd;
    d.colorStart = { c.colorStart.x, c.colorStart.y, c.colorStart.z, c.colorStart.w };
    d.colorEnd = { c.colorEnd.x, c.colorEnd.y, c.colorEnd.z, c.colorEnd.w };
    d.gravity = { c.gravity.x, c.gravity.y, c.gravity.z };
    d.spawnRadius = c.spawnRadius;
    d.spawnShape = c.spawnShape;
    d.spawnBoxExtents = { c.spawnBoxExtents.x, c.spawnBoxExtents.y, c.spawnBoxExtents.z };
    d.atlasColumns = c.atlasColumns;
    d.atlasRows = c.atlasRows;
    d.atlasFrameCount = c.atlasFrameCount;
    d.atlasSpeed = c.atlasSpeed;
    d.textureRotationDegrees = c.textureRotationDegrees;
    d.softDistance = c.softDistance;
    d.aspectRatio = c.aspectRatio;
    d.blendMode = c.blendMode;
    d.drag = c.drag;
    d.shaderMode = c.shaderMode;
    d.emitMode = c.emitMode;
    d.rotationDegrees = c.rotationDegrees;
    d.randomRotation = c.randomRotation;
    d.tracerStretch = c.tracerStretch;
    d.lightingInfluence = c.lightingInfluence;
}

void SceneRuntime::SyncDescriptorFromRuntime()
{
    if (!HasScene())
        return;
    SceneDescriptor& desc = currentDesc;

    // Sun + IBL
    desc.sun.elevation = lights.elevDeg;
    desc.sun.azimuth = lights.azimDeg;
    desc.sun.intensity = lights.lightIntensity;
    desc.sun.color = { lights.lightColor[0], lights.lightColor[1], lights.lightColor[2] };
    desc.iblIntensity = lights.iblIntensity;
    desc.diffuseIBLSaturation = lights.diffuseIBLSaturation;
    desc.skyMode = skyMode;
    desc.skyTurbidity = skyTurbidity;
    desc.skyIntensity = skybox.intensity;
    desc.skyRotation = skybox.rotationDegrees;

    // Point lights: descs hold base color + flicker settings; position and
    // radius are edited on the bound lights, shadow casting in the flag array.
    desc.pointLights = pointLightDescs;
    const int syncCount =
        (std::min)(static_cast<int>(desc.pointLights.size()), lights.numLights);
    for (int i = 0; i < syncCount; ++i)
    {
        auto& light = desc.pointLights[i];
        const auto& bound = lights.lights[i];
        light.position = { bound.position.x, bound.position.y, bound.position.z };
        light.radius = bound.radius;
        light.castShadow = lightCastsShadow[i];
    }

    // Spot lights: the descs keep identity and name, the live lights the edited fields.
    spotLightDescs.resize(spotLights.size());
    desc.spotLights = spotLightDescs;
    for (size_t i = 0; i < spotLights.size(); ++i)
        StoreSpotLight(spotLights[i], desc.spotLights[i]);

    // Camera: the fly pose is runtime-only, but clip planes are edited.
    desc.camera.nearZ = camera->nearZ;
    desc.camera.farZ = camera->farZ;

    // Entity definitions edited in place by tooling
    desc.meshes.clear();
    for (const auto& loaded : loadedMeshes)
        desc.meshes.push_back(loaded.def);
    desc.objects.clear();
    for (const auto& object : sceneObjects)
        desc.objects.push_back(object.def);
    desc.empties.clear();
    for (const auto& empty : emptyEntities)
    {
        SceneDescriptor::EmptyEntity def = empty.def;
        if (empty.transform)
        {
            def.position = { empty.transform->position.x, empty.transform->position.y,
                             empty.transform->position.z };
            def.rotation = { empty.transform->eulerDeg.x, empty.transform->eulerDeg.y,
                             empty.transform->eulerDeg.z };
            def.scale = { empty.transform->scale.x, empty.transform->scale.y,
                          empty.transform->scale.z };
        }
        desc.empties.push_back(std::move(def));
    }
    desc.decals.clear();
    for (const auto& decal : decals)
    {
        SceneDescriptor::DecalEntry def = decal.def;
        if (decal.transform)
        {
            const auto& t = *decal.transform;
            def.position = { t.position.x, t.position.y, t.position.z };
            def.rotation = { t.eulerDeg.x, t.eulerDeg.y, t.eulerDeg.z };
            def.scale = { t.scale.x, t.scale.y, t.scale.z };
        }
        desc.decals.push_back(std::move(def));
    }
    // Placed actors (spawned ones are runtime-only).
    desc.actors.clear();
    for (const auto& actor : actors)
    {
        if (actor.spawned)
            continue;
        SceneDescriptor::ActorEntry def = actor.def;
        if (actor.transform)
        {
            const auto& t = *actor.transform;
            def.position = { t.position.x, t.position.y, t.position.z };
            def.rotation = { t.eulerDeg.x, t.eulerDeg.y, t.eulerDeg.z };
            def.scale = { t.scale.x, t.scale.y, t.scale.z };
        }
        desc.actors.push_back(std::move(def));
    }

    // Particles: live edits target ParticleSystem::config
    for (size_t i = 0; i < particleSystems.size() && i < particleEmitterDescs.size(); ++i)
        SyncParticleDescFromSystem(*particleSystems[i], particleEmitterDescs[i]);
    desc.particles = particleEmitterDescs;

    // Physics: the Floor Y slider moves the slab, thickness is preserved.
    desc.physics.gravity = gravityEnabled;
    const float floorThickness = desc.physics.floor.max[1] - desc.physics.floor.min[1];
    desc.physics.floor.max[1] = floorY;
    desc.physics.floor.min[1] = floorY - floorThickness;

    // Post-process
    desc.colorGrading.temperature = toneMap.temperature;
    desc.colorGrading.tint = toneMap.tint;
    desc.colorGrading.saturation = toneMap.saturation;
    desc.colorGrading.contrast = toneMap.contrast;
    desc.colorGrading.vignette = toneMap.vignette;
    desc.colorGrading.vignetteFeather = toneMap.vignetteFeather;
    desc.fog.enabled = volFog.enabled;
    desc.fog.density = volFog.density;
    desc.fog.anisotropy = volFog.anisotropy;
    desc.fog.scatterIntensity = volFog.scatterIntensity;
    desc.fog.steps = volFog.steps;
    desc.fog.maxDistance = volFog.maxDistance;
    std::copy(std::begin(volFog.ambientColor), std::end(volFog.ambientColor),
              std::begin(desc.fog.ambientColor));
    desc.fog.ambientIntensity = volFog.ambientIntensity;
    desc.fog.heightFalloff = volFog.heightFalloff;
    desc.fog.heightBase = volFog.heightBase;
    desc.fog.noiseStrength = volFog.noiseStrength;
    desc.fog.noiseScale = volFog.noiseScale;
    desc.fog.noiseSpeed = volFog.noiseSpeed;
    desc.fog.nearClearDistance = volFog.nearClearDistance;
    desc.fog.distanceDensity = volFog.distanceDensity;
    desc.reflectionProbes = m_reflectionProbeDescs;
}

bool SceneRuntime::AddPointLight(const XMFLOAT3& position)
{
    if (lights.numLights >= 8)
        return false;
    SceneDescriptor::PointLightDesc def;
    def.position = { position.x, position.y, position.z };

    // Keep descs aligned with the bound light slots before appending.
    pointLightDescs.resize(lights.numLights);
    pointLightDescs.push_back(def);

    const int i = lights.numLights++;
    lights.lights[i].position = position;
    lights.lights[i].color = { def.color[0], def.color[1], def.color[2] };
    lights.lights[i].radius = def.radius;
    lights.lights[i].enabled = true;
    lightCastsShadow[i] = def.castShadow;
    return true;
}

SceneRuntime::DetachedPointLight SceneRuntime::RemovePointLight(int index)
{
    DetachedPointLight out;
    if (index < 0 || index >= lights.numLights)
        return out;
    pointLightDescs.resize(lights.numLights);
    out.light      = lights.lights[index];
    out.desc       = pointLightDescs[index];
    out.castShadow = lightCastsShadow[index];
    pointLightDescs.erase(pointLightDescs.begin() + index);
    for (int i = index; i < lights.numLights - 1; ++i)
    {
        lights.lights[i] = lights.lights[i + 1];
        lightCastsShadow[i] = lightCastsShadow[i + 1];
    }
    --lights.numLights;
    lights.lights[lights.numLights] = {};
    lightCastsShadow[lights.numLights] = false;
    return out;
}

bool SceneRuntime::InsertPointLight(int index, const DetachedPointLight& light)
{
    if (lights.numLights >= 8)
        return false;
    index = std::clamp(index, 0, lights.numLights);
    pointLightDescs.resize(lights.numLights);
    pointLightDescs.insert(pointLightDescs.begin() + index, light.desc);
    for (int i = lights.numLights; i > index; --i)
    {
        lights.lights[i] = lights.lights[i - 1];
        lightCastsShadow[i] = lightCastsShadow[i - 1];
    }
    lights.lights[index] = light.light;
    lightCastsShadow[index] = light.castShadow;
    ++lights.numLights;
    return true;
}

bool SceneRuntime::AddSpotLight(const XMFLOAT3& position)
{
    if (static_cast<int>(spotLights.size()) >= SpotLight::k_maxSpotLights)
        return false;
    SceneDescriptor::SpotLightDesc def;
    def.position = { position.x, position.y, position.z };
    spotLightDescs.resize(spotLights.size());
    spotLightDescs.push_back(def);
    spotLights.push_back(MakeSpotLight(def));
    return true;
}

SceneRuntime::DetachedSpotLight SceneRuntime::RemoveSpotLight(int index)
{
    DetachedSpotLight out;
    if (index < 0 || index >= static_cast<int>(spotLights.size()))
        return out;
    spotLightDescs.resize(spotLights.size());
    out.light = spotLights[index];
    out.desc  = spotLightDescs[index];
    spotLights.erase(spotLights.begin() + index);
    spotLightDescs.erase(spotLightDescs.begin() + index);
    return out;
}

bool SceneRuntime::InsertSpotLight(int index, const DetachedSpotLight& light)
{
    if (static_cast<int>(spotLights.size()) >= SpotLight::k_maxSpotLights)
        return false;
    index = std::clamp(index, 0, static_cast<int>(spotLights.size()));
    spotLightDescs.resize(spotLights.size());
    spotLights.insert(spotLights.begin() + index, light.light);
    spotLightDescs.insert(spotLightDescs.begin() + index, light.desc);
    return true;
}

bool SceneRuntime::AddParticleEmitter(const XMFLOAT3& position)
{
    if (!m_renderer)
        return false;
    SceneDescriptor::ParticleEmitterDesc def;
    def.position = { position.x, position.y, position.z };
    def.shaderMode = 1; // procedural ember — visible without an assigned texture

    auto ps = std::make_unique<ParticleSystem>();
    ApplyParticleDescToSystem(def, *ps);
    if (!ps->Init(m_renderer->GetRhi()))
        return false;
    particleSystems.push_back(std::move(ps));
    particleEmitterDescs.push_back(def);
    selectedParticlePreset.push_back(-1);
    return true;
}

SceneRuntime::DetachedEmitter SceneRuntime::RemoveParticleEmitter(int index)
{
    DetachedEmitter out;
    if (index < 0 || index >= static_cast<int>(particleSystems.size()))
        return out;
    out.system = std::move(particleSystems[index]);
    particleSystems.erase(particleSystems.begin() + index);
    if (index < static_cast<int>(particleEmitterDescs.size()))
    {
        out.desc = std::move(particleEmitterDescs[index]);
        particleEmitterDescs.erase(particleEmitterDescs.begin() + index);
    }
    if (index < static_cast<int>(selectedParticlePreset.size()))
    {
        out.preset = selectedParticlePreset[index];
        selectedParticlePreset.erase(selectedParticlePreset.begin() + index);
    }
    return out;
}

void SceneRuntime::InsertParticleEmitter(int index, DetachedEmitter emitter)
{
    if (!emitter.system)
        return;
    const int count = static_cast<int>(particleSystems.size());
    index = std::clamp(index, 0, count);
    // Keep the parallel arrays aligned with the systems before inserting.
    particleEmitterDescs.resize(count);
    selectedParticlePreset.resize(count, -1);
    particleSystems.insert(particleSystems.begin() + index, std::move(emitter.system));
    particleEmitterDescs.insert(particleEmitterDescs.begin() + index, std::move(emitter.desc));
    selectedParticlePreset.insert(selectedParticlePreset.begin() + index, emitter.preset);
}

bool SceneRuntime::AddSceneObject(SceneDescriptor::SceneObject::Type type,
                                  const XMFLOAT3& position)
{
    if (!m_assets)
        return false;
    LoadedObject lo;
    lo.def.type = type;
    lo.def.position = { position.x, position.y, position.z };
    lo.mat.albedo = m_assets->GetDefaultWhite();
    lo.mat.normal = m_assets->GetDefaultNormal();
    lo.mat.roughness = m_assets->GetDefaultWhite();
    lo.mat.metallic = m_assets->GetDefaultBlack();
    lo.mat.emissive = m_assets->GetDefaultBlack();
    sceneObjects.push_back(std::move(lo));
    return true;
}

SceneRuntime::LoadedObject SceneRuntime::RemoveSceneObject(int index)
{
    if (index < 0 || index >= static_cast<int>(sceneObjects.size()))
        return {};
    LoadedObject out = std::move(sceneObjects[index]);
    sceneObjects.erase(sceneObjects.begin() + index);
    if (m_planarObjectIndex == index)
        m_planarObjectIndex = -1;
    else if (m_planarObjectIndex > index)
        --m_planarObjectIndex;
    return out;
}

void SceneRuntime::InsertSceneObject(int index, LoadedObject object)
{
    index = std::clamp(index, 0, static_cast<int>(sceneObjects.size()));
    if (m_planarObjectIndex >= index)
        ++m_planarObjectIndex;
    // Re-adopt a restored reflector; the planar RT outlives its removal.
    if (object.def.planarReflection && m_planarObjectIndex < 0 &&
        m_planarReflectionRT.IsValid())
        m_planarObjectIndex = index;
    sceneObjects.insert(sceneObjects.begin() + index, std::move(object));
}

SceneRuntime::LoadedMesh SceneRuntime::RemoveMesh(int index)
{
    if (index < 0 || index >= static_cast<int>(loadedMeshes.size()))
        return {};
    LoadedMesh out = std::move(loadedMeshes[index]);
    loadedMeshes.erase(loadedMeshes.begin() + index);
    return out;
}

void SceneRuntime::InsertMesh(int index, LoadedMesh mesh)
{
    index = std::clamp(index, 0, static_cast<int>(loadedMeshes.size()));
    loadedMeshes.insert(loadedMeshes.begin() + index, std::move(mesh));
}

int SceneRuntime::DuplicatePointLight(int index)
{
    if (index < 0 || index >= lights.numLights || lights.numLights >= 8)
        return -1;
    pointLightDescs.resize(lights.numLights);

    // Descs hold base color/flicker; position and radius are live-edited on
    // the bound slot, so copy those from the source light.
    SceneDescriptor::PointLightDesc def = pointLightDescs[index];
    def.sourceEntityID = 0; // a fresh id is assigned on save
    const auto& source = lights.lights[index];
    def.position = { source.position.x, source.position.y, source.position.z };
    def.radius = source.radius;
    pointLightDescs.push_back(def);

    const int i = lights.numLights++;
    lights.lights[i] = source;
    lights.lights[i].enabled = true;
    lightCastsShadow[i] = lightCastsShadow[index];
    return i;
}

int SceneRuntime::DuplicateSpotLight(int index)
{
    if (index < 0 || index >= static_cast<int>(spotLights.size()) ||
        static_cast<int>(spotLights.size()) >= SpotLight::k_maxSpotLights)
        return -1;
    spotLightDescs.resize(spotLights.size());
    SceneDescriptor::SpotLightDesc def = spotLightDescs[index];
    def.sourceEntityID = 0; // a fresh id is assigned on save
    spotLightDescs.push_back(def);
    SpotLight copy = spotLights[index];
    copy.enabled = true;
    spotLights.push_back(copy);
    return static_cast<int>(spotLights.size()) - 1;
}

int SceneRuntime::DuplicateParticleEmitter(int index)
{
    if (!m_renderer ||
        index < 0 || index >= static_cast<int>(particleSystems.size()) ||
        index >= static_cast<int>(particleEmitterDescs.size()))
        return -1;

    SceneDescriptor::ParticleEmitterDesc def = particleEmitterDescs[index];
    SyncParticleDescFromSystem(*particleSystems[index], def);
    def.sourceEntityID = 0; // a fresh id is assigned on save

    auto ps = std::make_unique<ParticleSystem>();
    ApplyParticleDescToSystem(def, *ps);
    if (!ps->Init(m_renderer->GetRhi()))
        return -1;
    ps->SetTexture(particleSystems[index]->GetTexture());
    particleSystems.push_back(std::move(ps));
    particleEmitterDescs.push_back(def);
    selectedParticlePreset.push_back(
        index < static_cast<int>(selectedParticlePreset.size())
            ? selectedParticlePreset[index] : -1);
    return static_cast<int>(particleSystems.size()) - 1;
}

int SceneRuntime::DuplicateSceneObject(int index)
{
    if (index < 0 || index >= static_cast<int>(sceneObjects.size()))
        return -1;
    LoadedObject copy;
    copy.def = sceneObjects[index].def;
    copy.def.planarReflection = false; // only one authored planar reflector
    copy.def.sourceEntityID = 0; // a fresh id is assigned on save
    copy.mat = sceneObjects[index].mat;
    sceneObjects.push_back(std::move(copy));
    return static_cast<int>(sceneObjects.size()) - 1;
}

int SceneRuntime::DuplicateMesh(int index)
{
    if (index < 0 || index >= static_cast<int>(loadedMeshes.size()))
        return -1;
    const LoadedMesh& source = loadedMeshes[index];
    LoadedMesh copy;
    copy.def = source.def;
    copy.def.sourceEntityID = 0; // a fresh id is assigned on save
    copy.mesh = source.mesh;
    copy.materials = source.materials;
    copy.shadowSubMeshes = source.shadowSubMeshes;

    Entity* entity = world.GetScene().CreateEntity(copy.def.name);
    auto* transform = entity->AddComponent<TransformComponent>();
    if (source.transform)
    {
        transform->position = source.transform->position;
        transform->eulerDeg = source.transform->eulerDeg;
        transform->scale    = source.transform->scale;
    }
    copy.transform = transform;
    loadedMeshes.push_back(std::move(copy));
    return static_cast<int>(loadedMeshes.size()) - 1;
}

int SceneRuntime::AddLoadedMesh(const std::string& path, AssetHandle<Mesh> mesh,
                                std::vector<ForwardPipeline::SubMat> materials,
                                const DirectX::XMFLOAT3& position)
{
    if (!mesh)
        return -1;
    LoadedMesh entry;
    entry.def.path = path;
    const size_t slash = path.find_last_of("/\\");
    const size_t dot = path.rfind('.');
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    entry.def.name = path.substr(start,
        dot != std::string::npos && dot > start ? dot - start : std::string::npos);
    entry.def.position = { position.x, position.y, position.z };
    entry.mesh = std::move(mesh);
    entry.materials = std::move(materials);
    for (auto& sm : entry.materials)
    {
        sm.receiveShadows = entry.def.receiveShadows;
        sm.emissiveIntensity = entry.def.emissiveIntensity;
        sm.emissiveExposureWeight = entry.def.emissiveExposureWeight;
    }
    entry.shadowSubMeshes = BuildShadowSubMeshes(entry.materials);

    Entity* entity = world.GetScene().CreateEntity(entry.def.name);
    auto* transform = entity->AddComponent<TransformComponent>();
    transform->position = position;
    entry.transform = transform;
    loadedMeshes.push_back(std::move(entry));
    return static_cast<int>(loadedMeshes.size()) - 1;
}

bool SceneRuntime::AddEmpty(const XMFLOAT3& position)
{
    LoadedEmpty entry;
    entry.def.position = { position.x, position.y, position.z };
    Entity* entity = world.GetScene().CreateEntity(entry.def.name);
    entity->AddComponent<LevelIdentityComponent>(0);
    auto* transform = entity->AddComponent<TransformComponent>();
    transform->position = position;
    entry.transform = transform;
    emptyEntities.push_back(std::move(entry));
    return true;
}

SceneRuntime::LoadedEmpty SceneRuntime::RemoveEmpty(int index)
{
    if (index < 0 || index >= static_cast<int>(emptyEntities.size()))
        return {};
    LoadedEmpty out = std::move(emptyEntities[index]);
    emptyEntities.erase(emptyEntities.begin() + index);
    return out;
}

void SceneRuntime::InsertEmpty(int index, LoadedEmpty empty)
{
    index = std::clamp(index, 0, static_cast<int>(emptyEntities.size()));
    emptyEntities.insert(emptyEntities.begin() + index, std::move(empty));
}

int SceneRuntime::DuplicateEmpty(int index)
{
    if (index < 0 || index >= static_cast<int>(emptyEntities.size()))
        return -1;
    const LoadedEmpty& source = emptyEntities[index];
    LoadedEmpty copy;
    copy.def = source.def;
    copy.def.sourceEntityID = 0; // a fresh id is assigned on save

    Entity* entity = world.GetScene().CreateEntity(copy.def.name);
    entity->AddComponent<LevelIdentityComponent>(0);
    auto* transform = entity->AddComponent<TransformComponent>();
    if (source.transform)
    {
        transform->position = source.transform->position;
        transform->eulerDeg = source.transform->eulerDeg;
        transform->scale    = source.transform->scale;
    }
    copy.transform = transform;
    emptyEntities.push_back(std::move(copy));
    return static_cast<int>(emptyEntities.size()) - 1;
}

// --- Scripted entity state ---------------------------------------------------

void SceneRuntime::ApplyEntityTransform(const Entity& entity)
{
    const auto* transform = entity.GetComponent<TransformComponent>();
    if (!transform)
        return;

    const auto* identity = entity.GetComponent<LevelIdentityComponent>();
    if (identity && identity->sourceID != 0)
    {
        const LevelEntityID id = identity->sourceID;
        XMFLOAT3 worldPosition;
        XMStoreFloat3(&worldPosition, transform->GetWorldMatrix().r[3]);
        const std::array<float, 3> position = { worldPosition.x, worldPosition.y, worldPosition.z };

        const int lightCount = (std::min)(lights.numLights, static_cast<int>(pointLightDescs.size()));
        for (int i = 0; i < lightCount; ++i)
        {
            if (pointLightDescs[i].sourceEntityID != id)
                continue;
            lights.lights[i].position = worldPosition;
            pointLightDescs[i].position = position;
        }
        for (size_t i = 0; i < spotLights.size() && i < spotLightDescs.size(); ++i)
        {
            if (spotLightDescs[i].sourceEntityID != id)
                continue;
            spotLights[i].position = worldPosition;
            spotLightDescs[i].position = position;
        }
        for (size_t i = 0; i < particleSystems.size() && i < particleEmitterDescs.size(); ++i)
        {
            if (particleEmitterDescs[i].sourceEntityID != id)
                continue;
            particleSystems[i]->config.position = worldPosition;
            particleEmitterDescs[i].position = position;
        }
        for (auto& object : sceneObjects)
            if (object.def.sourceEntityID == id)
                object.def.position = position;
    }

    for (const TransformComponent* child : transform->children)
        if (const Entity* owner = child->GetOwner())
            ApplyEntityTransform(*owner);
}

void SceneRuntime::SetEntityActive(Entity& entity, bool active)
{
    entity.active = active;

    if (const auto* transform = entity.GetComponent<TransformComponent>())
    {
        for (auto& mesh : loadedMeshes)
            if (mesh.transform == transform)
                mesh.visible = active;
        for (auto& decal : decals)
            if (decal.transform == transform)
                decal.visible = active;
    }

    if (entity.GetComponent<ActorComponent>())
    {
        if (LoadedActor* actor = FindActor(entity.GetID()))
            RefreshActorState(*actor);
    }
    else
    {
        LoadedActor* owner = nullptr;
        if (FindActorPart(entity.GetID(), &owner))
            RefreshActorState(*owner);
    }

    const auto* identity = entity.GetComponent<LevelIdentityComponent>();
    if (!identity || identity->sourceID == 0)
        return;
    const LevelEntityID id = identity->sourceID;

    // Same switches as the editor outliner's visibility toggles.
    const int lightCount = (std::min)(lights.numLights, static_cast<int>(pointLightDescs.size()));
    for (int i = 0; i < lightCount; ++i)
        if (pointLightDescs[i].sourceEntityID == id)
            lights.lights[i].enabled = active;
    for (size_t i = 0; i < spotLights.size() && i < spotLightDescs.size(); ++i)
        if (spotLightDescs[i].sourceEntityID == id)
            spotLights[i].enabled = active;
    for (size_t i = 0; i < particleSystems.size() && i < particleEmitterDescs.size(); ++i)
        if (particleEmitterDescs[i].sourceEntityID == id)
            particleSystems[i]->enabled = active;
    for (auto& object : sceneObjects)
        if (object.def.sourceEntityID == id)
            object.visible = active;
}

void SceneRuntime::RefreshParticlePresets()
{
    particlePresetFiles = SceneLoader::ScanParticlePresetDirectory("Assets/Particles/Presets");
}

// --- Per-frame update --------------------------------------------------------

void SceneRuntime::Update(float dt, float totalTime)
{
    Rhi::Device& device = m_renderer->GetRhi();
    m_lastUpdateDt = dt;

    world.GetScene().Update(dt);
    if (m_extension)
        m_extension->OnUpdate();
    PollRacingLines();
    UpdateDrivers();
    UpdateActors();
    if (simulatePhysics)
        physicsWorld.Step(dt);
    PumpVehicleSpawn();
    UpdateVehicleLamps();
    UpdateVehicleSmoke(dt);
    UpdateVehicleTireMarks();
    if (m_extension)
        m_extension->OnPostPhysics(simulatePhysics ? dt : 0.0f);
    UpdateLineAssist();
    UpdateLapClocks(simulatePhysics ? dt : 0.0f);
    UpdateRuntimeDecals(dt);
    for (auto& ps : particleSystems)
        ps->Update(device, dt);
    for (auto& actor : actors)
        for (auto& part : actor.parts)
            if (part.particles)
                part.particles->Update(device, dt);

    m_lastTotalTime = totalTime;
    UpdatePointLightFlicker(totalTime - m_flickerStart);
    if (rayView != RayView::Reference) // which adds up its samples of one moment
        pipeline.SetTime(totalTime - m_flickerStart);

    if (castRay)
    {
        Ray ray;
        XMVECTOR eye = XMLoadFloat3(&camera->eye);
        XMVECTOR dir = XMVector3Normalize(
            XMVectorSubtract(XMLoadFloat3(&camera->target), eye));
        XMStoreFloat3(&ray.origin,    eye);
        XMStoreFloat3(&ray.direction, dir);
        rayHitValid = physicsWorld.Raycast(ray, rayHit);
    }
    else
    {
        rayHitValid = false;
    }
}

// Scene-driven firelight: modulate live light color from the base descriptor
// color so UI edits target the descriptor and never fight the modulation.
void SceneRuntime::UpdatePointLightFlicker(float time)
{
    for (int i = 0; i < lights.numLights && i < static_cast<int>(pointLightDescs.size()); ++i)
    {
        const auto& source = pointLightDescs[i];
        float factor = 1.0f;
        if (source.flicker && rayView != RayView::Reference) // which starts over whenever a light changes
        {
            const float phase = static_cast<float>(source.flickerSeed) * 1.618034f;
            const float primary = sinf(time * source.flickerFrequency * XM_2PI + phase);
            const float secondary = sinf(time * source.flickerFrequency * 1.713f * XM_2PI + phase * 2.37f);
            factor += source.flickerAmplitude * (primary * 0.65f + secondary * 0.35f);
            factor = (std::max)(0.1f, factor);
        }
        lights.lights[i].color = {
            source.color[0] * factor, source.color[1] * factor, source.color[2] * factor
        };
    }
}

// --- Render ------------------------------------------------------------------

void SceneRuntime::ResetTemporalHistory()
{
    taa.ResetHistory();
    fsr.ResetHistory();
    gtao.ResetHistory();
    rtao.ResetHistory();
    rayReflections.ResetHistory();
    m_havePrevViewProj = false;
    m_resetGeneration = true;
}

void SceneRuntime::SetDeterministic(bool enabled)
{
    m_deterministic = enabled;
    toneMap.waitForReadback = enabled;
}

void SceneRuntime::RestartFrameSequence()
{
    pathTracer.Restart();
    ResetTemporalHistory();
    globalIllumination.Reset();
    shadowMap.Reset();
    farSunShadow.Reset();
    occlusionCuller.Reset();
    taa.ResetJitter();
    fsr.ResetJitter();
    toneMap.ResetAutoExposure();
    toneMap.ResetFrameIndex();
    volFog.ResetNoise();
    m_frameDelta = k_initialFrameDelta;
    m_cutoutFrameIndex = 0;
    m_flickerStart = m_lastTotalTime; // which holds the time of every scene before this one
    UpdatePointLightFlicker(0.0f);    // this frame's lights are already set
    pipeline.SetTime(0.0f);
}

void SceneRuntime::Render(uint32_t width, uint32_t height)
{
    Rhi::CommandList& commands = m_renderer->GetRhi().Commands();
    PrepareRenderTargets(width, height);
    m_planarReflectionReady = false;
    m_raySceneBuilt = false;
    m_prevPreExposure = m_preExposure;
    m_preExposure = toneMap.BeginFrame();

    XMMATRIX view = camera->GetViewMatrix();
    XMMATRIX proj = camera->GetProjectionMatrix(static_cast<float>(width) / static_cast<float>(height));
    m_cachedProjNoJitter = proj;
    // Sub-pixel jitter for temporal AA: offset clip-space XY after projection.
    m_viewProjNoJitter = view * proj;
    XMMATRIX viewRot = view;
    viewRot.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
    m_skyViewProjNoJitter = viewRot * proj;
    if (!m_havePrevViewProj)
    {
        m_prevViewProjNoJitter = m_viewProjNoJitter;
        m_prevSkyViewProjNoJitter = m_skyViewProjNoJitter;
        m_havePrevViewProj = true;
    }
    ApplyTemporalJitter(proj);
    m_cachedProj = proj;
    m_cachedView = view;

    // Actor point lights follow their parts; they fill the slots the level's
    // lights leave free.
    m_actorLights.clear();
    for (const auto& actor : actors)
    {
        if (!actor.entity || !actor.entity->active)
            continue;
        for (const auto& part : actor.parts)
        {
            if (part.def.type != ActorComponentType::PointLight || !part.transform->GetOwner()->active)
                continue;
            LightEnvironment::PointLight light = part.light;
            XMStoreFloat3(&light.position, part.transform->GetWorldMatrix().r[3]);
            m_actorLights.push_back(light);
        }
    }

    UpdateEnvironmentLighting(/*forceRebuild=*/false, /*markProbesDirty=*/false);
    // Everything below renders pre-exposed; stored radiance (IBL maps, the procedural
    // panorama, probes) is decoded by its own storage scale.
    pipeline.SetRadianceScales(m_preExposure, 1.0f / environmentLighting.GetStorageScale());
    skybox.panoramaScale = m_preExposure / m_skyStorageScale;
    skybox.selfLitScale  = ToneMap::SelfLitScale(m_preExposure, 0.0f);
    skybox.preExposure   = m_preExposure;
    UpdateSkyDiscs();
    environmentLighting.PollAverageIrradiance(m_renderer->GetRhi(), m_deterministic);
    if (!m_reflectionProbeDescs.empty() && m_probePreExposure > 0.0f &&
        std::fabs(std::log2(m_preExposure / m_probePreExposure)) > 5.0f)
        m_probesDirty = true; // stored at a pre-exposure too far from this frame's

    UpdateVehicleCockpits();
    if (m_extension)
        m_extension->OnBeforeRender();
    // Decals first: every lit pass of the frame (probes, planar, mirrors, main) shades them.
    PrepareDecals(camera->eye);

    if (m_probesDirty)
    {
        Rhi::GpuScope scope(commands, "probes");
        CaptureReflectionProbes();
    }
    m_shadowDrawCalls = 0; // main-view shadow passes only, not probe captures

    // Staggered cutout coverage: dither the alpha-test threshold only while a
    // temporal resolve (TAA or FSR) accumulates the noise into stable coverage.
    const bool temporalResolve = taa.enabled ||
        (fsrEnabled && !camera->orthographic && fsr.IsInitialized());
    pipeline.SetCutoutDither(m_cutoutFrameIndex++, temporalResolve ? 0.2f : 0.0f);

    const bool litView = pipeline.viewShading == ForwardPipeline::ViewShading::Lit;
    if (litView)
    {
        Rhi::GpuScope scope(commands, "shadows");
        const bool needSun   = lights.sunEnabled || debugShadow;
        SpotLight activeSpots[SpotLight::k_maxSpotLights];
        const int activeSpotCount = GatherActiveSpotLights(activeSpots, SpotLight::k_maxSpotLights);
        const bool needLocal = LocalShadowAtlas::HasAnyCaster(lights, lightCastsShadow, activeSpots, activeSpotCount);
        if (!needLocal)
            localShadowAtlas.ResetFrameState();
        if (needSun || needLocal)
        {
            GatherShadowCasters();
            if (needSun)
                RenderShadowMaps(m_cachedView, m_cachedProjNoJitter, camera->nearZ, camera->farZ);
            if (needLocal)
            {
                // Skip main-camera culling when planar reflections or active vehicle mirrors
                // are present so off-screen light faces/spots still cast shadows in reflections.
                bool hasSecondaryView = UsesRayReflections() || UsesGlobalIllumination() || (m_planarObjectIndex >= 0 && m_planarReflectionRT.IsValid()) ||
                                        rayView == RayView::Reference; // its rays go everywhere
                if (!hasSecondaryView)
                {
                    for (const auto& vehicle : vehicles)
                        hasSecondaryView |= vehicle->insideView && !vehicle->mirrors.empty();
                }
                Frustum camFrustum;
                if (!hasSecondaryView)
                    camFrustum.ExtractFromVP(m_cachedView * m_cachedProjNoJitter);
                RenderLocalShadowMaps(hasSecondaryView ? nullptr : &camFrustum, camera->eye);
            }
        }
    }
    else
    {
        localShadowAtlas.ResetFrameState();
    }

    {
        // Probes are recaptured only every 5 deg of sun movement, but through
        // twilight the sky dims ~10x over that span; until the next capture, scale
        // them by how much the global sky has changed since theirs. They hold
        // radiance pre-exposed at capture time.
        const float skyNow = environmentLighting.GetAverageIrradianceLuminance();
        float skyRatio = 1.0f;
        if (m_probeSkyLuminance > 0.0f)
            skyRatio = (skyNow > 0.0f)
                ? std::clamp(skyNow / m_probeSkyLuminance, 1.0f / 64.0f, 64.0f)
                : 0.0f;
        m_probeRadianceScale = skyRatio / m_probePreExposure;
    }
    m_planarDrawCalls = 0;
    UpdateGlobalIllumination();
    if (litView && !UsesRayReflections())
    {
        Rhi::GpuScope scope(commands, "planar");
        RenderPlanarReflection();
    }
    {
        Rhi::GpuScope scope(commands, "mirrors");
        RenderMirrorViews();
    }
    Rhi::GpuScope scope(commands, "forward");
    RenderForwardPass();
    if (rayView != RayView::Off && RayTracingSupported())
        DrawRayView();
    if (pipeline.viewShading != ForwardPipeline::ViewShading::Wireframe) RenderParticles();
}

template <typename Fn>
void SceneRuntime::ForEachMeshInstance(Fn&& fn) const
{
    ForEachLoadedMeshInstance(fn);
    ForEachActorMeshInstance(fn);
    ForEachVehicleMeshInstance(fn);
}

template <typename Fn>
void SceneRuntime::ForEachLoadedMeshInstance(Fn& fn) const
{
    for (const auto& loaded : loadedMeshes)
    {
        if (!loaded.visible || !loaded.def.visible || !loaded.mesh || !loaded.transform)
            continue;
        const XMMATRIX model = loaded.transform->GetWorldMatrix();
        MeshInstance instance;
        instance.mesh             = loaded.mesh.get();
        instance.model            = model;
        instance.prevModel        = loaded.prevWorldValid
            ? XMLoadFloat4x4(&loaded.prevWorld) : model;
        instance.materials        = &loaded.materials;
        instance.shadowSubMeshes  = &loaded.shadowSubMeshes;
        instance.castsShadows     = loaded.def.castShadows;
        instance.isStatic         = true;
        instance.isLevel          = true;
        fn(instance);
    }
}

template <typename Fn>
void SceneRuntime::ForEachActorMeshInstance(Fn& fn) const
{
    for (const auto& actor : actors)
    {
        if (!actor.entity || !actor.entity->active)
            continue;
        for (const auto& part : actor.parts)
        {
            if (!part.mesh || !part.transform->GetOwner()->active ||
                (part.def.IsShape() && !part.def.visible))
                continue;
            const XMMATRIX model = part.transform->GetWorldMatrix();
            XMFLOAT4X4 modelF = {};
            XMStoreFloat4x4(&modelF, model);
            const bool stationary = part.prevWorldValid &&
                std::memcmp(&modelF, &part.prevWorld, sizeof(XMFLOAT4X4)) == 0;
            MeshInstance instance;
            instance.mesh             = part.mesh.get();
            instance.model            = model;
            instance.prevModel        = part.prevWorldValid ? XMLoadFloat4x4(&part.prevWorld) : model;
            instance.materials        = &part.materials;
            instance.shadowSubMeshes  = &part.shadowSubMeshes;
            instance.castsShadows     = part.def.castShadows;
            instance.isStatic         = stationary;
            instance.receivesDecals   = stationary;
            fn(instance);
        }
    }
}

template <typename Fn>
void SceneRuntime::ForEachVehicleMeshInstance(Fn& fn) const
{
    for (const auto& vehicle : vehicles)
    {
        if (vehicle->id == m_hiddenVehicle)
            continue;
        const XMMATRIX chassis = vehicle->transform->GetWorldMatrix();
        // Wheels follow the chassis; reusing the previous chassis keeps their
        // motion vectors consistent with the body they are attached to.
        const XMMATRIX prevChassis = vehicle->prevChassisValid
            ? XMLoadFloat4x4(&vehicle->prevChassisWorld) : chassis;
        auto submit = [&fn, validPrev = vehicle->prevChassisValid](const VehiclePart& part, FXMMATRIX model, CXMMATRIX prevModel,
                                                                   bool castsShadows = true) {
            if (!part.mesh)
                return;
            XMFLOAT4X4 mF = {}, pF = {};
            XMStoreFloat4x4(&mF, model);
            XMStoreFloat4x4(&pF, prevModel);
            MeshInstance instance;
            instance.mesh            = part.mesh.get();
            instance.model           = model;
            instance.prevModel       = prevModel;
            instance.materials       = &part.materials;
            instance.shadowSubMeshes = &part.shadowSubMeshes;
            instance.castsShadows    = castsShadows;
            instance.isStatic        = validPrev && std::memcmp(&mF, &pF, sizeof(XMFLOAT4X4)) == 0;
            instance.receivesDecals  = false;
            fn(instance);
        };
        submit(vehicle->body, chassis, prevChassis);
        submit(vehicle->driverFigure, chassis, prevChassis);
        if (vehicle->insideView || vehicle->cockpitAlways)
            submit(vehicle->cockpit, chassis, prevChassis);
        if (!vehicle->insideView)
            submit(vehicle->cockpitOutside, chassis, prevChassis);
        for (const VehicleInstance::Lamp& lamp : vehicle->lamps)
            if (lamp.lit)
                submit(lamp.part, chassis, prevChassis, /*castsShadows=*/false);
        if (vehicle->steeringWheel.mesh)
        {
            const XMMATRIX swLocal = vehicle->vehicle->GetSteeringWheelLocalMatrix();
            const XMMATRIX prevSwLocal = vehicle->prevWheelsValid
                ? XMLoadFloat4x4(&vehicle->prevSteeringWheelLocal) : swLocal;
            submit(vehicle->steeringWheel, swLocal * chassis, prevSwLocal * prevChassis);
        }
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        {
            const XMMATRIX wheelLocal = vehicle->vehicle->GetWheelLocalMatrix(w);
            const XMMATRIX spindleLocal = vehicle->vehicle->GetSpindleLocalMatrix(w);
            const XMMATRIX prevWheelLocal = vehicle->prevWheelsValid
                ? XMLoadFloat4x4(&vehicle->prevWheelLocal[w]) : wheelLocal;
            const XMMATRIX prevSpindleLocal = vehicle->prevWheelsValid
                ? XMLoadFloat4x4(&vehicle->prevSpindleLocal[w]) : spindleLocal;
            submit(vehicle->wheels[w], wheelLocal * chassis, prevWheelLocal * prevChassis);
            submit(vehicle->spindles[w], spindleLocal * chassis, prevSpindleLocal * prevChassis);
        }
    }
}

// Collects all shadow-casting meshes and spheres once with precomputed world-space AABBs
// so multi-cascade and multi-face shadow passes share one scene walk and one AABB transform.
void SceneRuntime::GatherShadowCasters()
{
    m_shadowCasters.Clear();
    ForEachMeshInstance([&](const MeshInstance& instance) {
        if (!instance.castsShadows || !instance.shadowSubMeshes)
            return;
        m_shadowCasters.AddMesh(*instance.mesh, instance.model, *instance.shadowSubMeshes,
                                instance.isStatic, instance.isLevel);
    });
    for (const PhysicsBall& ball : balls)
        m_shadowCasters.AddSphere(ball.transform->position, ball.radius, /*isStatic=*/false);
    // Analytic spheres cast too; planes are horizontal receivers and skipped.
    for (const auto& object : sceneObjects)
        if (object.visible &&
            object.def.type == SceneDescriptor::SceneObject::Type::Sphere)
            m_shadowCasters.AddSphere(
                { object.def.position[0], object.def.position[1], object.def.position[2] },
                object.def.radius, /*isStatic=*/true);
}

void SceneRuntime::UpdateFarSunShadow()
{
    const auto& settings = currentDesc.farSunShadow;
    if (!settings.enabled)
    {
        if (farSunShadow.IsActive())
            farSunShadow.Reset();
        return;
    }
    XMFLOAT3 lightDir, lightColor;
    GetActiveDirectionalLight(lightDir, lightColor);
    m_shadowDrawCalls += farSunShadow.Update(m_shadowBatcher, m_shadowCasters, lightDir, camera->eye,
                                             settings.texelSize, settings.maxResolution);
}

// Cascaded sun shadows fitted to one view (the camera, or a probe cube face);
// the level shadow distance clamps the far plane.
void SceneRuntime::RenderShadowMaps(XMMATRIX view, XMMATRIX proj,
                                    float nearZ, float farZ)
{
    if (!lights.sunEnabled && !debugShadow)
        return;

    XMFLOAT3 lightDir, lightColor;
    GetActiveDirectionalLight(lightDir, lightColor);
    UpdateFarSunShadow();
    constexpr float k_defaultShadowDistance = 400.0f;
    // The far maps take over past this range, so the cascades stay sharp.
    constexpr float k_nearShadowDistance = 150.0f;
    const float automaticDistance = farSunShadow.IsActive() ? k_nearShadowDistance : k_defaultShadowDistance;
    const float shadowFar = m_shadowDistance > 0.0f
        ? (std::min)(farZ, m_shadowDistance) : (std::min)(farZ, automaticDistance);
    shadowMap.Update(lightDir, view, proj, nearZ, shadowFar);
    m_shadowDrawCalls += shadowMap.Render(m_renderer->GetRhi(), m_shadowBatcher, m_shadowCasters);
}

int SceneRuntime::GatherActiveSpotLights(SpotLight* outLights, int maxCount) const
{
    int count = 0;
    for (const auto& sl : spotLights)
    {
        if (sl.enabled && count < maxCount)
            outLights[count++] = sl;
    }
    for (const auto& instance : vehicles)
    {
        if (!instance->transform)
            continue;
        const XMMATRIX vehicleWorld = instance->transform->GetWorldMatrix();
        const auto gather = [&](const std::vector<VehicleLightDesc>& lights, float level) {
            if (level <= 0.0f)
                return;
            for (const VehicleLightDesc& hl : lights)
            {
                if (count >= maxCount)
                    return;
                SpotLight s;
                s.enabled    = true;
                XMStoreFloat3(&s.position, XMVector3TransformCoord(XMLoadFloat3(&hl.position), vehicleWorld));
                XMStoreFloat3(&s.direction, XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat3(&hl.direction), vehicleWorld)));
                s.color      = hl.color;
                s.intensity  = hl.intensity * level;
                s.range      = hl.range;
                s.innerAngle = hl.innerAngle;
                s.outerAngle = hl.outerAngle;
                s.shadowBias = hl.shadowBias;
                s.volumetricIntensity = hl.volumetricIntensity;
                outLights[count++] = s;
            }
        };
        gather(instance->headlights, instance->headlightsOn ? 1.0f : 0.0f);
        gather(instance->taillights, instance->BrakeLightLevel());
    }
    return count;
}

// Unified Reversed-Z local shadow atlas (spot + up to 8 point lights, static tile cached).
void SceneRuntime::RenderLocalShadowMaps(const Frustum* cameraFrustum,
                                         XMFLOAT3 cameraPos)
{
    SpotLight activeSpots[SpotLight::k_maxSpotLights];
    const int activeSpotCount = GatherActiveSpotLights(activeSpots, SpotLight::k_maxSpotLights);
    m_shadowDrawCalls += localShadowAtlas.Render(
        m_renderer->GetRhi(), m_shadowBatcher, m_shadowCasters, lights, lightCastsShadow,
        pointShadowBias, activeSpots, activeSpotCount, cameraFrustum, cameraPos);
}

// Everything the lit pass reads besides materials: lights, shadows, environment and probes.
// Call before the pass begins.
Rhi::Bindings SceneRuntime::LightingBindings(XMFLOAT3 eye, bool temporalResolve, bool withProbes)
{
    Rhi::Device& device = m_renderer->GetRhi();
    Rhi::Bindings bindings;
    shadowMap.Bind(device, bindings, temporalResolve);
    localShadowAtlas.Bind(device.Commands(), bindings);
    farSunShadow.Bind(bindings, 21);
    m_cabin.Bind(device, bindings);

    XMFLOAT3 activeDir, activeColor;
    GetActiveDirectionalLight(activeDir, activeColor);
    lights.Bind(device, bindings, eye, shadowMap.GetLightViewProj(),
                m_actorLights.data(), static_cast<int>(m_actorLights.size()),
                localShadowAtlas.GetPointShadowTiles(),
                &activeDir, &activeColor);
    SpotLight activeSpots[SpotLight::k_maxSpotLights];
    const int activeSpotCount = GatherActiveSpotLights(activeSpots, SpotLight::k_maxSpotLights);
    SpotLight::BindMany(device, bindings, activeSpots, localShadowAtlas.GetSpotShadowTiles(), activeSpotCount);

    const auto orBlack = [this](const Rhi::TexturePtr& map) {
        return map ? Rhi::TextureView(map) : m_assets->GetDefaultBlack()->View();
    };
    bindings.Texture(4, orBlack(environmentLighting.GetIrradiance()))
        .Texture(10, orBlack(environmentLighting.GetSpecular()))
        .Texture(11, orBlack(environmentLighting.GetBRDFLut()));
    m_reflectionProbes.Bind(device, bindings, withProbes, m_probeRadianceScale);
    if (withProbes && UsesGlobalIllumination()) // probes are captured before it exists
        globalIllumination.Bind(device, bindings);
    return bindings;
}

namespace {

// Pass on a target with depth, both cleared (colour to black).
Rhi::RenderPassDesc ClearedPass(Rhi::CommandList& commands, RenderTarget& target, Rhi::StoreOp storeDepth)
{
    target.To(commands, Rhi::State::RenderTarget);
    target.DepthTo(commands, Rhi::State::DepthWrite);
    Rhi::RenderPassDesc pass;
    pass.colors.Add({ target.GetTexture(), Rhi::LoadOp::Clear, { 0.0f, 0.0f, 0.0f, 1.0f } });
    pass.depth.view = target.GetDepthTexture();
    pass.depth.load = Rhi::LoadOp::Clear;
    pass.depth.store = storeDepth;
    return pass;
}

} // namespace

// One bounded planar reflection pass for authored horizontal reflectors.
void SceneRuntime::RenderPlanarReflection()
{
    if (m_planarObjectIndex < 0 || !m_planarReflectionRT.IsValid())
        return;

    XMFLOAT3 reflectedEye = camera->eye;
    XMFLOAT3 reflectedTarget = camera->target;
    XMFLOAT3 reflectedUp = camera->up;
    reflectedEye.y = 2.0f * m_planarReflectionY - reflectedEye.y;
    reflectedTarget.y = 2.0f * m_planarReflectionY - reflectedTarget.y;
    reflectedUp.y = -reflectedUp.y;
    XMMATRIX reflectedView = XMMatrixLookAtLH(
        XMLoadFloat3(&reflectedEye), XMLoadFloat3(&reflectedTarget), XMLoadFloat3(&reflectedUp));
    m_planarReflectionViewProj = reflectedView * m_cachedProj;

    Rhi::Device& device = m_renderer->GetRhi();
    Rhi::CommandList& commands = device.Commands();
    const Rhi::Bindings lighting = LightingBindings(reflectedEye, false, true);
    commands.BeginRenderPass(ClearedPass(commands, m_planarReflectionRT, Rhi::StoreOp::Discard));
    skybox.Draw(device, reflectedView, m_cachedProj);
    pipeline.Begin(device, reflectedView, m_cachedProj, lighting, /*motion=*/false, &m_planarReflectionY);

    DrawBalls();
    for (size_t objectIndex = 0; objectIndex < sceneObjects.size(); ++objectIndex)
    {
        if (static_cast<int>(objectIndex) == m_planarObjectIndex) continue;
        const auto& object = sceneObjects[objectIndex];
        if (!object.visible) continue;
        XMFLOAT3 pos = { object.def.position[0], object.def.position[1], object.def.position[2] };
        XMFLOAT3 tint = { object.def.tint[0], object.def.tint[1], object.def.tint[2] };
        XMFLOAT3 emissive = { object.def.emissiveColor[0], object.def.emissiveColor[1], object.def.emissiveColor[2] };
        const XMMATRIX objectModel = SceneObjectModel(object.def);
        const XMMATRIX objectPrev = object.prevWorldValid
            ? XMLoadFloat4x4(&object.prevWorld) : objectModel;
        if (object.def.type == SceneDescriptor::SceneObject::Type::Sphere)
            pipeline.DrawPBRSphere(pos, object.def.radius, object.mat,
                                   object.def.metallicScale, object.def.roughnessScale,
                                   tint, object.def.emissiveIntensity, emissive,
                                   &objectPrev);
        else
            pipeline.DrawPBRPlane(pos, object.def.halfSizeX, object.def.halfSizeZ,
                                  object.mat, object.def.metallicScale,
                                  object.def.roughnessScale, tint,
                                  object.def.emissiveIntensity, emissive,
                                  &objectPrev);
    }
    SubmitMeshInstances(); // last: it holds the blended surfaces
    m_planarDrawCalls = pipeline.GetLastDrawCalls(); // before the forward pass's Begin resets it
    commands.EndRenderPass();
    m_planarReflectionRT.GenerateMips(commands);
    m_planarReflectionReady = true;
}

void SceneRuntime::RenderMirrorViews()
{
    const bool lit = pipeline.viewShading == ForwardPipeline::ViewShading::Lit;
    Frustum frustum;
    frustum.ExtractFromVP(m_cachedView * m_cachedProj);
    Rhi::Device& device = m_renderer->GetRhi();
    Rhi::CommandList& commands = device.Commands();

    for (auto& vehicle : vehicles)
    {
        const XMMATRIX vehicleWorld = vehicle->transform->GetWorldMatrix();
        for (VehicleMirror& mirror : vehicle->mirrors)
        {
            // Only the driver's own mirrors: every image is a scene render, and from
            // outside the body's own glass is in the picture.
            mirror.visible = false;
            if (!lit || !vehicle->insideView || !mirror.image.IsValid())
                continue;
            mirror.frame = MakeMirrorFrame(mirror.desc.position, mirror.desc.normal, mirror.desc.aim, mirror.desc.size,
                                           vehicleWorld);

            const float radius = 0.5f * std::hypot(mirror.frame.width, mirror.frame.height);
            if (!frustum.TestAABB(AABB::FromCenterExtents(mirror.frame.center, { radius, radius, radius })))
                continue;

            if (!MakeMirrorView(mirror.frame, camera->eye, camera->farZ, mirror.view))
                continue;
            const Rhi::Bindings lighting = LightingBindings(mirror.view.eye, false, true);
            commands.BeginRenderPass(ClearedPass(commands, mirror.image, Rhi::StoreOp::Discard));
            m_hiddenVehicle = mirror.desc.hideCar ? vehicle->id : 0;
            RenderSceneToTarget(mirror.view.view, mirror.view.proj, lighting, false);
            m_hiddenVehicle = 0;
            commands.EndRenderPass();
            mirror.image.GenerateMips(commands);
            mirror.visible = true;
        }
    }
}

void SceneRuntime::DrawMirrors(XMMATRIX view, XMMATRIX proj)
{
    const XMMATRIX viewProj = view * proj;
    for (const auto& vehicle : vehicles)
        for (const VehicleMirror& mirror : vehicle->mirrors)
            if (mirror.visible)
                m_mirrorRenderer.Draw(m_renderer->GetRhi(), viewProj, mirror.frame, mirror.view, mirror.image.GetTexture(),
                                      mirror.desc.reflectivity, mirror.desc.outline);
}

// Submits every visible mesh (level, actor and vehicle parts) to the forward
// queue and flushes it. Used by both the lit and the planar-reflection pass so
// the two cannot drift apart.
void SceneRuntime::SubmitMeshInstances()
{
    bool submitted = false;
    ForEachMeshInstance([&](const MeshInstance& instance) {
        pipeline.SubmitMesh(*instance.mesh, instance.model, *instance.materials,
                            false, &instance.prevModel, instance.receivesDecals);
        submitted = true;
    });
    if (submitted)
        pipeline.Flush();
}

namespace {

constexpr XMFLOAT3 k_ballColor = { 1.0f, 0.45f, 0.05f };

// Same model ForwardPipeline::DrawSphere builds, so motion vectors match.
XMMATRIX BallModel(const SceneRuntime::PhysicsBall& ball)
{
    const XMFLOAT3& p = ball.transform->position;
    return XMMatrixScaling(ball.radius, ball.radius, ball.radius) * XMMatrixTranslation(p.x, p.y, p.z);
}

} // namespace

// What RenderSceneToTarget draws, without culling.
void SceneRuntime::BuildRayScene()
{
    if (m_raySceneBuilt)
        return;
    m_raySceneBuilt = true;
    Rhi::Device& device = m_renderer->GetRhi();
    Rhi::GpuScope scope(device.Commands(), "ray_scene");
    m_rayScene.Clear();
    ForEachMeshInstance([&](const MeshInstance& instance) {
        m_rayScene.AddMesh(device, pipeline, *instance.mesh, instance.model, *instance.materials, instance.castsShadows,
                           instance.receivesDecals);
    });
    for (const PhysicsBall& ball : balls)
        m_rayScene.AddShape(device, pipeline.Sphere(), BallModel(ball), pipeline.ShapeMaterial({}, k_ballColor, 0.7f, 0.0f), 0);
    for (const auto& object : sceneObjects)
    {
        if (!object.visible)
            continue;
        const auto& def = object.def;
        const bool sphere = def.type == SceneDescriptor::SceneObject::Type::Sphere;
        const XMFLOAT3 extents = sphere ? XMFLOAT3{ def.radius, def.radius, def.radius } : XMFLOAT3{ def.halfSizeX, 0.0f, def.halfSizeZ };
        m_rayScene.AddShape(device, sphere ? pipeline.Sphere() : pipeline.Plane(), SceneObjectModel(def),
                            pipeline.ShapeMaterial(object.mat, { def.tint[0], def.tint[1], def.tint[2] }, def.roughnessScale,
                                                   def.metallicScale, def.emissiveIntensity,
                                                   { def.emissiveColor[0], def.emissiveColor[1], def.emissiveColor[2] }),
                            pipeline.DecalMaskFor(AABB::FromCenterExtents(
                                { def.position[0], def.position[1], def.position[2] }, extents)));
    }
    m_rayScene.Build(device);
}

void SceneRuntime::DrawRayView()
{
    Rhi::Device& device = m_renderer->GetRhi();
    BuildRayScene();
    Rhi::GpuScope scope(device.Commands(), "ray_view");
    if (rayView == RayView::Scene)
    {
        m_rayScene.DrawComparison(device, m_forwardHDR_RT, m_cachedView, m_cachedProj);
        return;
    }
    Rhi::Bindings bindings = pipeline.PassBindings(device, LightingBindings(camera->eye, false, true));
    m_rayScene.Bind(bindings);
    // What the image depends on besides the ray scene and the view.
    std::vector<float> state;
    const auto add = [&](std::initializer_list<float> values) { state.insert(state.end(), values); };
    const auto addVector = [&](const XMFLOAT3& v) { add({ v.x, v.y, v.z }); };
    XMFLOAT3 sunDirection, sunColor;
    GetActiveDirectionalLight(sunDirection, sunColor);
    addVector(sunDirection);
    addVector(sunColor);
    add({ environmentLighting.GetAverageIrradianceLuminance(), skybox.rotationDegrees, lights.iblIntensity, lights.diffuseIBLSaturation });
    // Emission follows the exposure (ToneMap::SelfLitScale); while that adapts, start over now and then.
    const float exposure = std::log2((std::max)(m_preExposure / ToneMap::SelfLitRefExposure(), 1.0f));
    if (std::fabs(exposure - m_referenceExposure) > 0.25f)
        m_referenceExposure = exposure;
    add({ m_referenceExposure });
    const auto addPoint = [&](const LightEnvironment::PointLight& light) {
        addVector(light.position);
        addVector(light.color);
        add({ light.radius, light.enabled ? 1.0f : 0.0f });
    };
    std::for_each(lights.lights, lights.lights + lights.numLights, addPoint);
    std::for_each(m_actorLights.begin(), m_actorLights.end(), addPoint);
    SpotLight spots[SpotLight::k_maxSpotLights];
    const int spotCount = GatherActiveSpotLights(spots, SpotLight::k_maxSpotLights);
    for (int i = 0; i < spotCount; ++i)
    {
        addVector(spots[i].position);
        addVector(spots[i].direction);
        addVector(spots[i].color);
        add({ spots[i].intensity, spots[i].range, spots[i].innerAngle, spots[i].outerAngle });
    }
    // Which lights cast shadows.
    for (int i = 0; i < 48; ++i)
        add({ localShadowAtlas.GetPointShadowTiles()[i] < 0 ? 0.0f : 1.0f });
    for (int i = 0; i < spotCount; ++i)
        add({ localShadowAtlas.GetSpotShadowTiles()[i] < 0 ? 0.0f : 1.0f });
    const uint64_t hash = (m_rayScene.Hash() * 31 + decalRenderer.Hash()) * 31 + HashBytes(state.data(), state.size() * sizeof(float));
    pathTracer.Render(device, m_forwardHDR_RT, bindings, m_cachedView, m_cachedProjNoJitter, hash);
}

// Stores this frame's transforms for next frame's motion vectors. Called once
// per frame by the lit pass, after the forward queue has been submitted.
void SceneRuntime::RecordPrevTransforms()
{
    for (auto& loaded : loadedMeshes)
    {
        if (!loaded.mesh || !loaded.transform)
            continue;
        XMStoreFloat4x4(&loaded.prevWorld, loaded.transform->GetWorldMatrix());
        loaded.prevWorldValid = true;
    }
    for (auto& vehicle : vehicles)
    {
        XMStoreFloat4x4(&vehicle->prevChassisWorld, vehicle->transform->GetWorldMatrix());
        vehicle->prevChassisValid = true;
        XMStoreFloat4x4(&vehicle->prevSteeringWheelLocal, vehicle->vehicle->GetSteeringWheelLocalMatrix());
        for (int w = 0; w < VehicleDesc::WheelCount; ++w)
        {
            XMStoreFloat4x4(&vehicle->prevWheelLocal[w], vehicle->vehicle->GetWheelLocalMatrix(w));
            XMStoreFloat4x4(&vehicle->prevSpindleLocal[w], vehicle->vehicle->GetSpindleLocalMatrix(w));
        }
        vehicle->prevWheelsValid = true;
    }
    for (auto& ball : balls)
    {
        XMStoreFloat4x4(&ball.prevWorld, BallModel(ball));
        ball.prevWorldValid = true;
    }
    for (auto& actor : actors)
        for (auto& part : actor.parts)
        {
            if (!part.mesh)
                continue;
            XMStoreFloat4x4(&part.prevWorld, part.transform->GetWorldMatrix());
            part.prevWorldValid = true;
        }
}

BodyHandle SceneRuntime::SpawnBall(const XMFLOAT3& position, float radius, const XMFLOAT3& velocity)
{
    Entity* entity = world.GetScene().CreateEntity("Ball");
    PhysicsBall ball;
    ball.entity    = entity->GetID();
    ball.transform = entity->AddComponent<TransformComponent>();
    ball.body      = entity->AddComponent<RigidBodyComponent>();
    ball.radius    = radius;
    ball.transform->position = position;
    ball.transform->scale    = { radius, radius, radius };
    ball.body->velocity      = velocity;
    ball.body->useGravity    = gravityEnabled;
    ball.handle = physicsWorld.AddSphere(ball.transform, ball.body, radius);
    if (ball.handle == k_invalidBody)
    {
        world.GetScene().DestroyEntity(ball.entity);
        return k_invalidBody;
    }
    balls.push_back(ball);
    return ball.handle;
}

void SceneRuntime::RemoveBalls()
{
    for (const PhysicsBall& ball : balls)
    {
        physicsWorld.RemoveBody(ball.handle);
        world.GetScene().DestroyEntity(ball.entity);
    }
    balls.clear();
}

void SceneRuntime::DrawBalls()
{
    for (const PhysicsBall& ball : balls)
    {
        const XMMATRIX prev = ball.prevWorldValid ? XMLoadFloat4x4(&ball.prevWorld) : BallModel(ball);
        pipeline.DrawSphere(ball.transform->position, ball.radius, k_ballColor, &prev);
    }
}

void SceneRuntime::RenderForwardPass()
{
    using Rhi::LoadOp;
    using Rhi::State;
    Rhi::Device& device = m_renderer->GetRhi();
    Rhi::CommandList& commands = device.Commands();
    const bool temporalResolve = taa.enabled ||
        (fsrEnabled && !camera->orthographic && fsr.IsInitialized());
    const Rhi::Bindings lighting = LightingBindings(camera->eye, temporalResolve, true);

    // Unlit and wireframe views have nothing to occlude.
    const bool prepass = pipeline.viewShading == ForwardPipeline::ViewShading::Lit;
    Rhi::RenderPassDesc pass = ClearedPass(commands, m_forwardHDR_RT, Rhi::StoreOp::Store);
    m_normalRT.To(commands, State::RenderTarget);
    m_velocityRT.To(commands, State::RenderTarget);
    pass.colors.Add({ m_normalRT.GetTexture(), LoadOp::Clear, { 0.5f, 0.5f, 0.5f, 1.0f } });
    pass.colors.Add({ m_velocityRT.GetTexture(), LoadOp::Clear, { 0.0f, 0.0f, 0.0f, 0.0f } });
    pipeline.SetRayReflectionLimit(UsesRayReflections() ? rayReflections.maxRoughness : 0.0f);
    if (prepass)
    {
        {
            Rhi::GpuScope scope(commands, "prepass");
            commands.BeginRenderPass(pass);
            RenderSceneToTarget(m_cachedView, m_cachedProj, lighting, true, ForwardPipeline::Stage::Prepass);
            commands.EndRenderPass();
        }
        ComputeScreenOcclusion();
        ComputeRayReflections();

        m_forwardHDR_RT.To(commands, State::RenderTarget);
        m_forwardHDR_RT.DepthTo(commands, State::DepthWrite);
        m_normalRT.To(commands, State::RenderTarget);
        m_velocityRT.To(commands, State::RenderTarget);
        pass = {};
        for (RenderTarget* target : { &m_forwardHDR_RT, &m_normalRT, &m_velocityRT })
            pass.colors.Add({ target->GetTexture() });
        pass.depth.view = m_forwardHDR_RT.GetDepthTexture();
    }
    Rhi::GpuScope scope(commands, "lit");
    commands.BeginRenderPass(pass);
    RenderSceneToTarget(m_cachedView, m_cachedProj, lighting, true,
                        prepass ? ForwardPipeline::Stage::Lit : ForwardPipeline::Stage::Full);
    if (drawDebugHelpers) RenderDebugShapes();
    // Shown in play too: it is how driving is watched against the plan.
    if (showTrack && track) RenderTrackOverlay();
    if (m_extension)
        m_extension->OnDrawOverlay(pipeline);
    commands.EndRenderPass();
    pipeline.SetRayReflectionLimit(0.0f); // other views have no rays
}

bool SceneRuntime::UsesOcclusionCulling() const
{
    // It reads depth back from earlier frames, which repeatable captures must not depend on.
    return occlusionCuller.enabled && !camera->orthographic && !m_deterministic;
}

bool SceneRuntime::UsesGlobalIllumination() const
{
    return rayTracing.enabled && rayTracing.globalIllumination && globalIllumination.IsSupported() &&
           pipeline.viewShading == ForwardPipeline::ViewShading::Lit;
}

void SceneRuntime::UpdateGlobalIllumination()
{
    if (!UsesGlobalIllumination())
    {
        globalIllumination.Reset(); // what it knows goes stale
        return;
    }
    // The probes follow gradual changes by blending; after a jump, what they hold would glow or stay dark for seconds.
    XMFLOAT3 sunDirection, sunColor;
    GetActiveDirectionalLight(sunDirection, sunColor);
    const float daylight = 0.2126f * sunColor.x + 0.7152f * sunColor.y + 0.0722f * sunColor.z +
                           environmentLighting.GetAverageIrradianceLuminance() * lights.iblIntensity;
    const float turned = XMVectorGetX(XMVector3Dot(XMVector3Normalize(XMLoadFloat3(&sunDirection)),
                                                   XMVector3Normalize(XMLoadFloat3(&m_giSunDirection))));
    if (turned < 0.9962f || daylight > 2.0f * m_giDaylight || daylight < 0.5f * m_giDaylight) // 5 degrees
        globalIllumination.Reset();
    m_giSunDirection = sunDirection;
    m_giDaylight = daylight;

    Rhi::Device& device = m_renderer->GetRhi();
    BuildRayScene();
    Rhi::GpuScope scope(device.Commands(), "gi");
    globalIllumination.Update(device, m_rayScene, pipeline.PassBindings(device, LightingBindings(camera->eye, false, true)),
                              camera->eye, m_preExposure);
}

bool SceneRuntime::UsesRayReflections() const
{
    return rayTracing.enabled && rayTracing.reflections && rayReflections.IsSupported() && !camera->orthographic &&
           pipeline.viewShading == ForwardPipeline::ViewShading::Lit;
}

PrepassRays::Frame SceneRuntime::RayFrame()
{
    return { m_forwardHDR_RT, m_normalRT, m_velocityRT, m_rayScene, m_cachedView, m_cachedProj, m_cachedProjNoJitter,
             m_cutoutFrameIndex, m_frameDelta };
}

void SceneRuntime::ComputeRayReflections()
{
    Rhi::TexturePtr traced;
    if (UsesRayReflections())
    {
        Rhi::Device& device = m_renderer->GetRhi();
        BuildRayScene();
        Rhi::GpuScope scope(device.Commands(), "reflections");
        traced = rayReflections.Compute(device, RayFrame(), pipeline.PassBindings(device, LightingBindings(camera->eye, false, true)),
                                        m_preExposure);
    }
    if (!traced)
    {
        pipeline.SetRayReflectionLimit(0.0f);
        rayReflections.Release();
    }
    pipeline.SetRayReflections(traced, rayReflections.ViewZ(), rayReflections.Exposure());
}

void SceneRuntime::ComputeScreenOcclusion()
{
    Rhi::Device& device = m_renderer->GetRhi();
    Rhi::CommandList& commands = device.Commands();
    Rhi::TexturePtr ambient, contact;
    // Both reconstruct perspective rays, so orthographic utility views go without.
    if (contactShadows.enabled && contactShadows.strength > 0.001f && lights.sunEnabled && !camera->orthographic)
    {
        Rhi::GpuScope scope(commands, "contact_shadows");
        XMFLOAT3 activeDir, activeColor;
        GetActiveDirectionalLight(activeDir, activeColor);
        contact = contactShadows.Compute(device, m_forwardHDR_RT, m_normalRT, m_cachedView, m_cachedProj, activeDir,
                                         m_cutoutFrameIndex);
    }
    const bool ambientOcclusion = aoEnabled && !camera->orthographic;
    const bool traced = ambientOcclusion && rayTracing.enabled && rayTracing.ambientOcclusion && rtao.IsSupported();
    if (!traced)
        rtao.Release();
    if (ambientOcclusion)
    {
        if (traced)
        {
            BuildRayScene();
            Rhi::GpuScope scope(commands, "ao");
            ambient = rtao.Compute(device, RayFrame());
        }
        if (!ambient)
        {
            Rhi::GpuScope scope(commands, "ao");
            ambient = aoTechnique == AOTechnique::SSAO
                ? ssao.Compute(device, m_forwardHDR_RT, m_normalRT, m_cachedProj)
                : gtao.Compute(device, m_forwardHDR_RT, m_normalRT, m_velocityRT, m_cachedView, m_cachedProj, m_cutoutFrameIndex);
        }
    }
    pipeline.SetScreenOcclusion(ambient, contact);
}

void SceneRuntime::RenderSceneToTarget(XMMATRIX view, XMMATRIX proj, const Rhi::Bindings& lighting, bool mainView,
                                       ForwardPipeline::Stage stage)
{
    using Stage = ForwardPipeline::Stage;
    Rhi::Device& device = m_renderer->GetRhi();
    // The prepass draws the sky and mirrors for good: what covers them is shaded over them.
    if (stage != Stage::Lit && pipeline.viewShading != ForwardPipeline::ViewShading::Wireframe)
        skybox.Draw(device, view, proj,
                    mainView ? &m_skyViewProjNoJitter : nullptr,
                    mainView ? &m_prevSkyViewProjNoJitter : nullptr);
    if (mainView && stage != Stage::Lit)
        DrawMirrors(view, proj);

    pipeline.Begin(device, view, proj, lighting, /*motion=*/mainView, nullptr, stage);
    if (mainView)
    {
        pipeline.SetTemporalMatrices(m_prevViewProjNoJitter, m_viewProjNoJitter);
        if (UsesOcclusionCulling() && stage != Stage::Lit) // which draws what the prepass queued
        {
            occlusionCuller.BeginFrame(view, m_cachedProjNoJitter, camera->eye);
            pipeline.SetOcclusionCuller(&occlusionCuller);
        }
    }
    pipeline.SetGlobalMaterialParams(
        { matTint[0], matTint[1], matTint[2] }, roughnessScale, metallic,
        mainView && debugShadow ? 1.0f : 0.0f);
    DrawBalls();
    const bool lastStage = mainView && stage != Stage::Prepass;

    // JSON-driven scene objects — texture maps drive all PBR values (scalars = 1.0)
    for (size_t objectIndex = 0; objectIndex < sceneObjects.size(); ++objectIndex)
    {
        auto& lo = sceneObjects[objectIndex];
        using Type = SceneDescriptor::SceneObject::Type;
        XMFLOAT3 pos  = { lo.def.position[0], lo.def.position[1], lo.def.position[2] };
        XMFLOAT3 tint = { lo.def.tint[0],     lo.def.tint[1],     lo.def.tint[2] };
        XMFLOAT3 eCol = { lo.def.emissiveColor[0], lo.def.emissiveColor[1], lo.def.emissiveColor[2] };
        const XMMATRIX objectModel = SceneObjectModel(lo.def);
        const XMMATRIX objectPrev = lo.prevWorldValid
            ? XMLoadFloat4x4(&lo.prevWorld) : objectModel;
        if (lo.visible)
        {
            if (lo.def.type == Type::Sphere)
                pipeline.DrawPBRSphere(pos, lo.def.radius, lo.mat,
                                       lo.def.metallicScale, lo.def.roughnessScale,
                                       tint, lo.def.emissiveIntensity, eCol,
                                       &objectPrev);
            else
            {
                const ForwardPipeline::PlanarReflection reflection = {
                    m_planarReflectionRT.GetTexture(), m_planarReflectionViewProj,
                    m_planarReflectionY, m_planarReflectionStrength };
                const bool planar = mainView && m_planarReflectionReady &&
                    static_cast<int>(objectIndex) == m_planarObjectIndex;
                pipeline.DrawPBRPlane(pos, lo.def.halfSizeX, lo.def.halfSizeZ,
                                      lo.mat, lo.def.metallicScale, lo.def.roughnessScale,
                                      tint, lo.def.emissiveIntensity, eCol,
                                      &objectPrev, planar ? &reflection : nullptr);
            }
        }
        if (lastStage)
        {
            XMStoreFloat4x4(&lo.prevWorld, objectModel);
            lo.prevWorldValid = true;
        }
    }

    // After every opaque shape: these include the blended surfaces.
    if (stage == Stage::Lit)
        pipeline.DrawQueued();
    else
        SubmitMeshInstances();
    if (lastStage)
        RecordPrevTransforms();

    if (stage != Stage::Prepass && tireMarks.GetSegmentCount() > 0) // blended
    {
        tireMarks.Submit(pipeline);
        pipeline.Flush();
    }
    if (stage != Stage::Prepass && m_extension)
    {
        m_extension->OnDrawBlended(pipeline);
        pipeline.Flush();
    }
    if (stage != Stage::Prepass && m_lineAssistReady)
    {
        lineAssist.Submit(pipeline);
        pipeline.Flush();
    }
}

namespace {

XMFLOAT3 SunDirection(float elevDeg, float azimDeg)
{
    const float er = XMConvertToRadians(elevDeg);
    const float ar = XMConvertToRadians(azimDeg);
    return { cosf(er) * sinf(ar), sinf(er), cosf(er) * cosf(ar) };
}

float HorizonVisibility(float y)
{
    const float t = (std::clamp)(y / 0.01f, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

void SceneRuntime::GetActiveDirectionalLight(XMFLOAT3& outDir, XMFLOAT3& outColor) const
{
    const XMFLOAT3 sunDir = SunDirection(lights.elevDeg, lights.azimDeg);

    if (!lights.sunEnabled)
    {
        outDir = sunDir;
        outColor = { 0.0f, 0.0f, 0.0f };
        return;
    }

    if (skyMode == SceneDescriptor::SkyMode::Procedural)
    {
        if (sunDir.y >= 0.0f)
        {
            const XMFLOAT3 sunT = ProceduralSky::ComputeSunTransmittance(sunDir, skyTurbidity);
            // Transmittance already dims and reddens the low sun; this only cuts the
            // light as the disc (about 0.53 deg, y ~ 0.01) sets behind the horizon.
            const float scale = lights.lightIntensity * HorizonVisibility(sunDir.y);
            outDir = sunDir;
            outColor = { lights.lightColor[0] * sunT.x * scale,
                         lights.lightColor[1] * sunT.y * scale,
                         lights.lightColor[2] * sunT.z * scale };
        }
        else
        {
            // Sun is below the horizon: hand directional lighting and shadows over
            // to the full moon (4100 K, reddened by the same atmosphere as the sun;
            // the Purkinje shift adds the nocturnal blue).
            const XMFLOAT3 moonDir = ProceduralSky::ComputeMoonDirection(sunDir);
            const XMFLOAT3 moonT = ProceduralSky::ComputeSunTransmittance(moonDir, skyTurbidity);
            const float scale = ProceduralSky::k_moonIrradiance * HorizonVisibility(moonDir.y);
            outDir = moonDir;
            outColor = { 1.00f * moonT.x * scale, 0.96f * moonT.y * scale, 0.90f * moonT.z * scale };
        }
        return;
    }

    outDir = sunDir;
    outColor = { lights.lightColor[0] * lights.lightIntensity,
                 lights.lightColor[1] * lights.lightIntensity,
                 lights.lightColor[2] * lights.lightIntensity };
}

void SceneRuntime::UpdateSkyDiscs()
{
    // The sun disc is its illuminance boosted into a blown-out highlight (a true
    // 0.53 deg sun's radiance would bloom over the frame). The moon disc has its true
    // luminance (irradiance / solid angle) drawn larger; k_moonDiscTextureGain undoes
    // Moon.jpg's mean of ~0.4. Both pass through skybox.selfLitScale, so at night
    // they stay at a fixed on-screen brightness (maria visible) instead of following
    // the night's exposure.
    constexpr float k_sunDiscBoost       = 40.0f;
    constexpr float k_moonDiscTextureGain = 2.5f;
    // StarsMilkyWay.jpg radiance (about 1.5 cd/m2 at a texel of 1), physical like the
    // sky so both brighten together as the eye adapts and the stars fade into a
    // twilight sky. Brighter than the real ~2e-4 cd/m2 night sky so the Milky Way
    // still reads under the engine's always-full moon.
    constexpr float k_starRadiance       = 4e-5f;

    skybox.showDiscs = (skyMode == SceneDescriptor::SkyMode::Procedural) && lights.sunEnabled;
    if (!skybox.showDiscs)
        return;

    const XMFLOAT3 sunDir  = SunDirection(lights.elevDeg, lights.azimDeg);
    const XMFLOAT3 moonDir = ProceduralSky::ComputeMoonDirection(sunDir);

    const XMFLOAT3 sunT = ProceduralSky::ComputeSunTransmittance(sunDir, skyTurbidity);
    const float sunScale = lights.lightIntensity * HorizonVisibility(sunDir.y) * k_sunDiscBoost;
    skybox.sunDir   = sunDir;
    skybox.sunColor = { lights.lightColor[0] * sunT.x * sunScale,
                        lights.lightColor[1] * sunT.y * sunScale,
                        lights.lightColor[2] * sunT.z * sunScale };

    const XMFLOAT3 moonT = ProceduralSky::ComputeSunTransmittance(moonDir, skyTurbidity);
    const float moonScale = ProceduralSky::k_moonIrradiance / ProceduralSky::k_moonSolidAngle *
                            HorizonVisibility(moonDir.y) * k_moonDiscTextureGain;
    skybox.moonDir   = moonDir;
    skybox.moonColor = { 1.00f * moonT.x * moonScale, 0.96f * moonT.y * moonScale, 0.90f * moonT.z * moonScale };

    // Stars + Milky Way fade in smoothly after sunset; drawn in Skybox.hlsl from
    // Engine/Textures/Sky/StarsMilkyWay.jpg so stars stay crisp at screen resolution.
    const float starT = std::clamp((sunDir.y - 0.04f) / (-0.12f - 0.04f), 0.0f, 1.0f);
    const float starVis = starT * starT * (3.0f - 2.0f * starT);
    skybox.starScale    = k_starRadiance * starVis;
    skybox.skyTurbidity = skyTurbidity;
}

void SceneRuntime::UpdateEnvironmentLighting(bool forceRebuild,
                                             bool markProbesDirty)
{
    const bool isProcedural = (skyMode == SceneDescriptor::SkyMode::Procedural);
    const bool modeChanged  = (skyMode != m_builtSkyMode);
    const bool skyParamChanged =
        std::fabs(skybox.intensity - m_builtSkyIntensity) > 1e-4f ||
        (!isProcedural && std::fabs(skybox.rotationDegrees - m_builtSkyRotation) > 1e-3f);
    // A disabled sun takes the moon and the sky light with it.
    const float skySunPower = lights.sunEnabled ? lights.lightIntensity : 0.0f;
    const float skyMoonIrradiance = lights.sunEnabled ? ProceduralSky::k_moonIrradiance : 0.0f;
    // The procedural sky and its IBL maps are stored pre-exposed (precision at night);
    // rebuild when this frame's pre-exposure has drifted more than 3 stops from theirs.
    const bool storageDrifted = isProcedural &&
        std::fabs(std::log2(m_preExposure / m_skyStorageScale)) > 3.0f;
    const bool procTurbidityOrPowerChanged = isProcedural &&
        (std::fabs(skyTurbidity - m_builtSkyTurbidity) > 1e-3f ||
         std::fabs(skySunPower - m_builtSkySunPower) > 1e-3f);
    const bool procChanged = procTurbidityOrPowerChanged ||
        (isProcedural &&
         (std::fabs(lights.elevDeg - m_builtSkySunElev) >= 0.25f ||
          std::fabs(lights.azimDeg - m_builtSkySunAzim) >= 0.25f));

    if (!forceRebuild && !modeChanged && !skyParamChanged && !procChanged && !storageDrifted)
        return;

    Rhi::Device& device = m_renderer->GetRhi();
    skybox.useRotation = !isProcedural;

    if (isProcedural)
    {
        m_skyStorageScale = m_preExposure;
        proceduralSky.Render(device, SunDirection(lights.elevDeg, lights.azimDeg), skyTurbidity,
                             skySunPower * m_skyStorageScale, skyMoonIrradiance * m_skyStorageScale);
        skybox.SetPanorama(proceduralSky.GetPanorama());
        if (!environmentLighting.Build(device, proceduralSky.GetPanorama(),
                                       { skybox.intensity, 0.0f, m_skyStorageScale }))
            SE_LOG_WARN("Environment lighting generation failed for procedural sky");
    }
    else
    {
        m_skyStorageScale = 1.0f;
        skybox.SetPanorama(environmentTexture ? environmentTexture->SrgbView() : Rhi::TextureView());
        if (!environmentLighting.Build(device, iblTexture ? iblTexture->SrgbView() : Rhi::TextureView(),
                                       { skybox.intensity, skybox.rotationDegrees }))
            SE_LOG_WARN("Environment lighting generation failed; using neutral fallback");
    }
    if (forceRebuild)
        environmentLighting.PollAverageIrradiance(m_renderer->GetRhi(), /*wait=*/true);

    m_builtSkyMode      = skyMode;
    m_builtSkyIntensity = skybox.intensity;
    m_builtSkyRotation  = skybox.rotationDegrees;
    m_builtSkySunElev   = lights.elevDeg;
    m_builtSkySunAzim   = lights.azimDeg;
    m_builtSkyTurbidity = skyTurbidity;
    m_builtSkySunPower  = skySunPower;

    const bool probeSunMoved = isProcedural &&
        (std::fabs(lights.elevDeg - m_probeSunElev) >= 5.0f ||
         std::fabs(lights.azimDeg - m_probeSunAzim) >= 5.0f);

    if (markProbesDirty || modeChanged || skyParamChanged || probeSunMoved || procTurbidityOrPowerChanged)
    {
        m_probesDirty  = true;
        m_probeSunElev = lights.elevDeg;
        m_probeSunAzim = lights.azimDeg;
    }
}

// Renders every level reflection probe: six 90-degree faces per probe (the CSM is
// refitted per face; point and spot shadow maps are shared), then the cube is
// converted to equirect and GGX-prefiltered into the probe array. Captures sample
// only the global environment, never other probes.
void SceneRuntime::CaptureReflectionProbes()
{
    m_probesDirty = false;
    std::vector<ReflectionProbes::Probe> probes;
    probes.reserve(m_reflectionProbeDescs.size());
    for (const auto& desc : m_reflectionProbeDescs)
    {
        ReflectionProbes::Probe probe;
        probe.position      = { desc.position[0], desc.position[1], desc.position[2] };
        probe.extents       = { desc.extents[0], desc.extents[1], desc.extents[2] };
        probe.blendDistance = desc.blendDistance;
        probes.push_back(probe);
    }
    m_reflectionProbes.SetProbes(probes);
    const uint32_t count = m_reflectionProbes.GetCount();
    if (count == 0)
        return;

    // Captures are always lit and never dithered (no temporal resolve). The sun and
    // moon discs stay out: their light reaches surfaces analytically, and a boosted
    // disc in the probe would count it twice in the specular and irradiance.
    const ForwardPipeline::ViewShading savedShading = pipeline.viewShading;
    pipeline.viewShading = ForwardPipeline::ViewShading::Lit;
    pipeline.SetCutoutDither(0, 0.0f);
    const bool savedShowDiscs = skybox.showDiscs;
    skybox.showDiscs = false;
    GatherShadowCasters();
    if (lights.sunEnabled)
        UpdateFarSunShadow();
    {
        SpotLight activeSpots[SpotLight::k_maxSpotLights];
        const int activeSpotCount = GatherActiveSpotLights(activeSpots, SpotLight::k_maxSpotLights);
        if (LocalShadowAtlas::HasAnyCaster(lights, lightCastsShadow, activeSpots, activeSpotCount))
            RenderLocalShadowMaps(nullptr, camera->eye);
        else
            localShadowAtlas.ResetFrameState();
    }

    Rhi::Device& device = m_renderer->GetRhi();
    constexpr float nearZ = 0.1f;
    const float farZ = camera->farZ;
    const float probeShadowFar = (std::min)(farZ, m_shadowDistance > 0.0f ? m_shadowDistance : 150.0f);
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1.0f, nearZ, farZ);
    XMFLOAT3 activeDir, activeColor;
    GetActiveDirectionalLight(activeDir, activeColor);
    for (uint32_t p = 0; p < count; ++p)
    {
        const XMFLOAT3 eye = m_reflectionProbes.GetProbe(p).position;
        for (int face = 0; face < 6; ++face)
        {
            const XMMATRIX view = LocalShadowAtlas::FaceView(eye, face);
            if (lights.sunEnabled)
                shadowMap.RenderProbeShadow(device, m_shadowBatcher, m_shadowCasters,
                                            activeDir, view, proj, nearZ, probeShadowFar);
            const Rhi::Bindings lighting = LightingBindings(eye, false, /*withProbes=*/false);
            device.Commands().BeginRenderPass(m_reflectionProbes.FacePass(device.Commands(), static_cast<uint32_t>(face)));
            RenderSceneToTarget(view, proj, lighting, false);
            device.Commands().EndRenderPass();
        }
        m_reflectionProbes.ResolveProbe(device, p, environmentLighting);
    }
    shadowMap.EndProbeShadows();
    pipeline.viewShading = savedShading;
    skybox.showDiscs = savedShowDiscs;
    // The capture used this frame's environment; wait for its average so the
    // radiance scale starts at 1 even after a jump in time of day.
    environmentLighting.PollAverageIrradiance(m_renderer->GetRhi(), /*wait=*/true);
    m_probeSkyLuminance = environmentLighting.GetAverageIrradianceLuminance();
    m_probePreExposure  = m_preExposure;
    SE_LOG_INFO("Captured %u reflection probe(s)", count);
}

void SceneRuntime::RenderDebugShapes()
{
    if (showColliders)
    {
        pipeline.DrawWireBox(obbFloor.GetWorldMatrix(), { 1.0f, 0.85f, 0.1f });
        for (const PhysicsBall& ball : balls)
            pipeline.DrawWireSphere(ball.transform->position, ball.radius,
                                    { 0.0f, 1.0f, 0.2f });
        for (const LoadedActor& actor : actors)
            for (const ActorPart& part : actor.parts)
            {
                if (part.body == k_invalidBody)
                    continue;
                const XMMATRIX partWorld = part.transform->GetWorldMatrix();
                if (part.def.type == ActorComponentType::Box)
                {
                    const XMMATRIX half = XMMatrixScaling(part.def.size[0] * 0.5f,
                        part.def.size[1] * 0.5f, part.def.size[2] * 0.5f);
                    pipeline.DrawWireBox(half * partWorld, { 0.2f, 0.8f, 1.0f });
                }
                else if (part.def.type == ActorComponentType::Sphere)
                {
                    XMFLOAT3 center, scale;
                    XMVECTOR s, r, t;
                    XMMatrixDecompose(&s, &r, &t, partWorld);
                    XMStoreFloat3(&center, t);
                    XMStoreFloat3(&scale, XMVectorAbs(s));
                    pipeline.DrawWireSphere(center,
                        part.def.radius * (std::max)({ scale.x, scale.y, scale.z }),
                        { 0.2f, 0.8f, 1.0f });
                }
                else if (part.def.type == ActorComponentType::Mesh && part.mesh)
                    pipeline.DrawWireMesh(*part.mesh, partWorld, { 0.2f, 0.8f, 1.0f });
            }
        // Static level mesh colliders stay where they were added at load (an
        // editor move of the mesh does not move them), so draw that pose.
        for (const LoadedMesh& loaded : loadedMeshes)
            if (loaded.collider && loaded.mesh)
                pipeline.DrawWireMesh(*loaded.mesh, XMLoadFloat4x4(&loaded.colliderWorld),
                                      { 1.0f, 0.5f, 0.1f });

        XMFLOAT3 bottom = { cc.position.x, cc.position.y + cc.radius, cc.position.z };
        pipeline.DrawWireSphere(bottom, cc.radius, { 1.0f, 0.4f, 0.8f });
        {
            XMFLOAT3 col = cc.isGrounded ? XMFLOAT3{ 1.0f, 0.0f, 1.0f }
                                         : XMFLOAT3{ 0.25f, 0.0f, 0.25f };
            XMFLOAT3 tip = { bottom.x + cc.contactNormal.x,
                             bottom.y + cc.contactNormal.y,
                             bottom.z + cc.contactNormal.z };
            pipeline.DrawLine(bottom, tip, col);
        }
    }

    if (rayHitValid)
    {
        pipeline.DrawWireSphere(rayHit.point, 0.15f, { 1.0f, 1.0f, 1.0f });
        pipeline.DrawLine(rayHit.point,
            { rayHit.point.x + rayHit.normal.x,
              rayHit.point.y + rayHit.normal.y,
              rayHit.point.z + rayHit.normal.z },
            { 1.0f, 1.0f, 0.0f });
    }
}

void SceneRuntime::RenderTrackOverlay()
{
    constexpr float k_range = 400.0f; // m from the camera
    static constexpr float k_lift = 0.08f; // above the ground, against z-fighting
    const XMVECTOR eye = XMLoadFloat3(&camera->eye);
    const auto at = [&](const TrackStation& st, float lateral, float lift = k_lift) {
        XMFLOAT3 out;
        XMStoreFloat3(&out, XMVectorAdd(XMLoadFloat3(&st.position),
                                        XMVectorAdd(XMVectorScale(XMLoadFloat3(&st.right), lateral),
                                                    XMVectorScale(XMLoadFloat3(&st.up), lift))));
        return out;
    };
    const auto inRange = [&](const TrackStation& st) {
        return XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(XMLoadFloat3(&st.position), eye))) < k_range * k_range;
    };

    std::vector<XMFLOAT3> centre, legal, kerb, drivable, wall;
    const auto addPath = [&](const TrackPath& path, std::vector<XMFLOAT3>& centreLines, std::vector<XMFLOAT3>& legalLines) {
        const auto& st = path.Stations();
        const size_t count = st.size();
        const size_t segments = path.Closed() ? count : count - 1;
        const auto edge = [&](std::vector<XMFLOAT3>& out, const TrackStation& a, const TrackStation& b, float la, float lb) {
            out.push_back(at(a, la));
            out.push_back(at(b, lb));
        };
        for (size_t i = 0; i < segments; ++i)
        {
            const TrackStation& a = st[i];
            const TrackStation& b = st[(i + 1) % count];
            if (!inRange(a))
                continue;
            centreLines.push_back(at(a, 0.0f));
            centreLines.push_back(at(b, 0.0f));
            for (int side = 0; side < 2; ++side)
            {
                const float sign = side == 0 ? -1.0f : 1.0f;
                const TrackSide& sa = a.sides[side];
                const TrackSide& sb = b.sides[side];
                edge(legalLines, a, b, sign * sa.legal, sign * sb.legal);
                if (sa.kerb.Present() && sb.kerb.Present())
                    edge(kerb, a, b, sign * sa.kerb.outer, sign * sb.kerb.outer);
                // Drivable edges and walls sit on barrier faces: draw them just inside.
                constexpr float k_inset = 0.1f;
                edge(drivable, a, b, sign * (sa.drivable - k_inset), sign * (sb.drivable - k_inset));
                if (sa.wall < TrackSide::k_noWall && sb.wall < TrackSide::k_noWall)
                {
                    wall.push_back(at(a, sign * (sa.wall - k_inset), 0.5f));
                    wall.push_back(at(b, sign * (sb.wall - k_inset), 0.5f));
                }
            }
        }
    };
    addPath(track->Main(), centre, legal);
    std::vector<XMFLOAT3> pitCentre, pitLegal;
    if (const TrackPath* pit = track->PitLane())
        addPath(*pit, pitCentre, pitLegal);

    // Corners: a post at the apex and bars across the legal band at entry and
    // exit, coloured by type.
    std::array<std::vector<XMFLOAT3>, 4> corners;
    const TrackPath& main = track->Main();
    for (const TrackCorner& c : track->Corners())
    {
        std::vector<XMFLOAT3>& lines = corners[static_cast<int>(c.type)];
        const TrackStation apex = main.Sample(c.apex);
        if (!inRange(apex))
            continue;
        const float inside = c.direction > 0 ? apex.Side(TrackSideIndex::Right).legal
                                             : -apex.Side(TrackSideIndex::Left).legal;
        lines.push_back(at(apex, inside, 0.0f));
        lines.push_back(at(apex, inside, 4.0f));
        for (const float s : { c.start, c.end })
        {
            const TrackStation st = main.Sample(s);
            lines.push_back(at(st, -st.Side(TrackSideIndex::Left).legal));
            lines.push_back(at(st, st.Side(TrackSideIndex::Right).legal));
        }
    }
    std::vector<XMFLOAT3> start;
    {
        const TrackStation& st = main.Stations().front();
        if (inRange(st))
        {
            start.push_back(at(st, -st.Side(TrackSideIndex::Left).drivable, 0.15f));
            start.push_back(at(st, st.Side(TrackSideIndex::Right).drivable, 0.15f));
        }
    }

    pipeline.DrawLines(drivable, { 1.0f, 0.45f, 0.0f });
    pipeline.DrawLines(legal, { 0.1f, 1.0f, 0.2f });
    pipeline.DrawLines(kerb, { 1.0f, 0.1f, 0.1f });
    pipeline.DrawLines(wall, { 1.0f, 0.1f, 1.0f });
    pipeline.DrawLines(centre, { 0.9f, 0.9f, 0.9f });
    pipeline.DrawLines(pitCentre, { 0.2f, 0.5f, 1.0f });
    pipeline.DrawLines(pitLegal, { 0.2f, 0.5f, 1.0f });
    pipeline.DrawLines(start, { 0.0f, 1.0f, 1.0f });
    const XMFLOAT3 cornerColors[4] = { { 1.0f, 0.0f, 0.0f }, { 1.0f, 0.55f, 0.0f }, { 1.0f, 1.0f, 0.0f }, { 0.3f, 1.0f, 0.3f } };
    for (int type = 0; type < 4; ++type)
        pipeline.DrawLines(corners[type], cornerColors[type]);

    // Planned optimal lines, coloured by speed: red slow through yellow to blue fast.
    constexpr int k_speedBins = 6;
    constexpr float k_slow = 15.0f, k_fast = 75.0f; // m/s
    std::array<std::vector<XMFLOAT3>, k_speedBins> bins;
    for (const auto& [path, set] : GetAllRacingLines())
    {
        const RacingLine* line = set->Optimal();
        const auto& st = main.Stations();
        if (!line || line->lateral.size() != st.size())
            continue;
        for (size_t i = 0; i < st.size(); ++i)
        {
            if (!inRange(st[i]))
                continue;
            const size_t j = (i + 1) % st.size();
            const float t = std::clamp((line->speed[i] - k_slow) / (k_fast - k_slow), 0.0f, 0.999f);
            auto& bin = bins[static_cast<int>(t * k_speedBins)];
            bin.push_back(at(st[i], line->lateral[i], 0.12f));
            bin.push_back(at(st[j], line->lateral[j], 0.12f));
        }
    }
    const XMFLOAT3 speedColors[k_speedBins] = { { 1.0f, 0.0f, 0.0f }, { 1.0f, 0.5f, 0.0f }, { 1.0f, 1.0f, 0.0f },
                                                 { 0.4f, 1.0f, 0.2f }, { 0.0f, 0.9f, 1.0f }, { 0.2f, 0.3f, 1.0f } };
    for (int b = 0; b < k_speedBins; ++b)
        pipeline.DrawLines(bins[b], speedColors[b]);
}

// Particles — render into HDR RT with depth read (no write).
// Read-only depth, which soft particles sample in the same pass.
void SceneRuntime::RenderParticles()
{
    std::vector<ParticleSystem*> systems;
    for (auto& ps : particleSystems)
        systems.push_back(ps.get());
    for (auto& actor : actors)
        for (auto& part : actor.parts)
            if (part.particles)
                systems.push_back(part.particles.get());
    for (auto& vehicle : vehicles)
        for (auto& ps : vehicle->tireSmoke)
            if (ps)
                systems.push_back(ps.get());
    if (systems.empty())
        return;

    Rhi::Device& device = m_renderer->GetRhi();
    Rhi::CommandList& commands = device.Commands();
    m_forwardHDR_RT.To(commands, Rhi::State::RenderTarget);
    m_forwardHDR_RT.DepthTo(commands, Rhi::State::DepthRead);
    Rhi::RenderPassDesc pass;
    pass.colors.Add({ m_forwardHDR_RT.GetTexture() });
    pass.depth.view     = m_forwardHDR_RT.GetDepthTexture();
    pass.depth.readOnly = true;
    commands.BeginRenderPass(pass);
    XMFLOAT3 particleLightDir, particleLightColor;
    GetActiveDirectionalLight(particleLightDir, particleLightColor);
    const float particleAmbient = 0.25f * lights.iblIntensity *
        environmentLighting.GetAverageIrradianceLuminance();
    for (ParticleSystem* ps : systems)
        ps->Render(device, m_cachedView, m_cachedProj,
            m_forwardHDR_RT.GetDepthTexture(),
            camera->nearZ, camera->farZ,
            particleLightDir, particleLightColor,
            particleAmbient, m_preExposure,
            ToneMap::SelfLitScale(m_preExposure, ToneMap::k_defaultEmissiveExposureWeight));
    commands.EndRenderPass();
}

// --- Post-process ------------------------------------------------------------

void SceneRuntime::PostProcess(const Rhi::TextureView& output, float frameDt)
{
    m_frameDelta = (std::max)(frameDt, 1e-3f); // 0 while the editor stands still
    Rhi::Device& device = m_renderer->GetRhi();
    Rhi::CommandList& commands = device.Commands();
    volFog.referenceLuminance = (std::max)(lights.lightIntensity, 1e-3f) / XM_PI;
    volFog.preExposure = m_preExposure;
    volFog.envDecode   = 1.0f / environmentLighting.GetStorageScale();

    RenderTarget& hdrRT = m_forwardHDR_RT;

    if (UsesOcclusionCulling())
    {
        OcclusionGrid::View captured;
        XMStoreFloat4x4(&captured.view, m_cachedView);
        XMStoreFloat4x4(&captured.proj, m_cachedProjNoJitter);
        captured.eye    = camera->eye;
        captured.width  = hdrRT.GetWidth();
        captured.height = hdrRT.GetHeight();
        m_movingBounds.clear();
        const auto add = [this](const MeshInstance& instance) {
            if (!instance.isStatic)
                m_movingBounds.push_back(Frustum::TransformAABB(instance.mesh->GetBounds(), instance.model));
        };
        ForEachActorMeshInstance(add);
        ForEachVehicleMeshInstance(add);
        for (const PhysicsBall& ball : balls)
            m_movingBounds.push_back(AABB::FromCenterExtents(ball.transform->position, { ball.radius, ball.radius, ball.radius }));
        hdrRT.DepthTo(commands, Rhi::State::ShaderRead);
        occlusionCuller.Capture(device, hdrRT.GetDepthTexture(), captured, m_movingBounds);
    }

    const bool litView = pipeline.viewShading == ForwardPipeline::ViewShading::Lit &&
                         !(rayView == RayView::Scene && RayTracingSupported());
    // Volumetric fog / god rays (in-scatter into hdrRT before bloom picks up shafts)
    if (volFog.enabled && litView && !camera->orthographic)
    {
        Rhi::GpuScope scope(commands, "fog");
        XMFLOAT3 lightDir, lightColor;
        GetActiveDirectionalLight(lightDir, lightColor);
        XMMATRIX cascadeVP[4] = { shadowMap.GetCascadeVP(0),
                                  shadowMap.GetCascadeVP(1),
                                  shadowMap.GetCascadeVP(2),
                                  shadowMap.GetCascadeVP(3) };
        float splitFar[4] = { shadowMap.GetSplitFar(0), shadowMap.GetSplitFar(1),
                              shadowMap.GetSplitFar(2), shadowMap.GetSplitFar(3) };
        SpotLight activeSpots[SpotLight::k_maxSpotLights];
        const int activeSpotCount = GatherActiveSpotLights(activeSpots, SpotLight::k_maxSpotLights);
        const SpotLight volSpot = activeSpotCount > 0 ? activeSpots[0] : SpotLight{};
        XMFLOAT3 spotColor = { volSpot.color.x * volSpot.intensity,
                               volSpot.color.y * volSpot.intensity,
                               volSpot.color.z * volSpot.intensity };
        const Rhi::TexturePtr& irradiance = environmentLighting.GetIrradiance();
        volFog.Apply(device, hdrRT,
                     shadowMap.ReadCascades(commands), shadowMap.GetShadowSampler(),
                     farSunShadow,
                     irradiance ? Rhi::TextureView(irradiance) : m_assets->GetDefaultBlack()->View(),
                     localShadowAtlas.ReadAtlas(commands), localShadowAtlas.GetComparisonSampler(),
                     localShadowAtlas.GetSpotTileUVRect(),
                     m_cachedView, m_cachedProj, camera->eye,
                     lightDir, lightColor,
                     volSpot.position, volSpot.direction, spotColor,
                     volSpot.range,
                     cosf(XMConvertToRadians(volSpot.innerAngle)),
                     cosf(XMConvertToRadians(volSpot.outerAngle)),
                     volSpot.shadowBias, volSpot.volumetricIntensity,
                     activeSpotCount > 0 ? 1 : 0, localShadowAtlas.GetSpotViewProj(),
                     cascadeVP, splitFar, frameDt);
    }

    // Upscale (FSR) or TAA before bloom so bloom receives a temporally
    // stable image at output resolution.
    const bool useFsr = fsrEnabled && !camera->orthographic && fsr.IsInitialized() &&
                        hdrRT.GetWidth() == fsr.RenderWidth() &&
                        hdrRT.GetHeight() == fsr.RenderHeight();
    const XMMATRIX prevViewProj = m_prevViewProjNoJitter;
    if (useFsr)
    {
        Rhi::GpuScope scope(commands, "temporal");
        DispatchFsr(frameDt);
    }
    else if (taa.enabled)
    {
        Rhi::GpuScope scope(commands, "temporal");
        XMMATRIX invVP = XMMatrixInverse(nullptr, m_viewProjNoJitter);
        taa.Apply(device, hdrRT, m_velocityRT, invVP, prevViewProj, m_preExposure / m_prevPreExposure);
    }
    m_prevViewProjNoJitter = m_viewProjNoJitter;
    m_prevSkyViewProjNoJitter = m_skyViewProjNoJitter;

    m_sceneColorIsFsr = useFsr;
    RenderTarget& outRT = useFsr ? m_fsrOutputRT : hdrRT;

    if (motionBlur.enabled && litView && !camera->orthographic &&
        frameDt > 0.0f && m_lastUpdateDt > 0.0f)
    {
        Rhi::GpuScope scope(commands, "motion_blur");
        XMMATRIX invVP = XMMatrixInverse(nullptr, m_viewProjNoJitter);
        m_motionBlur.Apply(device, outRT, m_velocityRT, hdrRT,
                           motionBlur, invVP, prevViewProj, camera->nearZ, camera->farZ);
    }

    // Metered before bloom, so glow around lamps and emissives does not feed exposure.
    toneMap.MeterExposure(device, outRT, frameDt, camera->orthographic ? nullptr : &hdrRT,
                          camera->nearZ, camera->farZ);

    if (bloom.enabled && litView)
    {
        Rhi::GpuScope scope(commands, "bloom");
        bloom.Apply(device, outRT);
    }

    {
        Rhi::GpuScope scope(commands, "tonemap");
        if (fxaa.enabled)
        {
            m_ldrRT.To(commands, Rhi::State::RenderTarget);
            toneMap.Apply(device, outRT, Rhi::TextureView(m_ldrRT.GetTexture()));
            fxaa.Apply(device, m_ldrRT, output);
        }
        else
        {
            toneMap.Apply(device, outRT, output);
        }
    }
}

void SceneRuntime::GenerateFrame()
{
    Rhi::Device& device = m_renderer->GetRhi();
    const bool running = device.SetFrameGeneration(frameGenerationEnabled && !m_deterministic);
    if (!running || camera->orthographic)
    {
        m_resetGeneration = true;
        return;
    }
    Rhi::CommandList& commands = device.Commands();
    Rhi::GpuScope scope(commands, "frame_generation");
    m_forwardHDR_RT.DepthTo(commands, Rhi::State::ShaderRead);
    m_velocityRT.To(commands, Rhi::State::ShaderRead);

    Rhi::GenerateFrameDesc desc;
    desc.depth         = m_forwardHDR_RT.GetDepthTexture().get();
    desc.motionVectors = m_velocityRT.GetTexture().get();
    XMFLOAT4X4 proj, still;
    XMStoreFloat4x4(&proj, m_cachedProj);
    XMStoreFloat4x4(&still, m_cachedProjNoJitter);
    desc.jitter[0] = (proj.m[2][0] - still.m[2][0]) * 0.5f * static_cast<float>(m_velocityRT.GetWidth());
    desc.jitter[1] = (proj.m[2][1] - still.m[2][1]) * -0.5f * static_cast<float>(m_velocityRT.GetHeight());
    desc.frameTimeSeconds = m_frameDelta;
    desc.cameraNear = camera->nearZ;
    desc.cameraFar  = camera->farZ;
    desc.cameraFovY = XMConvertToRadians(camera->fovDeg);
    XMFLOAT4X4 view;
    XMStoreFloat4x4(&view, m_cachedView);
    for (int i = 0; i < 3; ++i)
    {
        desc.cameraRight[i]   = view.m[i][0];
        desc.cameraUp[i]      = view.m[i][1];
        desc.cameraForward[i] = view.m[i][2];
    }
    desc.cameraPosition[0] = camera->eye.x;
    desc.cameraPosition[1] = camera->eye.y;
    desc.cameraPosition[2] = camera->eye.z;
    desc.reset = std::exchange(m_resetGeneration, false);
    device.GenerateFrame(desc);
}

const std::vector<Rhi::Device::ScopeTiming>& SceneRuntime::GetGpuTimings() const
{
    return m_renderer->GetRhi().GpuTimings();
}

float SceneRuntime::GetGpuFrameMs() const
{
    return m_renderer->GetRhi().GpuFrameMs();
}

float SceneRuntime::FsrUpscaleRatio() const
{
    switch (fsrQuality)
    {
    case 1:  return 1.7f;  // Balanced
    case 2:  return 2.0f;  // Performance
    case 3:  return 1.0f;  // Native AA
    default: return 1.5f;  // Quality
    }
}

// Bring the render targets and FSR to the output size and the current AA mode.
void SceneRuntime::PrepareRenderTargets(uint32_t width, uint32_t height)
{
    m_outputWidth  = width;
    m_outputHeight = height;
    // FSR renders the scene at reduced resolution and upscales to the output.
    const float fsrRatio = fsrEnabled && !camera->orthographic ? FsrUpscaleRatio() : 1.0f;
    uint32_t rw = (std::max)(1u, static_cast<uint32_t>(width / fsrRatio));
    uint32_t rh = (std::max)(1u, static_cast<uint32_t>(height / fsrRatio));
    UpdateFsrLifetime(rw, rh, width, height);
    if (!fsr.IsInitialized())
    {
        rw = width;
        rh = height;
    }
    if (m_forwardHDR_RT.GetWidth() != rw || m_forwardHDR_RT.GetHeight() != rh ||
        m_ldrRT.GetWidth() != width || m_ldrRT.GetHeight() != height)
        ResizeRenderTargets(rw, rh, width, height);
}

// (Re)create scene render targets at render resolution (rw, rh) and
// display-resolution targets at (w, h).
void SceneRuntime::ResizeRenderTargets(uint32_t rw, uint32_t rh, uint32_t w, uint32_t h)
{
    Rhi::Device& dev = m_renderer->GetRhi();
    m_forwardHDR_RT.Shutdown();
    m_forwardHDR_RT.Init(dev, rw, rh, Rhi::Format::RGBA16_Float, /*withDepth=*/true);
    m_normalRT.Shutdown();
    m_normalRT.Init(dev, rw, rh, Rhi::Format::RGBA16_Float);
    m_velocityRT.Shutdown();
    m_velocityRT.Init(dev, rw, rh, Rhi::Format::RG16_Float);
    taa.Resize(dev, rw, rh);
    bloom.Resize(dev, w, h);
    m_motionBlur.Resize(dev, w, h);
    ssao.Resize(dev, rw, rh);
    gtao.Resize(dev, rw, rh);
    rtao.Resize(rw, rh);
    rayReflections.Resize(rw, rh);
    volFog.Resize(dev, rw, rh);
    m_ldrRT.Shutdown();
    m_ldrRT.Init(dev, w, h, dev.BackBufferFormat());
    if (m_planarObjectIndex >= 0)
    {
        m_planarReflectionRT.Shutdown();
        m_planarReflectionRT.Init(dev,
            (std::max)(1u, static_cast<uint32_t>(w * m_planarReflectionScale)),
            (std::max)(1u, static_cast<uint32_t>(h * m_planarReflectionScale)),
            Rhi::Format::RGBA16_Float, /*withDepth=*/true, /*generateMips=*/true);
    }
}

// Create/destroy the FSR context when its configuration changes.
void SceneRuntime::UpdateFsrLifetime(uint32_t rw, uint32_t rh, uint32_t w, uint32_t h)
{
    // FSR's half-resolution internal textures require at least 2x2 input.
    // Empty dock layouts can briefly report 1px; keep the selected AA mode.
    if (!fsrEnabled || camera->orthographic || rw < 2 || rh < 2)
    {
        if (fsr.IsInitialized())
        {
            fsr.Shutdown();
            m_fsrOutputRT.Shutdown();
        }
        return;
    }
    if (fsr.IsInitialized() &&
        fsr.RenderWidth() == rw && fsr.RenderHeight() == rh && fsr.MachineLearning() == fsrMachineLearning &&
        m_fsrOutputRT.GetWidth() == w && m_fsrOutputRT.GetHeight() == h)
        return;

    Rhi::Device& dev = m_renderer->GetRhi();
    if (!fsr.Init(dev, rw, rh, w, h, fsrMachineLearning))
    {
        fsrEnabled = false;
        return;
    }
    fsr.SetVelocityFactor(fsrVelocityFactor);
    if (!m_fsrOutputRT.Init(dev, w, h, Rhi::Format::RGBA16_Float,
                            /*withDepth=*/false, /*generateMips=*/false, /*withUAV=*/true))
    {
        fsr.Shutdown();
        fsrEnabled = false;
    }
}

void SceneRuntime::DispatchFsr(float frameDt)
{
    using Rhi::State;
    Rhi::CommandList& commands = m_renderer->GetRhi().Commands();
    m_forwardHDR_RT.To(commands, State::ShaderRead);
    m_forwardHDR_RT.DepthTo(commands, State::ShaderRead);
    m_velocityRT.To(commands, State::ShaderRead);
    m_fsrOutputRT.To(commands, State::Storage);

    FSRUpscaler::DispatchParams p;
    p.color            = m_forwardHDR_RT.GetTexture().get();
    p.depth            = m_forwardHDR_RT.GetDepthTexture().get();
    p.motionVectors    = m_velocityRT.GetTexture().get();
    p.output           = m_fsrOutputRT.GetTexture().get();
    p.frameTimeSeconds = frameDt;
    p.cameraNear       = camera->nearZ;
    p.cameraFar        = camera->farZ;
    p.cameraFovY       = XMConvertToRadians(camera->fovDeg);
    p.sharpen          = fsrSharpen;
    p.sharpness        = fsrSharpness;
    p.preExposure      = m_preExposure;
    // FSR leaves every texture in the state it got it in.
    fsr.Dispatch(commands, p);
}

// Sub-pixel projection jitter for FSR (its own sequence) or TAA.
void SceneRuntime::ApplyTemporalJitter(XMMATRIX& proj)
{
    if (fsrEnabled && !camera->orthographic && fsr.IsInitialized())
    {
        const XMFLOAT2 jitter = fsr.NextJitter();
        proj = proj * XMMatrixTranslation(jitter.x, jitter.y, 0.0f);
    }
    else if (taa.enabled)
    {
        const XMFLOAT2 jitter =
            taa.NextJitter(m_forwardHDR_RT.GetWidth(), m_forwardHDR_RT.GetHeight());
        proj = proj * XMMatrixTranslation(jitter.x, jitter.y, 0.0f);
    }
}

} // namespace SE
