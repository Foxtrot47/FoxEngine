// Runs NRD's REBLUR denoisers through the RHI. NRD may only be passed on as object code, so
// its shaders are the SPIR-V embedded in its library, never files.
#include "Engine/Renderer/Denoiser.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/SpirvCompiler.h"
#include <NRD.h>
#include <cstring>
#include <unordered_map>
#include <vector>

using namespace DirectX;

namespace SE {

namespace {

constexpr nrd::Identifier k_identifier = 0;

Rhi::Format ToRhi(nrd::Format format)
{
    switch (format)
    {
    case nrd::Format::R8_UNORM: return Rhi::Format::R8_UNorm;
    case nrd::Format::RG8_UNORM: return Rhi::Format::RG8_UNorm;
    case nrd::Format::RGBA8_UNORM: return Rhi::Format::RGBA8_UNorm;
    case nrd::Format::R16_UINT: return Rhi::Format::R16_UInt;
    case nrd::Format::R16_SFLOAT: return Rhi::Format::R16_Float;
    case nrd::Format::RG16_SFLOAT: return Rhi::Format::RG16_Float;
    case nrd::Format::RGBA16_SFLOAT: return Rhi::Format::RGBA16_Float;
    case nrd::Format::R32_UINT: return Rhi::Format::R32_UInt;
    case nrd::Format::R32_SFLOAT: return Rhi::Format::R32_Float;
    case nrd::Format::R10_G10_B10_A2_UNORM: return Rhi::Format::RGB10A2_UNorm;
    default: return Rhi::Format::Unknown;
    }
}

// NRD numbers its bindings its own way, over two descriptor sets; the RHI expects SpirvCompiler.h's in set 0.
std::shared_ptr<const std::vector<uint32_t>> Renumber(const nrd::ComputeShaderDesc& shader, const nrd::SPIRVBindingOffsets& offsets,
                                                      uint32_t resourceSet)
{
    enum : uint32_t { Decorate = 71, Binding = 33, DescriptorSet = 34 };
    std::vector<uint32_t> code(shader.size / sizeof(uint32_t));
    std::memcpy(code.data(), shader.bytecode, code.size() * sizeof(uint32_t));
    const auto each = [&code](uint32_t decoration, const auto& action) {
        for (size_t i = 5; i < code.size() && (code[i] >> 16) != 0; i += code[i] >> 16)
            if ((code[i] & 0xFFFF) == Decorate && code[i + 2] == decoration)
                action(code[i + 1], code[i + 3]);
    };
    std::unordered_map<uint32_t, uint32_t> sets; // by variable
    each(DescriptorSet, [&](uint32_t variable, uint32_t& set) {
        sets[variable] = set;
        set = 0;
    });
    each(Binding, [&](uint32_t variable, uint32_t& binding) {
        if (sets[variable] == resourceSet)
            binding = binding >= offsets.textureOffset ? k_vulkanSrvShift + binding - offsets.textureOffset
                                                       : k_vulkanUavShift + binding - offsets.storageTextureAndBufferOffset;
        else
            binding = binding >= offsets.constantBufferOffset ? k_vulkanCbvShift + binding - offsets.constantBufferOffset
                                                              : k_vulkanSamplerShift + binding - offsets.samplerOffset;
    });
    return std::make_shared<const std::vector<uint32_t>>(std::move(code));
}

} // namespace

struct Denoiser::Impl
{
    struct Tracked
    {
        Rhi::TexturePtr texture;
        Rhi::State      state = Rhi::State::Undefined;
    };

    ~Impl()
    {
        if (instance)
            nrd::DestroyInstance(*instance);
    }

    bool CreatePool(Rhi::Device& device, const nrd::TextureDesc* pool, uint32_t count, const char* name, std::vector<Tracked>& out)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint32_t factor = pool[i].downsampleFactor;
            if (!Create(device, (width + factor - 1) / factor, (height + factor - 1) / factor, ToRhi(pool[i].format), name,
                        out.emplace_back()))
                return false;
        }
        return true;
    }

    static bool Create(Rhi::Device& device, uint32_t w, uint32_t h, Rhi::Format format, const char* name, Tracked& out)
    {
        Rhi::TextureDesc desc;
        desc.width  = w;
        desc.height = h;
        desc.format = format;
        desc.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::Storage | Rhi::Usage::CopyDest;
        desc.name   = name;
        if (format != Rhi::Format::Unknown)
            out.texture = device.CreateTexture(desc);
        return out.texture != nullptr;
    }

    // Pipelines are made when a dispatch first needs them: NRD lists some that these settings never use.
    const Rhi::PipelinePtr& Pipeline(Rhi::Device& device, uint32_t index)
    {
        Rhi::PipelinePtr& pipeline = pipelines[index];
        if (!pipeline)
        {
            const nrd::InstanceDesc& desc = *nrd::GetInstanceDesc(*instance);
            Rhi::ComputePipelineDesc compute;
            compute.name = compute.compute.path = std::string("NRD/") + desc.pipelines[index].shaderIdentifier;
            compute.compute.entry = desc.shaderEntryPoint;
            compute.compute.spirv = Renumber(desc.pipelines[index].computeShaderSPIRV, nrd::GetLibraryDesc()->spirvBindingOffsets,
                                             desc.resourcesSpaceIndex);
            pipeline = device.CreatePipeline(compute);
        }
        return pipeline;
    }

    nrd::Instance*                instance = nullptr;
    Signal                        signal = Signal::Occlusion;
    uint32_t                      width = 0, height = 0;
    std::vector<Rhi::PipelinePtr> pipelines;
    std::vector<Tracked>          permanent, transient;
    Tracked                       output;
    Tracked                       motion; // reflections: a copy, because NRD writes into its motion vectors
    Rhi::SamplerPtr               samplers[static_cast<size_t>(nrd::Sampler::MAX_NUM)];
    XMFLOAT4X4                    previousView = {}, previousProj = {};
    float                         previousJitter[2] = {};
    uint32_t                      lastFrame = 0;
    bool                          cleared = false; // the pools hold something defined
    bool                          historyValid = false;
};

Denoiser::Denoiser() = default;
Denoiser::~Denoiser() = default;
bool Denoiser::IsAvailable() { return true; }
void Denoiser::Release() { m_impl.reset(); }

bool Denoiser::Init(Rhi::Device& device, Signal signal, uint32_t width, uint32_t height)
{
    m_impl.reset();
    auto impl = std::make_unique<Impl>();
    impl->width  = width;
    impl->height = height;
    impl->signal = signal;
    const bool occlusion = signal == Signal::Occlusion;
    const nrd::DenoiserDesc denoiser = { k_identifier, occlusion ? nrd::Denoiser::REBLUR_DIFFUSE_OCCLUSION : nrd::Denoiser::REBLUR_SPECULAR };
    nrd::InstanceCreationDesc creation = {};
    creation.denoisers    = &denoiser;
    creation.denoisersNum = 1;
    if (nrd::CreateInstance(creation, impl->instance) != nrd::Result::SUCCESS)
    {
        SE_LOG_ERROR("NRD: could not create a denoiser");
        return false;
    }
    const nrd::InstanceDesc& desc = *nrd::GetInstanceDesc(*impl->instance);
    impl->pipelines.resize(desc.pipelinesNum);
    for (uint32_t i = 0; i < desc.samplersNum; ++i)
    {
        Rhi::SamplerDesc sampler;
        sampler.filter   = desc.samplers[i] == nrd::Sampler::NEAREST_CLAMP ? Rhi::Filter::Point : Rhi::Filter::Linear;
        sampler.mipFilter = Rhi::Filter::Point;
        sampler.addressU = sampler.addressV = Rhi::AddressMode::Clamp;
        impl->samplers[i] = device.CreateSampler(sampler);
    }
    if (!impl->CreatePool(device, desc.permanentPool, desc.permanentPoolSize, "NRD history", impl->permanent) ||
        !impl->CreatePool(device, desc.transientPool, desc.transientPoolSize, "NRD scratch", impl->transient) ||
        !Impl::Create(device, width, height, occlusion ? Rhi::Format::R16_Float : Rhi::Format::RGBA16_Float, "NRD output", impl->output) ||
        (!occlusion && !Impl::Create(device, width, height, Rhi::Format::RG16_Float, "NRD motion", impl->motion)))
    {
        SE_LOG_ERROR("NRD: could not set up a denoiser");
        return false;
    }
    m_impl = std::move(impl);
    return true;
}

void Denoiser::ResetHistory()
{
    if (m_impl)
        m_impl->historyValid = false;
}

Rhi::TexturePtr Denoiser::Denoise(Rhi::Device& device, const Inputs& inputs, FXMMATRIX view, CXMMATRIX proj, XMFLOAT2 jitter,
                                  uint32_t frameIndex, float radius, float deltaTime, bool halfRate)
{
    if (!m_impl)
        return nullptr;
    Impl& impl = *m_impl;
    const bool keep = impl.historyValid && frameIndex == impl.lastFrame + 1;

    // Row vectors in row-major memory are column vectors in column-major memory, which NRD wants.
    XMFLOAT4X4 v, p;
    XMStoreFloat4x4(&v, view);
    XMStoreFloat4x4(&p, proj);
    // In pixels: where the sample a pixel shows lies, relative to its centre.
    const float offset[2] = { -0.5f * jitter.x * static_cast<float>(impl.width), 0.5f * jitter.y * static_cast<float>(impl.height) };
    if (!keep)
    {
        impl.previousView = v;
        impl.previousProj = p;
        std::memcpy(impl.previousJitter, offset, sizeof(offset));
    }
    nrd::CommonSettings common;
    std::memcpy(common.worldToViewMatrix, &v, sizeof(v));
    std::memcpy(common.viewToClipMatrix, &p, sizeof(p));
    std::memcpy(common.worldToViewMatrixPrev, &impl.previousView, sizeof(v));
    std::memcpy(common.viewToClipMatrixPrev, &impl.previousProj, sizeof(p));
    std::memcpy(common.cameraJitter, offset, sizeof(offset));
    std::memcpy(common.cameraJitterPrev, impl.previousJitter, sizeof(offset));
    common.motionVectorScale[0] = common.motionVectorScale[1] = -1.0f; // NRD wants previous - current
    for (uint16_t* size : { common.resourceSize, common.resourceSizePrev, common.rectSize, common.rectSizePrev })
    {
        size[0] = static_cast<uint16_t>(impl.width);
        size[1] = static_cast<uint16_t>(impl.height);
    }
    common.timeDeltaBetweenFrames = deltaTime * 1000.0f;
    common.denoisingRange   = k_range;
    common.frameIndex       = frameIndex;
    common.accumulationMode = keep           ? nrd::AccumulationMode::CONTINUE
                            : impl.cleared ? nrd::AccumulationMode::RESTART : nrd::AccumulationMode::CLEAR_AND_RESTART;
    nrd::ReblurSettings settings;
    if (impl.signal == Signal::Occlusion)
    {
        // NRD reads the signal as a hit distance h packed into 2 h / (h + A): 1 stands for the radius. Its own packing
        // sends misses to 2, which would make half-covered pixels average out as open.
        settings.hitDistanceParameters.A = radius;
        settings.hitDistanceParameters.B = 1e-6f; // no growth with depth; must be above 0
        // Short: the shade of a passing car lingers on a wall for as long as the history (NRD's own anti-lag is not
        // part of the occlusion denoiser), and the temporal anti-aliasing hides what noise is left.
        settings.maxAccumulatedFrameNum = 4;
        settings.maxFastAccumulatedFrameNum = 1;
        settings.historyFixFrameNum = 0; // must stay below the fast history
        settings.fastHistoryClampingSigmaScale = 1.5f;
    }
    if (halfRate) // black for diffuse is what white is for specular
        settings.checkerboardMode = impl.signal == Signal::Occlusion ? nrd::CheckerboardMode::BLACK : nrd::CheckerboardMode::WHITE;
    // Reflections keep NRD's defaults otherwise; PackRadiance in RayReflections.hlsl uses its hitDistanceParameters.
    const nrd::DispatchDesc* dispatches = nullptr;
    uint32_t count = 0;
    if (nrd::SetDenoiserSettings(*impl.instance, k_identifier, &settings) != nrd::Result::SUCCESS ||
        nrd::SetCommonSettings(*impl.instance, common) != nrd::Result::SUCCESS ||
        nrd::GetComputeDispatches(*impl.instance, &k_identifier, 1, dispatches, count) != nrd::Result::SUCCESS)
    {
        SE_LOG_ERROR("NRD: rejected this frame's settings");
        return nullptr;
    }

    Rhi::CommandList& commands = device.Commands();
    const nrd::InstanceDesc& desc = *nrd::GetInstanceDesc(*impl.instance);
    Rhi::BufferSlice constants;
    std::vector<Rhi::Barrier> barriers;
    const auto use = [&barriers](Impl::Tracked& tracked, Rhi::State state) {
        // Storage after storage still has to wait for the earlier write.
        if (tracked.state != state || state == Rhi::State::Storage)
            barriers.push_back({ tracked.texture.get(), nullptr, tracked.state, state });
        tracked.state = state;
    };
    if (impl.motion.texture)
    {
        Rhi::Texture* source = inputs.velocity.get();
        barriers.push_back({ source, nullptr, Rhi::State::ShaderRead, Rhi::State::CopySource });
        use(impl.motion, Rhi::State::CopyDest);
        commands.Barriers(barriers.data(), static_cast<uint32_t>(barriers.size()));
        commands.CopyTexture(*impl.motion.texture, *source);
        const Rhi::Barrier back = { source, nullptr, Rhi::State::CopySource, Rhi::State::ShaderRead };
        commands.Barriers(&back, 1);
    }
    for (uint32_t d = 0; d < count; ++d)
    {
        const nrd::DispatchDesc& dispatch = dispatches[d];
        const Rhi::PipelinePtr& pipeline = impl.Pipeline(device, dispatch.pipelineIndex);
        if (!pipeline)
            return nullptr;
        if (dispatch.constantBufferDataSize && (!dispatch.constantBufferDataMatchesPreviousDispatch || !constants.buffer))
            constants = device.Upload(dispatch.constantBufferData, dispatch.constantBufferDataSize, Rhi::Usage::Constant);

        Rhi::Bindings bindings;
        if (dispatch.constantBufferDataSize)
            bindings.Constants(desc.constantBufferRegisterIndex, constants);
        for (uint32_t i = 0; i < desc.samplersNum; ++i)
            bindings.Sampler(desc.samplersBaseRegisterIndex + i, impl.samplers[i]);
        barriers.clear();
        uint32_t reads = 0, writes = 0;
        for (uint32_t r = 0; r < dispatch.resourcesNum; ++r)
        {
            const nrd::ResourceDesc& resource = dispatch.resources[r];
            const bool write = resource.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
            Impl::Tracked* tracked = nullptr;
            const Rhi::TexturePtr* texture = nullptr;
            switch (resource.type)
            {
            case nrd::ResourceType::IN_MV:
                if (impl.motion.texture)
                    tracked = &impl.motion;
                else
                    texture = &inputs.velocity;
                break;
            case nrd::ResourceType::IN_NORMAL_ROUGHNESS: texture = &inputs.normalRoughness; break;
            case nrd::ResourceType::IN_VIEWZ: texture = &inputs.viewZ; break;
            case nrd::ResourceType::IN_DIFF_HITDIST:
            case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST: texture = &inputs.signal; break;
            case nrd::ResourceType::OUT_DIFF_HITDIST:
            case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST: tracked = &impl.output; break;
            case nrd::ResourceType::PERMANENT_POOL: tracked = &impl.permanent[resource.indexInPool]; break;
            case nrd::ResourceType::TRANSIENT_POOL: tracked = &impl.transient[resource.indexInPool]; break;
            default: break; // an optional input that is off: its slot reads as zero
            }
            if (tracked)
            {
                use(*tracked, write ? Rhi::State::Storage : Rhi::State::ShaderRead);
                texture = &tracked->texture;
            }
            const uint32_t slot = desc.resourcesBaseRegisterIndex + (write ? writes++ : reads++);
            if (!texture)
                continue;
            if (write)
                bindings.StorageTexture(slot, *texture);
            else
                bindings.Texture(slot, *texture);
        }
        if (!barriers.empty())
            commands.Barriers(barriers.data(), static_cast<uint32_t>(barriers.size()));
        commands.SetPipeline(pipeline);
        commands.SetPassBindings(bindings);
        commands.Dispatch(dispatch.gridWidth, dispatch.gridHeight, 1);
    }
    barriers.clear();
    use(impl.output, Rhi::State::ShaderRead);
    if (!barriers.empty())
        commands.Barriers(barriers.data(), static_cast<uint32_t>(barriers.size()));

    impl.previousView = v;
    impl.previousProj = p;
    std::memcpy(impl.previousJitter, offset, sizeof(offset));
    impl.lastFrame    = frameIndex;
    impl.cleared      = true;
    impl.historyValid = true;
    return impl.output.texture;
}

} // namespace SE
