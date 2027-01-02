#include "Engine/Renderer/ParticleSystem.h"
#include <vector>

using namespace DirectX;

namespace SE {

bool ParticleSystem::Init(Rhi::Device& device, int maxParts)
{
    using Rhi::BlendFactor;
    using Rhi::Usage;
    if (maxParts > 0) config.maxParticles = maxParts;
    const uint32_t maxParticles = static_cast<uint32_t>(config.maxParticles);

    const auto compute = [&device](const char* entry) {
        return device.CreatePipeline(Rhi::ComputePipelineDesc{ { "Engine/Shaders/ParticleCompute.hlsl", entry, {} }, entry });
    };
    m_emit      = compute("CS_Emit");
    m_simulate  = compute("CS_Update");
    m_resetArgs = compute("CS_ResetArgs");

    struct QuadVert { float x, y, u, v; };
    Rhi::GraphicsPipelineDesc desc;
    desc.vertex           = { "Engine/Shaders/Particle.hlsl", "VS_Main", {} };
    desc.pixel            = { "Engine/Shaders/Particle.hlsl", "PS_Main", {} };
    desc.attributes       = { { "POSITION", 0, Rhi::Format::RG32_Float, 0, 0 }, { "TEXCOORD", 0, Rhi::Format::RG32_Float, 8, 0 } };
    desc.streams          = { { sizeof(QuadVert) } };
    desc.raster.cull      = Rhi::Cull::None;
    desc.raster.depthClip = false;
    desc.depth            = { true, false, Rhi::Compare::GreaterEqual };
    desc.depthFormat      = Rhi::Format::D32_Float;
    desc.colorFormats[0]  = Rhi::Format::RGBA16_Float;
    desc.blend[0].enable   = true;
    desc.blend[0].srcColor = BlendFactor::SrcAlpha;
    desc.blend[0].dstColor = desc.blend[0].dstAlpha = BlendFactor::One;
    desc.name = "particles additive";
    m_drawAdditive = device.CreatePipeline(desc);
    desc.blend[0].dstColor = desc.blend[0].dstAlpha = BlendFactor::InvSrcAlpha;
    desc.name = "particles alpha";
    m_drawAlpha = device.CreatePipeline(desc);

    Rhi::SamplerDesc sampler;
    sampler.addressU = sampler.addressV = Rhi::AddressMode::Clamp;
    sampler.maxLod   = 0.0f;
    m_sampler = device.CreateSampler(sampler);

    std::vector<uint32_t> allDead(maxParticles);
    for (uint32_t i = 0; i < maxParticles; ++i)
        allDead[i] = i;
    const uint32_t counters[2] = { maxParticles, 0 };     // dead, drawn
    const uint32_t noDraw[5]   = { 6, 0, 0, 0, 0 };       // 6 indices, 0 instances
    // Strides as in ParticleCompute.hlsl.
    const std::vector<uint8_t> noLife(maxParticles * 80ull); // the update visits particles never emitted
    m_particles = device.CreateBuffer({ maxParticles * 80ull, 80, Usage::Storage, "particles" }, noLife.data());
    m_deadList  = device.CreateBuffer({ maxParticles * 4ull, 4, Usage::Storage, "dead particles" }, allDead.data());
    m_counters  = device.CreateBuffer({ sizeof(counters), 0, Usage::Storage, "particle counters" }, counters);
    m_instances = device.CreateBuffer({ maxParticles * 56ull, 56, Usage::Storage | Usage::ShaderRead, "particle instances" });
    m_drawArgs  = device.CreateBuffer({ sizeof(noDraw), 0, Usage::Storage | Usage::Indirect, "particle draw args" }, noDraw);
    m_drawable  = false;

    const QuadVert quad[4] = {
        { -0.5f,  0.5f, 0.0f, 0.0f },
        {  0.5f,  0.5f, 1.0f, 0.0f },
        {  0.5f, -0.5f, 1.0f, 1.0f },
        { -0.5f, -0.5f, 0.0f, 1.0f },
    };
    const uint16_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    m_quadVB = device.CreateBuffer({ sizeof(quad), 0, Usage::Vertex, "particle quad" }, quad);
    m_quadIB = device.CreateBuffer({ sizeof(indices), 0, Usage::Index, "particle quad indices" }, indices);

    const uint32_t white = 0xFFFFFFFF;
    Rhi::TextureDesc texture;
    texture.format = Rhi::Format::RGBA8_UNorm;
    texture.name   = "particle default";
    m_white = device.CreateTexture(texture, { { &white, 4, 4 } });

    return m_emit && m_simulate && m_resetArgs && m_drawAdditive && m_drawAlpha && m_sampler && m_particles &&
           m_deadList && m_counters && m_instances && m_drawArgs && m_quadVB && m_quadIB && m_white;
}

void ParticleSystem::Update(Rhi::Device& device, float dt)
{
    if (!enabled) return;

    m_time += dt;
    // A move longer than this is a teleport (respawn, reset), not motion.
    constexpr float k_maxEmitTrail = 20.0f;
    const float moved = XMVectorGetX(XMVector3Length(
        XMVectorSubtract(XMLoadFloat3(&config.position), XMLoadFloat3(&m_worldPos))));
    m_worldPos = config.position;
    // Only a continuous emission spreads particles over the path; one that just
    // started, or a teleport, starts its trail here.
    const bool emitting = config.emitMode == 0 && (config.emitRate > 0.0f || config.emitPerMeter > 0.0f);
    const bool trailing = emitting && m_wasEmitting && moved < k_maxEmitTrail;
    if (!trailing)
        m_lastEmitPos = m_worldPos;
    m_wasEmitting = emitting;

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const auto whole = [](const Rhi::BufferPtr& buffer) { return Rhi::BufferSlice{ buffer.get(), 0, buffer->Desc().size }; };
    if (m_drawable)
    {
        const Rhi::Barrier writable[] = { { nullptr, m_instances.get(), State::ShaderRead, State::Storage },
                                          { nullptr, m_drawArgs.get(), State::Indirect, State::Storage } };
        commands.Barriers(writable, 2);
    }
    // Between dispatches that write the same buffers.
    const auto sync = [&] {
        const Rhi::Barrier written[] = { { nullptr, m_particles.get(), State::Storage, State::Storage },
                                         { nullptr, m_deadList.get(), State::Storage, State::Storage },
                                         { nullptr, m_counters.get(), State::Storage, State::Storage },
                                         { nullptr, m_drawArgs.get(), State::Storage, State::Storage } };
        commands.Barriers(written, 4);
    };

    // 1) Reset draw args (instanceCount = 0)
    sync();
    commands.SetPipeline(m_resetArgs);
    commands.SetBindings(Rhi::Bindings().StorageBuffer(3, whole(m_drawArgs)));
    commands.Dispatch(1, 1, 1);

    if (config.emitMode == 0)
        m_emitAccum += config.emitRate * dt + (trailing ? config.emitPerMeter * moved : 0.0f);

    int toEmit = static_cast<int>(m_emitAccum);
    if (toEmit > 0)
    {
        m_emitAccum -= static_cast<float>(toEmit);

        EmitCB ecb = {};
        ecb.emitterPos = m_worldPos;
        ecb.spawnRadius = config.spawnRadius;
        ecb.velocityMin = config.velocityMin;
        ecb.lifetimeMin = config.lifetimeMin;
        ecb.velocityMax = config.velocityMax;
        ecb.lifetimeMax = config.lifetimeMax;
        ecb.colorStart = config.colorStart;
        ecb.colorEnd = config.colorEnd;
        ecb.sizeStart = config.sizeStart;
        ecb.sizeEnd = config.sizeEnd;
        ecb.emitCount = static_cast<uint32_t>(toEmit);
        ecb.randomSeed = m_time * 1000.0f;
        ecb.spawnBoxExtents = config.spawnBoxExtents;
        ecb.spawnShape = static_cast<uint32_t>(config.spawnShape);
        ecb.emitterPrevPos = m_lastEmitPos;
        m_lastEmitPos = m_worldPos;

        sync();
        commands.SetPipeline(m_emit);
        commands.SetBindings(Rhi::Bindings()
                                 .Constants(0, device.Constants(ecb))
                                 .StorageBuffer(0, whole(m_particles))
                                 .StorageBuffer(1, whole(m_counters))
                                 .StorageBuffer(4, whole(m_deadList)));
        commands.Dispatch((toEmit + 63) / 64, 1, 1);
    }

    // 3) Update all particles (alive ones write to instance buffer)
    {
        UpdateCB ucb = {};
        ucb.deltaTime = dt;
        ucb.gravity = config.gravity;
        ucb.maxParticles = static_cast<uint32_t>(config.maxParticles);
        ucb.drag = config.drag;
        ucb.time = m_time;

        sync();
        commands.SetPipeline(m_simulate);
        commands.SetBindings(Rhi::Bindings()
                                 .Constants(0, device.Constants(ucb))
                                 .StorageBuffer(0, whole(m_particles))
                                 .StorageBuffer(1, whole(m_counters))
                                 .StorageBuffer(2, whole(m_instances))
                                 .StorageBuffer(3, whole(m_drawArgs))
                                 .StorageBuffer(4, whole(m_deadList)));
        commands.Dispatch((config.maxParticles + 255) / 256, 1, 1);
    }

    const Rhi::Barrier readable[] = { { nullptr, m_instances.get(), State::Storage, State::ShaderRead },
                                      { nullptr, m_drawArgs.get(), State::Storage, State::Indirect } };
    commands.Barriers(readable, 2);
    m_drawable = true;
}

void ParticleSystem::Render(Rhi::Device& device,
                            const XMMATRIX& view,
                            const XMMATRIX& proj,
                            const Rhi::TextureView& depth,
                            float nearZ, float farZ,
                            XMFLOAT3 lightDirection, XMFLOAT3 lightColor,
                            float ambientIntensity,
                            float preExposure, float selfLitScale)
{
    if (!enabled || !m_drawable) return;

    // Camera CB
    XMFLOAT4X4 viewF;
    XMStoreFloat4x4(&viewF, view);
    CameraCB cb = {};
    cb.viewProj = view * proj;
    cb.camRight = { viewF._11, viewF._21, viewF._31 };
    cb.aspectRatio = config.aspectRatio;
    cb.camUp = { viewF._12, viewF._22, viewF._32 };
    cb.rotationRadians = XMConvertToRadians(config.rotationDegrees);
    cb.atlasColumns = static_cast<float>(config.atlasColumns);
    cb.atlasRows = static_cast<float>(config.atlasRows);
    cb.atlasFrameCount = static_cast<float>(config.atlasFrameCount > 0
                            ? config.atlasFrameCount
                            : config.atlasColumns * config.atlasRows);
    cb.atlasSpeed = config.atlasSpeed;
    cb.textureRotationRadians = XMConvertToRadians(config.textureRotationDegrees);
    cb.nearZ = nearZ;
    cb.farZ = farZ;
    cb.softDistance = config.softDistance;
    cb.shaderMode = static_cast<float>(config.shaderMode);
    cb.randomRotation = config.randomRotation ? 1.0f : 0.0f;
    cb.tracerStretch = config.tracerStretch;
    cb.lightDirection = lightDirection;
    cb.lightingInfluence = config.lightingInfluence;
    cb.lightColor = lightColor;
    cb.ambientIntensity = ambientIntensity;
    cb.preExposure = preExposure;
    cb.selfLitScale = selfLitScale;

    Rhi::CommandList& commands = device.Commands();
    commands.SetPipeline(config.blendMode == 1 ? m_drawAlpha : m_drawAdditive);
    commands.SetPassBindings(
        Rhi::Bindings()
            .Constants(0, device.Constants(cb))
            .Texture(0, m_texture && m_texture->IsValid() ? m_texture->SrgbView() : Rhi::TextureView(m_white))
            .Texture(1, depth)
            .Buffer(2, { m_instances.get(), 0, m_instances->Desc().size })
            .Sampler(0, m_sampler));
    commands.SetVertexBuffer(0, { m_quadVB.get(), 0, m_quadVB->Desc().size });
    commands.SetIndexBuffer({ m_quadIB.get(), 0, m_quadIB->Desc().size }, Rhi::Format::R16_UInt);
    commands.DrawIndexedIndirect({ m_drawArgs.get(), 0, sizeof(Rhi::DrawArguments) });
}

} // namespace SE
