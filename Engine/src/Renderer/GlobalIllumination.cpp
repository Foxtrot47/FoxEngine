#include "Engine/Renderer/GlobalIllumination.h"
#include <cmath>
#include <cstring>
#include <string>

using namespace DirectX;

namespace SE {

namespace {

// As in GlobalIllumination.hlsli and .hlsl.
constexpr int32_t  k_probes[3] = { 16, 8, 16 };
constexpr uint32_t k_probeCount = 16 * 8 * 16;
constexpr uint32_t k_row = 16 * 16; // probes side by side in the atlases
constexpr uint32_t k_irradianceTile = 6 + 2, k_depthTile = 10 + 2;
constexpr uint32_t k_rays = 128;
constexpr uint32_t k_warmUpFrames = 8;
constexpr float    k_hysteresis = 0.93f;

struct alignas(16) UpdateConstants // GIUpdateCB
{
    XMFLOAT4 rotation[3];
    int32_t  previousBase[4];
    int32_t  cascade;
    float    hysteresis, rescale;
    uint32_t seed;
};

} // namespace

void GlobalIllumination::Init(Rhi::Device& device)
{
    if (!device.RayTracing())
        return;
    for (int i = 0; i < 5; ++i)
    {
        const Rhi::ShaderDesc shader = { "Engine/Shaders/GlobalIllumination.hlsl", "CS_Main", { { "GI_PASS", std::to_string(i) } }, nullptr };
        m_passes[i] = device.CreatePipeline(Rhi::ComputePipelineDesc{ shader, "gi " + std::to_string(i) });
        if (!m_passes[i])
            return;
    }
    const auto create = [&device](Tracked& out, uint32_t width, uint32_t height, Rhi::Format format, const char* name) {
        Rhi::TextureDesc desc;
        desc.width  = width;
        desc.height = height;
        desc.format = format;
        desc.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::Storage;
        desc.name   = name;
        out.texture = device.CreateTexture(desc);
        return out.texture != nullptr;
    };
    constexpr uint32_t rows = 8 * k_cascades;
    m_supported = create(m_irradiance, k_row * k_irradianceTile, rows * k_irradianceTile, Rhi::Format::RGBA16_Float, "gi irradiance") &&
                  create(m_depth, k_row * k_depthTile, rows * k_depthTile, Rhi::Format::RG16_Float, "gi depth") &&
                  create(m_probes, k_row, rows, Rhi::Format::RGBA16_Float, "gi probes") &&
                  create(m_rays, k_rays, k_probeCount, Rhi::Format::RGBA16_Float, "gi rays");
}

void GlobalIllumination::Reset()
{
    m_constants = {};
    m_updates = 0;
}

void GlobalIllumination::Bind(Rhi::Device& device, Rhi::Bindings& bindings) const
{
    if (!m_constants.enabled)
        return;
    bindings.Constants(10, device.Constants(m_constants));
    bindings.Texture(17, m_irradiance.texture).Texture(18, m_depth.texture).Texture(19, m_probes.texture);
}

void GlobalIllumination::Update(Rhi::Device& device, const RayScene& rays, const Rhi::Bindings& lighting, XMFLOAT3 eye, float preExposure)
{
    if (!m_supported)
        return;
    if (m_builtSpacing != spacing)
        Reset();
    m_builtSpacing = spacing;
    const bool warmUp = m_updates < k_warmUpFrames;
    for (int i = 0; i < k_cascades; ++i)
        if (warmUp || static_cast<int>(m_updates % k_cascades) == i)
            UpdateCascade(device, rays, lighting, i, eye, preExposure);
    ++m_updates;
}

void GlobalIllumination::UpdateCascade(Rhi::Device& device, const RayScene& rays, const Rhi::Bindings& lighting, int cascade,
                                       XMFLOAT3 eye, float preExposure)
{
    using Rhi::State;
    UpdateConstants update = {};
    std::memcpy(update.previousBase, m_constants.base[cascade], sizeof(update.previousBase));
    const float step = spacing * static_cast<float>(1 << cascade);
    const float at[3] = { eye.x, eye.y, eye.z };
    for (int axis = 0; axis < 3; ++axis)
        m_constants.base[cascade][axis] = static_cast<int32_t>(std::floor(at[axis] / step)) - k_probes[axis] / 2 + 1;
    m_constants.base[cascade][3] = 1;
    m_constants.spacing[cascade] = step;
    m_constants.enabled = 1;

    // A new random rotation each time (Shoemake), so the rays cover every direction in the end.
    const auto random = [this, cascade](uint32_t n) {
        uint32_t v = (m_updates * k_cascades + cascade) * 3 + n;
        v = v * 747796405u + 2891336453u;
        v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
        return static_cast<float>(((v >> 22u) ^ v) >> 8) / 16777216.0f;
    };
    const float a = XM_2PI * random(0), b = XM_2PI * random(1), r = std::sqrt(random(2)), s = std::sqrt(1.0f - r * r);
    XMFLOAT3X3 rotation;
    XMStoreFloat3x3(&rotation, XMMatrixRotationQuaternion(XMVectorSet(s * std::sin(a), s * std::cos(a), r * std::sin(b), r * std::cos(b))));
    for (int row = 0; row < 3; ++row)
        update.rotation[row] = { rotation.m[row][0], rotation.m[row][1], rotation.m[row][2], 0.0f };
    update.cascade    = cascade;
    update.hysteresis = k_hysteresis;
    update.rescale    = preExposure * m_constants.decode[cascade];
    update.seed       = m_updates;

    Rhi::CommandList& commands = device.Commands();
    const Rhi::BufferSlice constants = device.Constants(update);
    const auto to = [&commands](Tracked& tracked, State state) {
        const Rhi::Barrier barrier = { tracked.texture.get(), nullptr, tracked.state, state };
        if (tracked.state != state || state == State::Storage)
            commands.Barriers(&barrier, 1);
        tracked.state = state;
    };
    const auto run = [&](int pass, Tracked& out, const Rhi::Bindings& inputs, uint32_t x, uint32_t y) {
        Rhi::Bindings bindings = inputs;
        Bind(device, bindings);
        // Never both read and written.
        if (&out == &m_probes)
            bindings.Texture(19, {});
        if (&out == &m_irradiance)
            bindings.Texture(17, {});
        if (&out == &m_depth)
            bindings.Texture(18, {});
        bindings.Constants(0, constants).StorageTexture(0, out.texture);
        commands.SetPipeline(m_passes[pass]);
        commands.SetPassBindings(bindings);
        commands.Dispatch(x, y, 1);
    };
    const Rhi::Bindings fromRays = Rhi::Bindings().Texture(0, m_rays.texture);

    to(m_probes, State::Storage);
    run(0, m_probes, {}, k_probeCount / 64, 1);
    to(m_probes, State::ShaderRead);
    if (m_irradiance.state == State::Undefined) // never read before: probes start switched off
    {
        to(m_irradiance, State::Storage);
        to(m_depth, State::Storage);
        to(m_irradiance, State::ShaderRead);
        to(m_depth, State::ShaderRead);
    }

    to(m_rays, State::Storage);
    Rhi::Bindings trace = lighting;
    rays.Bind(trace);
    run(1, m_rays, trace, k_rays / 32, k_probeCount / 2);
    to(m_rays, State::ShaderRead);

    to(m_irradiance, State::Storage);
    run(2, m_irradiance, fromRays, k_row * k_irradianceTile / 8, 8 * k_irradianceTile / 8);
    to(m_irradiance, State::ShaderRead);
    to(m_depth, State::Storage);
    run(3, m_depth, fromRays, k_row * k_depthTile / 8, 8 * k_depthTile / 8);
    to(m_depth, State::ShaderRead);
    to(m_probes, State::Storage);
    run(4, m_probes, fromRays, k_probeCount / 64, 1);
    to(m_probes, State::ShaderRead);
    m_constants.decode[cascade] = 1.0f / preExposure;
}

} // namespace SE
