#include "Engine/RHI/GeometryPool.h"
#include "RHI/Vulkan/FrameGeneration.h"
#include "RHI/Vulkan/SpirvReflection.h"
#include "RHI/Vulkan/VulkanNative.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include <imgui.h>
#include <imgui_impl_vulkan.h>
#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>
#include "Engine/Core/CacheFile.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/SpirvCompiler.h"

namespace SE::Rhi {

namespace {

constexpr uint32_t k_framesInFlight = 2;
constexpr uint64_t k_uploadPageSize = 4u << 20;
constexpr uint32_t k_setsPerPool = 1024;
constexpr uint32_t k_maxStamps = 1024; // per frame, two per scope
constexpr float    k_reloadPollSeconds = 0.5f;
constexpr float    k_timingSmoothing = 0.1f;

bool Check(VkResult result, const char* what, const std::string& name = {})
{
    if (result >= 0)
        return true;
    SE_LOG_ERROR("RHI Vulkan: %s '%s' failed (%d)", what, name.c_str(), static_cast<int>(result));
    return false;
}

VkFormat ToVk(Format format)
{
    switch (format)
    {
    case Format::Unknown: return VK_FORMAT_UNDEFINED;
    case Format::R8_UNorm: return VK_FORMAT_R8_UNORM;
    case Format::RG8_UNorm: return VK_FORMAT_R8G8_UNORM;
    case Format::RGBA8_UNorm: return VK_FORMAT_R8G8B8A8_UNORM;
    case Format::RGBA8_UNorm_sRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case Format::BGRA8_UNorm: return VK_FORMAT_B8G8R8A8_UNORM;
    case Format::BGRA8_UNorm_sRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case Format::RGB10A2_UNorm: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case Format::R16_UInt: return VK_FORMAT_R16_UINT;
    case Format::R16_UNorm: return VK_FORMAT_R16_UNORM;
    case Format::R16_Float: return VK_FORMAT_R16_SFLOAT;
    case Format::RG16_Float: return VK_FORMAT_R16G16_SFLOAT;
    case Format::RGBA16_Float: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case Format::R32_UInt: return VK_FORMAT_R32_UINT;
    case Format::R32_Float: return VK_FORMAT_R32_SFLOAT;
    case Format::RG32_Float: return VK_FORMAT_R32G32_SFLOAT;
    case Format::RGB32_Float: return VK_FORMAT_R32G32B32_SFLOAT;
    case Format::RGBA32_Float: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case Format::BC1_UNorm: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case Format::BC1_UNorm_sRGB: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case Format::BC2_UNorm: return VK_FORMAT_BC2_UNORM_BLOCK;
    case Format::BC2_UNorm_sRGB: return VK_FORMAT_BC2_SRGB_BLOCK;
    case Format::BC3_UNorm: return VK_FORMAT_BC3_UNORM_BLOCK;
    case Format::BC3_UNorm_sRGB: return VK_FORMAT_BC3_SRGB_BLOCK;
    case Format::BC4_UNorm: return VK_FORMAT_BC4_UNORM_BLOCK;
    case Format::BC5_UNorm: return VK_FORMAT_BC5_UNORM_BLOCK;
    case Format::BC6H_UFloat: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case Format::BC7_UNorm: return VK_FORMAT_BC7_UNORM_BLOCK;
    case Format::BC7_UNorm_sRGB: return VK_FORMAT_BC7_SRGB_BLOCK;
    case Format::D16_UNorm: return VK_FORMAT_D16_UNORM;
    case Format::D32_Float: return VK_FORMAT_D32_SFLOAT;
    }
    return VK_FORMAT_UNDEFINED;
}

bool IsDepth(Format format) { return GetFormatInfo(format).depth; }
VkImageAspectFlags AspectOf(Format format) { return IsDepth(format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }

// Depth is read in one layout whether or not it is also being tested, so descriptors need not know.
VkImageLayout ReadLayout(bool depth)
{
    return depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

struct Access
{
    VkPipelineStageFlags2 stages;
    VkAccessFlags2        access;
    VkImageLayout         layout;
};

Access ToVk(State state, bool depth)
{
    constexpr VkPipelineStageFlags2 k_shaders = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr VkPipelineStageFlags2 k_depthTests =
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkAccessFlags2 k_read = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    switch (state)
    {
    case State::Undefined: // see State: waits for every earlier use
        return { VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED };
    case State::ShaderRead: return { k_shaders, k_read, ReadLayout(depth) };
    case State::Storage: // ClearStorageBuffer happens in this state too
        return { VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                 VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_IMAGE_LAYOUT_GENERAL };
    case State::RenderTarget:
        return { VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    case State::DepthWrite:
        return { k_depthTests,
                 VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    case State::DepthRead:
        return { k_depthTests | k_shaders, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | k_read, ReadLayout(true) };
    case State::VertexIndex: // shaders read the geometry their rays hit through its address
        return { VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | k_shaders,
                 VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
                 VK_IMAGE_LAYOUT_UNDEFINED };
    case State::Indirect:
        return { VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED };
    case State::CopySource:
        return { VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    case State::CopyDest:
        return { VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL };
    case State::Present: // the present semaphore orders what follows
        return { VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR };
    }
    return {};
}

// What resources need to free themselves. Objects are destroyed once the submission that may
// still use them has finished.
struct Context
{
    VkDevice     device = VK_NULL_HANDLE;
    VmaAllocator allocator = VK_NULL_HANDLE;
    VkSemaphore  timeline = VK_NULL_HANDLE;
    uint64_t     submitted = 0; // the last value handed to the queue
    bool         alive = true;
    mutable bool lost = false; // for good: every call would fail
    bool         imgui = false;
    std::vector<std::pair<uint64_t, std::function<void()>>> garbage;
    std::vector<uint32_t> freeTextureIndices;
    std::map<std::pair<MemoryKind, std::string>, MemoryUse> memoryUses; // resources point into it
    std::array<uint64_t, k_memoryKinds> memoryKinds = {};
    PFN_vkSetDebugUtilsObjectNameEXT setName = nullptr;
    struct
    {
        PFN_vkCreateAccelerationStructureKHR                 create = nullptr; // null without ray tracing
        PFN_vkDestroyAccelerationStructureKHR                destroy = nullptr;
        PFN_vkGetAccelerationStructureBuildSizesKHR          sizes = nullptr;
        PFN_vkGetAccelerationStructureDeviceAddressKHR       address = nullptr;
        PFN_vkCmdBuildAccelerationStructuresKHR              build = nullptr;
        PFN_vkCmdWriteAccelerationStructuresPropertiesKHR    writeProperties = nullptr;
        PFN_vkCmdCopyAccelerationStructureKHR                copy = nullptr;
        VkDeviceSize                                         scratchAlignment = 1;
    } rays;

    // Check for the calls that find out that the GPU is gone, which is logged once.
    bool CheckDevice(VkResult result, const char* what) const
    {
        if (result != VK_ERROR_DEVICE_LOST)
            return Check(result, what);
        if (!std::exchange(lost, true))
            SE_LOG_ERROR("RHI Vulkan: the GPU stopped responding or was removed (%s)", what);
        return false;
    }

    void Retire(std::function<void()> destroy)
    {
        if (alive)
            garbage.emplace_back(submitted + 1, std::move(destroy)); // the commands being recorded may use it
    }

    // Counts a new allocation until Untrack.
    MemoryUse* Track(MemoryKind kind, const std::string& name, VmaAllocation allocation)
    {
        MemoryUse& use = memoryUses[{ kind, name }];
        use.kind = kind;
        use.name = name;
        const uint64_t bytes = SizeOf(allocation);
        use.bytes += bytes;
        ++use.count;
        memoryKinds[static_cast<size_t>(kind)] += bytes;
        return &use;
    }

    void Untrack(MemoryUse* use, VmaAllocation allocation)
    {
        if (!use)
            return;
        const uint64_t bytes = SizeOf(allocation);
        use->bytes -= bytes;
        --use->count;
        memoryKinds[static_cast<size_t>(use->kind)] -= bytes;
    }

    uint64_t SizeOf(VmaAllocation allocation) const
    {
        VmaAllocationInfo info = {};
        vmaGetAllocationInfo(allocator, allocation, &info);
        return info.size;
    }

    uint64_t Completed() const
    {
        uint64_t value = 0;
        vkGetSemaphoreCounterValue(device, timeline, &value);
        return value;
    }

    bool Wait(uint64_t value) const
    {
        VkSemaphoreWaitInfo wait = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
        wait.semaphoreCount = 1;
        wait.pSemaphores = &timeline;
        wait.pValues = &value;
        return CheckDevice(vkWaitSemaphores(device, &wait, UINT64_MAX), "waiting for the GPU");
    }

    void Collect(bool all = false)
    {
        const uint64_t completed = all ? UINT64_MAX : Completed();
        size_t kept = 0;
        for (size_t i = 0; i < garbage.size(); ++i)
            if (garbage[i].first <= completed)
                garbage[i].second();
            else if (kept++ != i)
                garbage[kept - 1] = std::move(garbage[i]);
        garbage.resize(kept);
    }

    void Name(VkObjectType type, uint64_t handle, const std::string& name) const
    {
        if (!setName || name.empty())
            return;
        VkDebugUtilsObjectNameInfoEXT info = { VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT };
        info.objectType = type;
        info.objectHandle = handle;
        info.pObjectName = name.c_str();
        setName(device, &info);
    }
};
using ContextPtr = std::shared_ptr<Context>;

template <class T>
uint64_t Handle(T handle) { return (uint64_t)handle; }

// --- Resources -------------------------------------------------------------------

class VulkanBuffer final : public Buffer
{
public:
    VulkanBuffer(const BufferDesc& desc, ContextPtr c) : Buffer(desc), context(std::move(c)) {}
    ~VulkanBuffer() override
    {
        context->Retire([c = context.get(), b = buffer, a = allocation, u = use] {
            c->Untrack(u, a);
            vmaDestroyBuffer(c->allocator, b, a);
        });
    }
    void* Native() const override { return (void*)buffer; }

    ContextPtr    context;
    VkBuffer      buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    MemoryUse*    use = nullptr;
    uint8_t*      mapped = nullptr; // host-visible buffers
};

class VulkanAccelerationStructure final : public AccelerationStructure
{
public:
    explicit VulkanAccelerationStructure(ContextPtr c) : context(std::move(c)) {}
    ~VulkanAccelerationStructure() override { Release(); }
    uint64_t Size() const override { return buffer ? buffer->Desc().size : 0; }

    // The GPU may go on using the old one.
    void Release()
    {
        if (handle)
            context->Retire([device = context->device, destroy = context->rays.destroy, h = handle] { destroy(device, h, nullptr); });
        handle = VK_NULL_HANDLE;
        buffer.reset();
    }

    ContextPtr                    context;
    std::string                   name;
    VkAccelerationStructureKHR    handle = VK_NULL_HANDLE;
    VkDeviceAddress               address = 0;
    std::shared_ptr<VulkanBuffer> buffer;
    std::shared_ptr<VulkanBuffer> scratch;      // scenes keep theirs
    uint32_t                      capacity = 0; // instances of a scene
};

VkDeviceAddress AddressOf(const Buffer& buffer)
{
    const auto& b = static_cast<const VulkanBuffer&>(buffer);
    VkBufferDeviceAddressInfo info = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
    info.buffer = b.buffer;
    return vkGetBufferDeviceAddress(b.context->device, &info);
}

enum class ViewUse : uint8_t { Sampled, Storage, Attachment };
using ViewKey = std::tuple<Format, ViewType, uint32_t, uint32_t, uint32_t, uint32_t, ViewUse>;

class VulkanTexture final : public Texture
{
public:
    VulkanTexture(const TextureDesc& desc, ContextPtr c) : Texture(desc), context(std::move(c)) {}
    ~VulkanTexture() override
    {
        context->Retire([c = context.get(), v = std::move(views), g = std::move(imguiSets),
                         n = std::move(indices), i = image, a = allocation, u = use] {
            for (const auto& [view, set] : g)
                if (c->imgui)
                    ImGui_ImplVulkan_RemoveTexture(set);
            for (const auto& [view, index] : n)
                if (index)
                    c->freeTextureIndices.push_back(index);
            for (const auto& [key, view] : v)
                vkDestroyImageView(c->device, view, nullptr);
            if (!a) // the swap chain owns it
                return;
            c->Untrack(u, a);
            vmaDestroyImage(c->allocator, i, a);
        });
    }
    void* Native() const override { return (void*)image; }

    ContextPtr    context;
    VkImage       image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    MemoryUse*    use = nullptr;
    std::map<ViewKey, VkImageView> views;
    std::map<VkImageView, VkDescriptorSet> imguiSets;
    std::map<VkImageView, uint32_t> indices; // in the bindless set
};

class VulkanSampler final : public Sampler
{
public:
    explicit VulkanSampler(ContextPtr c) : context(std::move(c)) {}
    ~VulkanSampler() override
    {
        context->Retire([device = context->device, s = sampler] { vkDestroySampler(device, s, nullptr); });
    }
    ContextPtr context;
    VkSampler  sampler = VK_NULL_HANDLE;
};

uint32_t LayersOf(const TextureView& view)
{
    return view.layerCount == k_all ? view.texture->Desc().layers - view.firstLayer : view.layerCount;
}

uint32_t MipsOf(const TextureView& view)
{
    return view.mipCount == k_all ? view.texture->Desc().mipLevels - view.firstMip : view.mipCount;
}

VkImageView GetView(const TextureView& view, ViewUse use)
{
    if (!view.texture)
        return VK_NULL_HANDLE;
    auto& texture = static_cast<VulkanTexture&>(*view.texture);
    const TextureDesc& td = texture.Desc();
    const Format format = view.format == Format::Unknown ? td.format : view.format;
    const uint32_t mips = use == ViewUse::Sampled ? MipsOf(view) : 1;
    VkImageView& cached = texture.views[{ format, view.type, view.firstMip, mips, view.firstLayer, LayersOf(view), use }];
    if (cached)
        return cached;
    if (use == ViewUse::Sampled && view.type == ViewType::Texture2D && td.layers != 1)
    {
        SE_LOG_ERROR("RHI: '%s' has %u layers; read it as Texture2DArray or Cube", td.name.c_str(), td.layers);
        return VK_NULL_HANDLE;
    }
    VkImageViewUsageCreateInfo usage = { VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
    usage.usage = use == ViewUse::Sampled ? VK_IMAGE_USAGE_SAMPLED_BIT
                : use == ViewUse::Storage ? VK_IMAGE_USAGE_STORAGE_BIT
                : IsDepth(format)         ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                          : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImageViewCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &usage };
    info.image = texture.image;
    info.viewType = view.type == ViewType::Cube             ? VK_IMAGE_VIEW_TYPE_CUBE
                  : view.type == ViewType::Texture2DArray   ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                            : VK_IMAGE_VIEW_TYPE_2D;
    if (use != ViewUse::Sampled)
        info.viewType = LayersOf(view) > 1 || view.type == ViewType::Texture2DArray ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                                                    : VK_IMAGE_VIEW_TYPE_2D;
    info.format = ToVk(format);
    info.subresourceRange = { AspectOf(format), view.firstMip, mips, view.firstLayer, LayersOf(view) };
    Check(vkCreateImageView(texture.context->device, &info, nullptr, &cached), "view of", td.name);
    return cached;
}

// --- Shaders ---------------------------------------------------------------------

class VulkanPipeline final : public Pipeline
{
public:
    explicit VulkanPipeline(ContextPtr c) : context(std::move(c)) {}
    ~VulkanPipeline() override { Release(); }

    void Release()
    {
        if (pipeline || layout || setLayout)
            context->Retire([device = context->device, p = pipeline, l = layout, s = setLayout] {
                vkDestroyPipeline(device, p, nullptr);
                vkDestroyPipelineLayout(device, l, nullptr);
                vkDestroyDescriptorSetLayout(device, s, nullptr);
            });
        pipeline = VK_NULL_HANDLE;
        layout = VK_NULL_HANDLE;
        setLayout = VK_NULL_HANDLE;
    }

    ContextPtr                          context;
    std::optional<GraphicsPipelineDesc> graphics; // kept to rebuild after a shader reload
    std::optional<ComputePipelineDesc>  compute;
    VkPipeline                          pipeline = VK_NULL_HANDLE;
    VkPipelineLayout                    layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout               setLayout = VK_NULL_HANDLE;
    bool                                bindless = false; // reads g_textures (set 1)
    std::vector<ShaderBinding>          bindings;
};

class VulkanReadback final : public Readback
{
public:
    const void* Data(bool wait) override
    {
        const Context& context = *buffer->context;
        if (!m_ready)
        {
            if (value > context.submitted)
                return nullptr; // not submitted yet
            if (wait && !context.Wait(value))
                return nullptr;
            if (!wait && context.Completed() < value)
                return nullptr;
            vmaInvalidateAllocation(context.allocator, buffer->allocation, 0, VK_WHOLE_SIZE);
            m_ready = true;
        }
        return buffer->mapped;
    }
    uint32_t RowPitch() const override { return rowPitch; }

    std::shared_ptr<VulkanBuffer> buffer;
    uint64_t value = 0;
    uint32_t rowPitch = 0;

private:
    bool m_ready = false;
};

// Everything the shaders can read, resolved to Vulkan objects; empty slots read as zero.
struct BoundSlots
{
    VkDescriptorBufferInfo constants[k_maxConstantSlots] = {};
    VkDescriptorImageInfo  textures[k_maxTextureSlots] = {};
    VkDescriptorBufferInfo buffers[k_maxTextureSlots] = {};
    VkSampler              samplers[k_maxSamplerSlots] = {};
    VkImageView            storageTextures[k_maxStorageSlots] = {};
    VkDescriptorBufferInfo storageBuffers[k_maxStorageSlots] = {};
    VkAccelerationStructureKHR rayScene = VK_NULL_HANDLE;
};

struct Page
{
    std::shared_ptr<VulkanBuffer> buffer;
    uint64_t                      used = 0;
};

struct Scope { size_t timing, begin, end; };

// What the CPU writes for one frame; reused when the GPU is done with it.
struct Frame
{
    VkCommandPool                 commandPool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer>  commandBuffers;
    size_t                        usedCommandBuffers = 0;
    std::vector<VkDescriptorPool> descriptorPools;
    size_t                        usedDescriptorPools = 0;
    std::vector<Page>             pages;
    size_t                        page = 0;
    VkQueryPool                   queries = VK_NULL_HANDLE;
    uint32_t                      stamps = 0;
    std::vector<Scope>            scopes;
    VkSemaphore                   acquired = VK_NULL_HANDLE;
    uint64_t                      submitted = 0;
};

class VulkanDevice;

class VulkanCommandList final : public CommandList
{
public:
    explicit VulkanCommandList(VulkanDevice& device) : m_device(device) {}

    void Barriers(const Barrier* barriers, uint32_t count) override;
    void BeginRenderPass(const RenderPassDesc& desc) override;
    void EndRenderPass() override;
    void SetViewport(const Viewport& viewport) override;
    void SetScissor(const Rect& rect) override;
    void SetPipeline(const PipelinePtr& pipeline) override;
    void SetPassBindings(const Bindings& bindings) override;
    void SetBindings(const Bindings& bindings) override;
    void SetVertexBuffer(uint32_t stream, const BufferSlice& slice) override;
    void SetIndexBuffer(const BufferSlice& slice, Format format) override;
    void Draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance) override;
    void DrawIndexed(uint32_t indices, uint32_t instances, uint32_t firstIndex, int32_t vertexOffset,
                     uint32_t firstInstance) override;
    void DrawIndexedIndirect(const BufferSlice& arguments) override;
    void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
    void BuildRayScene(AccelerationStructure& scene, const RayInstance* instances, uint32_t count) override;
    void ClearStorageBuffer(Buffer& buffer, uint32_t value) override;
    void CopyBuffer(Buffer& dst, uint64_t dstOffset, const BufferSlice& src) override;
    void CopyTexture(Texture& dst, Texture& src) override;
    void CopyTextureRegion(Texture& dst, uint32_t dstMip, uint32_t dstLayer, uint32_t dstX, uint32_t dstY, Texture& src,
                           uint32_t srcMip, uint32_t srcLayer, const Rect& srcRect) override;
    void GenerateMips(Texture& texture, State before) override;
    ReadbackPtr ReadTexture(Texture& texture, uint32_t mip, uint32_t layer) override;
    ReadbackPtr ReadBuffer(const BufferSlice& slice) override;
    void BeginScope(const char* name) override;
    void EndScope() override;
    void* Native() override;
    void InvalidateState() override;

private:
    void Unbind();
    bool BindForDraw(); // false when out of memory (logged): the draw must not happen
    void SetMissing(uint32_t bit, bool missing) { m_missing = missing ? m_missing | bit : m_missing & ~bit; }
    static void Resolve(const Bindings& bindings, BoundSlots& slots);

    VulkanDevice&                   m_device;
    std::shared_ptr<VulkanPipeline> m_pipeline;
    BoundSlots                      m_pass, m_bound;
    bool                            m_dirty = true;
    uint32_t                        m_missing = 0; // vertex streams and index buffer that memory did not suffice for
};

// --- Device ----------------------------------------------------------------------

class VulkanDevice final : public Device
{
public:
    VulkanDevice() : m_commands(*this), m_context(std::make_shared<Context>()) {}
    ~VulkanDevice() override;

    bool Init(const DeviceDesc& desc);

    BufferPtr   CreateBuffer(const BufferDesc& desc, const void* data) override;
    TexturePtr  CreateTexture(const TextureDesc& desc, const std::vector<TextureData>& data) override;
    SamplerPtr  CreateSampler(const SamplerDesc& desc) override;
    PipelinePtr CreatePipeline(const GraphicsPipelineDesc& desc) override { return Create(desc); }
    PipelinePtr CreatePipeline(const ComputePipelineDesc& desc) override { return Create(desc); }
    void        PollShaderReload(float deltaTime) override;
    BufferSlice Upload(const void* data, uint64_t size, Usage usage) override;
    bool FillBuffer(Buffer& buffer, uint64_t offset, const void* data, uint64_t size) override;
    uint32_t MaxDrawsPerCall() const { return m_properties.limits.maxDrawIndirectCount; }
    void WhenGpuIsDone(std::function<void()> action) override { m_context->Retire(std::move(action)); }
    GeometryPool& Geometries() override { return *m_geometries; }
    bool RayTracing() const override { return m_context->rays.create != nullptr; }
    AccelerationStructurePtr CreateRayMesh(const std::vector<RayTriangles>& parts, const std::string& name) override;
    AccelerationStructurePtr CreateRayScene(const std::string& name) override;
    uint64_t Address(const BufferSlice& slice) override { return AddressOf(*slice.buffer) + slice.offset; }
    CommandList& Commands() override { return m_commands; }
    void        Submit() override { Flush(false); }
    bool        BeginFrame() override;
    void        EndFrame(bool vsync) override;
    Texture*    BackBuffer() override { return m_inFrame ? m_backBuffer.get() : nullptr; }
    Format      BackBufferFormat() const override { return m_format; }
    void        Resize(uint32_t width, uint32_t height) override
    {
        m_width = width;
        m_height = height;
        m_recreate = true;
    }
    bool        IsLost() const override { return m_context->lost; }
    bool        SetFrameGeneration(bool enabled) override;
    void        GenerateFrame(const GenerateFrameDesc& desc) override;
    void        WaitIdle() override;
    int         ValidationMessages() override { return m_messenger ? m_messageCount.load() : -1; }
    const std::vector<ScopeTiming>& GpuTimings() const override { return m_timings; }
    float GpuFrameMs() const override { return m_frameMs; }
    MemoryStats Memory() override;
    std::vector<MemoryUse> MemoryUses() const override;
    std::string AdapterName() const override { return m_adapterName; }
    uint64_t    AdapterLuid() const override { return m_adapterLuid; }
    bool        InitImGui(ImGuiContext* context) override;
    void        ShutdownImGui() override;
    void        BeginImGuiFrame() override { ImGui_ImplVulkan_NewFrame(); }
    void        DrawImGui() override;
    uint64_t    ImGuiTexture(const TextureView& view) override;
    void*       Native() override { return &m_native; }

    // For the command list.
    VkCommandBuffer Main() { Begin(); return m_main; }
    VkDescriptorSet AllocateSet(VkDescriptorSetLayout layout);
    VkDescriptorSet TextureSet() const { return m_textureSet; }
    uint32_t TextureIndex(const TextureView& view) override;
    std::shared_ptr<VulkanBuffer> CreateHostBuffer(uint64_t size, bool readback);
    const ContextPtr& GetContext() const { return m_context; }
    bool Allocate(VulkanAccelerationStructure& structure, VkAccelerationStructureTypeKHR type, uint64_t size);
    std::shared_ptr<VulkanBuffer> CreateScratch(uint64_t size);
    VkSampler DefaultSampler() const { return m_defaultSampler; }
    size_t Stamp();
    size_t OpenScope(const char* name);
    void   CloseScope();
    PFN_vkCmdBeginDebugUtilsLabelEXT beginLabel = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT   endLabel = nullptr;

private:
    // A compiled shader and the files it came from.
    struct CachedShader
    {
        SpirvShader code;
        std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> sources;
        ShaderDesc  desc;
        ShaderStage stage = ShaderStage::Vertex;
        bool        reloaded = false; // during a poll: its pipelines need rebuilding
        bool        failed = false;   // the last edit did not compile

        void Watch()
        {
            sources.clear();
            for (const auto& file : code.sources)
            {
                std::error_code ec;
                sources.emplace_back(file, std::filesystem::last_write_time(file, ec));
            }
        }

        // Also moves the stamps on, so a broken edit is reported once.
        bool Changed()
        {
            bool changed = false;
            for (auto& [file, stamp] : sources)
            {
                std::error_code ec;
                const auto now = std::filesystem::last_write_time(file, ec);
                if (!ec && now != stamp)
                {
                    stamp = now;
                    changed = true;
                }
            }
            return changed;
        }
    };

    bool CreateInstance(const DeviceDesc& desc);
    bool PickAdapter();
    bool CreateLogicalDevice(const DeviceDesc& desc);
    bool CreateFrames();
    void LoadPipelineCache(const std::filesystem::path& directory);
    void SavePipelineCache();
    void Begin();
    bool Flush(bool present);
    bool CreateBackBuffer(uint32_t width, uint32_t height);
    bool PickFormat();
    void NextFrame();
    void ShrinkRayMeshes();
    void BuildRayMeshes();
    void CollectTimings(Frame& frame);
    bool CreateSwapchain();
    void DestroySwapchain();
    bool AcquireImage();
    VkCommandBuffer NextCommandBuffer();
    static VKAPI_ATTR VkBool32 VKAPI_CALL OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                                    const VkDebugUtilsMessengerCallbackDataEXT* data, void* user);

    static std::string KeyOf(const ShaderDesc& shader, ShaderStage stage)
    {
        std::vector<std::pair<std::string, std::string>> defines = shader.defines;
        std::sort(defines.begin(), defines.end());
        constexpr const char* k_stages[] = { "vertex", "pixel", "compute" };
        std::string key = shader.path + "@" + shader.entry + "|" + k_stages[static_cast<size_t>(stage)];
        for (const auto& [name, value] : defines)
            key += "|" + name + "=" + value;
        return key;
    }
    bool HasFailed(const ShaderDesc& shader, ShaderStage stage) const
    {
        const auto cached = m_shaders.find(KeyOf(shader, stage));
        return cached != m_shaders.end() && cached->second.failed;
    }
    bool IsReloaded(const ShaderDesc& shader, ShaderStage stage) const
    {
        const auto cached = m_shaders.find(KeyOf(shader, stage));
        return cached != m_shaders.end() && cached->second.reloaded;
    }
    static std::vector<ShaderDefine> Defines(const ShaderDesc& shader)
    {
        std::vector<ShaderDefine> defines;
        for (const auto& [name, value] : shader.defines)
            defines.push_back({ name, value });
        return defines;
    }
    const SpirvShader* Compile(const ShaderDesc& shader, ShaderStage stage);
    VkShaderModule CreateModule(const SpirvShader& shader);
    void WriteTexture(uint32_t index, VkImageView view);
    bool CreateLayout(VulkanPipeline& pipeline, std::initializer_list<const SpirvShader*> shaders, VkShaderStageFlags stages);
    bool Build(const GraphicsPipelineDesc& desc, VulkanPipeline& target);
    bool Build(const ComputePipelineDesc& desc, VulkanPipeline& target);

    template <class Desc>
    PipelinePtr Create(const Desc& desc)
    {
        auto pipeline = std::make_shared<VulkanPipeline>(m_context);
        if (!Build(desc, *pipeline))
            return nullptr;
        m_pipelines.push_back(pipeline);
        return pipeline;
    }

    struct RayBuild
    {
        std::shared_ptr<VulkanAccelerationStructure>          mesh; // recorded commands may use it when nobody else does
        std::vector<VkAccelerationStructureGeometryKHR>       parts;
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
        uint64_t                                              scratch = 0;
    };
    // Meshes whose compacted sizes the GPU writes to `sizes`.
    struct RayShrink
    {
        std::vector<std::weak_ptr<VulkanAccelerationStructure>> meshes;
        VkQueryPool                                             sizes = VK_NULL_HANDLE;
        uint64_t                                                submitted = 0;
    };

    VulkanCommandList        m_commands;
    ContextPtr               m_context;
    std::vector<RayBuild>    m_rayBuilds; // recorded with the next submission
    std::vector<RayShrink>   m_rayShrinks;
    std::shared_ptr<VulkanBuffer> m_zeros; // k_uploadPageSize, for uploads without memory
    bool                          m_uploadsFailed = false; // this frame
    std::shared_ptr<VulkanBuffer> m_rayScratch; // for m_rayBuilds
    VkInstance               m_instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
    std::atomic<int>         m_messageCount = 0; // AMD's frame generation calls Vulkan from its own threads
    VkPhysicalDevice         m_physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties m_properties = {};
    uint32_t                 m_queueFamily = 0;
    uint32_t                 m_queueCount = 1; // made of that family
    VkQueue                  m_queue = VK_NULL_HANDLE;
    VulkanNative             m_native;
    std::string              m_adapterName;
    uint64_t                 m_adapterLuid = 0;
    VkSampler                m_defaultSampler = VK_NULL_HANDLE;
    // Every texture a material uses, written once and bound with each pipeline that reads it.
    VkDescriptorPool         m_texturePool = VK_NULL_HANDLE;
    VkDescriptorSetLayout    m_textureLayout = VK_NULL_HANDLE;
    VkDescriptorSet          m_textureSet = VK_NULL_HANDLE;
    uint32_t                 m_textureCount = 1; // index 0 stays empty
    std::map<std::tuple<Filter, Filter, AddressMode, AddressMode, uint32_t, float, float, bool, Compare, bool>,
             std::weak_ptr<Sampler>> m_samplers;

    std::unique_ptr<GeometryPool> m_geometries = std::make_unique<GeometryPool>(*this);
    Frame                    m_frames[k_framesInFlight];
    uint32_t                 m_frame = 0;
    VkCommandBuffer          m_setup = VK_NULL_HANDLE; // uploads, run before m_main
    VkCommandBuffer          m_main = VK_NULL_HANDLE;
    bool                     m_inFrame = false;

    SDL_Window*              m_window = nullptr;
    bool                     m_offscreen = false;
    VkSurfaceKHR             m_surface = VK_NULL_HANDLE;
    VkSwapchainKHR           m_swapchain = VK_NULL_HANDLE; // m_generation's while that exists
    std::unique_ptr<FrameGeneration> m_generation;
    bool                     m_generate = false;       // wanted
    bool                     m_generateFailed = false; // until it is asked for again
    TexturePtr               m_scene;                  // for m_generation: the frame without its user interface
    Format                   m_format = Format::RGBA8_UNorm;
    std::vector<std::shared_ptr<VulkanTexture>> m_images; // the swap chain's
    // Frames are drawn here and copied to m_images when done: under load the desktop still shows
    // an image after handing it back, so half-drawn frames would flicker on the screen.
    TexturePtr               m_backBuffer;
    uint32_t                 m_width = 0, m_height = 0; // of a back buffer made without a swap chain
    std::vector<VkSemaphore> m_rendered; // per image: presentation waits for it
    uint32_t                 m_image = 0;
    bool                     m_presenting = false;   // this frame has an image to show
    bool                     m_waitForImage = false; // the next submission waits for the acquired image
    bool                     m_recreate = false;
    bool                     m_surfaceFailed = false;
    bool                     m_vsync = true;

    std::unique_ptr<SpirvCompiler>             m_compiler;
    VkPipelineCache                            m_pipelineCache = VK_NULL_HANDLE;
    std::filesystem::path                      m_pipelineCacheFile; // empty = not kept
    uint64_t                                   m_loadedCacheHash = 0;
    std::map<std::string, CachedShader>        m_shaders;
    std::vector<std::weak_ptr<VulkanPipeline>> m_pipelines;
    float                                      m_reloadTimer = 0.0f;

    std::vector<ScopeTiming> m_timings;
    bool                     m_memoryBudget = false; // the driver reports what the process uses
    uint32_t                 m_memoryQueries = 0;
    std::vector<bool>        m_sampled; // per timing
    std::vector<float>       m_sums;
    std::vector<uint64_t>    m_ticks;
    std::vector<size_t>      m_openScopes;
    float                    m_frameMs = 0.0f;
    bool                     m_haveSample = false;
};

// --- Command list ----------------------------------------------------------------

VkBuffer Raw(const Buffer& buffer) { return static_cast<const VulkanBuffer&>(buffer).buffer; }
VkImage Raw(const Texture& texture) { return static_cast<const VulkanTexture&>(texture).image; }

VkImageMemoryBarrier2 ImageBarrier(Texture& texture, const Access& from, const Access& to, uint32_t mip, uint32_t mips,
                                   uint32_t layer, uint32_t layers)
{
    VkImageMemoryBarrier2 b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    b.srcStageMask = from.stages;
    b.srcAccessMask = from.access;
    b.dstStageMask = to.stages;
    b.dstAccessMask = to.access;
    b.oldLayout = from.layout;
    b.newLayout = to.layout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = Raw(texture);
    b.subresourceRange = { AspectOf(texture.Desc().format), mip, mips, layer, layers };
    return b;
}

void RecordBarriers(VkCommandBuffer commands, const std::vector<VkImageMemoryBarrier2>& images,
               const VkMemoryBarrier2* memory = nullptr)
{
    VkDependencyInfo info = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    info.imageMemoryBarrierCount = static_cast<uint32_t>(images.size());
    info.pImageMemoryBarriers = images.data();
    info.memoryBarrierCount = memory ? 1 : 0;
    info.pMemoryBarriers = memory;
    vkCmdPipelineBarrier2(commands, &info);
}

void VulkanCommandList::Barriers(const Barrier* barriers, uint32_t count)
{
    Unbind();
    std::vector<VkImageMemoryBarrier2> images;
    VkMemoryBarrier2 memory = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    for (uint32_t i = 0; i < count; ++i)
    {
        const Barrier& b = barriers[i];
        const bool depth = b.texture && IsDepth(b.texture->Desc().format);
        const Access from = ToVk(b.before, depth), to = ToVk(b.after, depth);
        if (b.texture)
            images.push_back(ImageBarrier(*b.texture, from, to, b.firstMip, b.mipCount == k_all ? VK_REMAINING_MIP_LEVELS : b.mipCount,
                                          b.firstLayer, b.layerCount == k_all ? VK_REMAINING_ARRAY_LAYERS : b.layerCount));
        else if (b.buffer) // drivers treat buffer barriers as global ones anyway
        {
            memory.srcStageMask |= from.stages;
            memory.srcAccessMask |= from.access;
            memory.dstStageMask |= to.stages;
            memory.dstAccessMask |= to.access;
        }
    }
    RecordBarriers(m_device.Main(), images, memory.srcStageMask ? &memory : nullptr);
}

void VulkanCommandList::BeginRenderPass(const RenderPassDesc& desc)
{
    Unbind();
    const auto load = [](LoadOp op) {
        return op == LoadOp::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
             : op == LoadOp::Load  ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    };
    VkRenderingAttachmentInfo colors[k_maxColorTargets] = { { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO } };
    VkRenderingAttachmentInfo depth = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    const TextureView* sized = desc.depth.view.texture ? &desc.depth.view : nullptr;
    for (uint32_t i = 0; i < desc.colors.Count(); ++i)
    {
        const ColorAttachment& color = desc.colors[i];
        colors[i] = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        colors[i].imageView = GetView(color.view, ViewUse::Attachment);
        colors[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colors[i].loadOp = load(color.load);
        colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        std::memcpy(colors[i].clearValue.color.float32, color.clear, sizeof(color.clear));
        sized = &color.view;
    }
    if (desc.depth.view.texture)
    {
        depth.imageView = GetView(desc.depth.view, ViewUse::Attachment);
        depth.imageLayout = desc.depth.readOnly ? ReadLayout(true) : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth.loadOp = load(desc.depth.load);
        depth.storeOp = desc.depth.readOnly                    ? VK_ATTACHMENT_STORE_OP_NONE
                      : desc.depth.store == StoreOp::Discard ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                                               : VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil.depth = desc.depth.clear;
    }
    if (!sized)
        return;
    const TextureDesc& target = sized->texture->Desc();
    const uint32_t width = (std::max)(target.width >> sized->firstMip, 1u);
    const uint32_t height = (std::max)(target.height >> sized->firstMip, 1u);
    VkRenderingInfo info = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    info.renderArea.extent = { width, height };
    info.layerCount = 1;
    info.colorAttachmentCount = (std::max)(desc.colors.Count(), 1u); // as in the pipelines
    info.pColorAttachments = colors;
    info.pDepthAttachment = desc.depth.view.texture ? &depth : nullptr;
    vkCmdBeginRendering(m_device.Main(), &info);
    SetViewport({ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f });
    SetScissor({ 0, 0, width, height });
}

void VulkanCommandList::EndRenderPass()
{
    vkCmdEndRendering(m_device.Main());
    Unbind();
}

// Upside down, so clip space points up.
void VulkanCommandList::SetViewport(const Viewport& v)
{
    const VkViewport viewport = { v.x, v.y + v.height, v.width, -v.height, v.minDepth, v.maxDepth };
    vkCmdSetViewport(m_device.Main(), 0, 1, &viewport);
}

void VulkanCommandList::SetScissor(const Rect& r)
{
    const VkRect2D rect = { { r.x, r.y }, { r.width, r.height } };
    vkCmdSetScissor(m_device.Main(), 0, 1, &rect);
}

void VulkanCommandList::SetPipeline(const PipelinePtr& pipeline)
{
    m_pipeline = std::static_pointer_cast<VulkanPipeline>(pipeline);
    vkCmdBindPipeline(m_device.Main(), m_pipeline->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS,
                      m_pipeline->pipeline);
    m_dirty = true; // its set layout differs
}

void VulkanCommandList::Resolve(const Bindings& bindings, BoundSlots& slots)
{
    const auto range = [](const BufferSlice& slice) {
        return slice.buffer ? VkDescriptorBufferInfo{ Raw(*slice.buffer), slice.offset, slice.size } : VkDescriptorBufferInfo{};
    };
    const auto fits = [](uint32_t slot, uint32_t count) {
        assert(slot < count);
        return slot < count;
    };
    for (const auto& b : bindings.constants)
        if (fits(b.slot, k_maxConstantSlots))
            slots.constants[b.slot] = range(b.slice);
    for (const auto& b : bindings.textures)
    {
        if (!fits(b.slot, k_maxTextureSlots))
            continue;
        slots.buffers[b.slot] = {};
        slots.textures[b.slot] = { VK_NULL_HANDLE, GetView(b.view, ViewUse::Sampled),
                                   ReadLayout(b.view.texture && IsDepth(b.view.texture->Desc().format)) };
    }
    for (const auto& b : bindings.buffers)
    {
        if (!fits(b.slot, k_maxTextureSlots))
            continue;
        slots.textures[b.slot] = {};
        slots.buffers[b.slot] = range(b.slice);
    }
    for (const auto& b : bindings.samplers)
        if (fits(b.slot, k_maxSamplerSlots))
            slots.samplers[b.slot] = b.sampler ? static_cast<VulkanSampler&>(*b.sampler).sampler : VK_NULL_HANDLE;
    for (const auto& b : bindings.storageTextures)
        if (fits(b.slot, k_maxStorageSlots))
            slots.storageTextures[b.slot] = GetView(b.view, ViewUse::Storage);
    for (const auto& b : bindings.storageBuffers)
        if (fits(b.slot, k_maxStorageSlots))
            slots.storageBuffers[b.slot] = range(b.slice);
    if (bindings.rayScene)
        slots.rayScene = static_cast<const VulkanAccelerationStructure*>(bindings.rayScene)->handle;
}

void VulkanCommandList::SetPassBindings(const Bindings& bindings)
{
    m_pass = {};
    Resolve(bindings, m_pass);
    m_bound = m_pass;
    m_dirty = true;
}

void VulkanCommandList::SetBindings(const Bindings& bindings)
{
    m_bound = m_pass;
    Resolve(bindings, m_bound);
    m_dirty = true;
}

// Writes what the pipeline's shaders declare into a fresh descriptor set.
bool VulkanCommandList::BindForDraw()
{
    if (m_missing && m_pipeline && !m_pipeline->compute)
        return false;
    if (!m_dirty || !m_pipeline)
        return true;
    if (m_pipeline->bindings.empty() && !m_pipeline->bindless)
    {
        m_dirty = false;
        return true;
    }
    const VkDescriptorSet set = m_device.AllocateSet(m_pipeline->setLayout);
    if (!set)
        return false;
    m_dirty = false;
    constexpr size_t k_most = k_maxConstantSlots + k_maxTextureSlots + k_maxSamplerSlots + k_maxStorageSlots;
    VkWriteDescriptorSet writes[k_most];
    VkDescriptorImageInfo images[k_maxSamplerSlots + k_maxStorageSlots];
    VkWriteDescriptorSetAccelerationStructureKHR rayScene = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR };
    rayScene.accelerationStructureCount = 1;
    rayScene.pAccelerationStructures = &m_bound.rayScene;
    uint32_t count = 0, usedImages = 0;
    for (const ShaderBinding& b : m_pipeline->bindings)
    {
        VkWriteDescriptorSet& write = writes[count++];
        write = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        write.dstSet = set;
        write.dstBinding = b.binding;
        write.descriptorCount = 1;
        write.descriptorType = b.type;
        const auto buffer = [&](VkDescriptorBufferInfo& info) {
            if (!info.buffer)
                info = { VK_NULL_HANDLE, 0, VK_WHOLE_SIZE }; // a null descriptor
            write.pBufferInfo = &info;
        };
        if (b.binding >= k_vulkanUavShift)
        {
            const uint32_t slot = b.binding - k_vulkanUavShift;
            if (b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                buffer(m_bound.storageBuffers[slot]);
            else
            {
                images[usedImages] = { VK_NULL_HANDLE, m_bound.storageTextures[slot], VK_IMAGE_LAYOUT_GENERAL };
                write.pImageInfo = &images[usedImages++];
            }
        }
        else if (b.binding >= k_vulkanSamplerShift)
        {
            const VkSampler sampler = m_bound.samplers[b.binding - k_vulkanSamplerShift];
            images[usedImages] = { sampler ? sampler : m_device.DefaultSampler(), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
            write.pImageInfo = &images[usedImages++];
        }
        else if (b.binding >= k_vulkanSrvShift)
        {
            const uint32_t slot = b.binding - k_vulkanSrvShift;
            if (b.type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)
                write.pNext = &rayScene;
            else if (b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                buffer(m_bound.buffers[slot]);
            else
                write.pImageInfo = &m_bound.textures[slot];
        }
        else
            buffer(m_bound.constants[b.binding - k_vulkanCbvShift]);
    }
    vkUpdateDescriptorSets(m_device.GetContext()->device, count, writes, 0, nullptr);
    const VkDescriptorSet sets[] = { set, m_device.TextureSet() };
    vkCmdBindDescriptorSets(m_device.Main(),
                            m_pipeline->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS,
                            m_pipeline->layout, 0, m_pipeline->bindless ? 2 : 1, sets, 0, nullptr);
    return true;
}

constexpr uint32_t k_indexBit = 1u << 31;

void VulkanCommandList::SetVertexBuffer(uint32_t stream, const BufferSlice& slice)
{
    SetMissing(1u << stream, !slice.buffer);
    if (!slice.buffer)
        return;
    const VkBuffer buffer = Raw(*slice.buffer);
    vkCmdBindVertexBuffers(m_device.Main(), stream, 1, &buffer, &slice.offset);
}

void VulkanCommandList::SetIndexBuffer(const BufferSlice& slice, Format format)
{
    SetMissing(k_indexBit, !slice.buffer);
    if (!slice.buffer)
        return;
    vkCmdBindIndexBuffer(m_device.Main(), Raw(*slice.buffer), slice.offset,
                         format == Format::R16_UInt ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
}

void VulkanCommandList::Draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance)
{
    if (BindForDraw())
        vkCmdDraw(m_device.Main(), vertices, instances, firstVertex, firstInstance);
}

void VulkanCommandList::DrawIndexed(uint32_t indices, uint32_t instances, uint32_t firstIndex, int32_t vertexOffset,
                                    uint32_t firstInstance)
{
    if (BindForDraw())
        vkCmdDrawIndexed(m_device.Main(), indices, instances, firstIndex, vertexOffset, firstInstance);
}

void VulkanCommandList::DrawIndexedIndirect(const BufferSlice& arguments)
{
    static_assert(sizeof(DrawArguments) == sizeof(VkDrawIndexedIndirectCommand));
    if (!arguments.buffer || !BindForDraw())
        return;
    uint32_t left = static_cast<uint32_t>(arguments.size / sizeof(DrawArguments));
    for (uint64_t offset = arguments.offset; left > 0;)
    {
        const uint32_t draws = (std::min)(left, m_device.MaxDrawsPerCall());
        vkCmdDrawIndexedIndirect(m_device.Main(), Raw(*arguments.buffer), offset, draws, sizeof(DrawArguments));
        offset += uint64_t(draws) * sizeof(DrawArguments);
        left -= draws;
    }
}

void VulkanCommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z)
{
    if (BindForDraw())
        vkCmdDispatch(m_device.Main(), x, y, z);
}

void VulkanCommandList::BuildRayScene(AccelerationStructure& scene, const RayInstance* instances, uint32_t count)
{
    static_assert(sizeof(RayInstance::transform) == sizeof(VkTransformMatrixKHR));
    Unbind();
    const auto& rays = m_device.GetContext()->rays;
    auto& target = static_cast<VulkanAccelerationStructure&>(scene);
    std::vector<VkAccelerationStructureInstanceKHR> records;
    records.reserve(count);
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* mesh = static_cast<const VulkanAccelerationStructure*>(instances[i].mesh);
        if (!mesh || !mesh->handle)
            continue;
        VkAccelerationStructureInstanceKHR& record = records.emplace_back();
        std::memcpy(&record.transform, instances[i].transform, sizeof(record.transform));
        record.instanceCustomIndex = instances[i].id;
        record.mask = instances[i].mask;
        record.instanceShaderBindingTableRecordOffset = 0;
        record.flags = 0;
        record.accelerationStructureReference = mesh->address;
    }
    count = static_cast<uint32_t>(records.size());

    VkAccelerationStructureGeometryKHR geometry = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
    geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geometry.geometry.instances = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR };
    VkAccelerationStructureBuildGeometryInfoKHR build = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
    build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount = 1;
    build.pGeometries = &geometry;
    if (!target.handle || count > target.capacity)
    {
        const uint32_t capacity = (std::max)(count + count / 2, 64u);
        VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
        rays.sizes(m_device.GetContext()->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &capacity, &sizes);
        target.Release();
        target.scratch = m_device.CreateScratch(sizes.buildScratchSize);
        if (!target.scratch || !m_device.Allocate(target, build.type, sizes.accelerationStructureSize))
        {
            target.Release();
            return;
        }
        target.capacity = capacity;
    }
    geometry.geometry.instances.data.deviceAddress = AddressOf(*target.scratch); // not read without instances
    if (count > 0)
    {
        const BufferSlice slice = m_device.Upload(records.data(), records.size() * sizeof(records[0]), Usage::RayTracing);
        if (!slice.buffer)
            count = 0;
        else
            geometry.geometry.instances.data.deviceAddress = AddressOf(*slice.buffer) + slice.offset;
    }
    build.dstAccelerationStructure = target.handle;
    build.scratchData.deviceAddress = AddressOf(*target.scratch);

    constexpr VkPipelineStageFlags2 k_shaders = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr VkPipelineStageFlags2 k_build = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    // The last trace, and the last build with its scratch memory, are over before this one starts.
    VkMemoryBarrier2 barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    barrier.srcStageMask = k_shaders | k_build;
    barrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    barrier.dstStageMask = k_build;
    barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    RecordBarriers(m_device.Main(), {}, &barrier);
    const VkAccelerationStructureBuildRangeInfoKHR range = { count, 0, 0, 0 };
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    rays.build(m_device.Main(), 1, &build, &ranges);
    barrier.srcStageMask = k_build;
    barrier.dstStageMask = k_shaders;
    barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    RecordBarriers(m_device.Main(), {}, &barrier);
}

void VulkanCommandList::ClearStorageBuffer(Buffer& buffer, uint32_t value)
{
    vkCmdFillBuffer(m_device.Main(), Raw(buffer), 0, VK_WHOLE_SIZE, value);
}

void VulkanCommandList::CopyBuffer(Buffer& dst, uint64_t dstOffset, const BufferSlice& src)
{
    if (!src.buffer)
        return;
    const VkBufferCopy region = { src.offset, dstOffset, src.size };
    vkCmdCopyBuffer(m_device.Main(), Raw(*src.buffer), Raw(dst), 1, &region);
}

void VulkanCommandList::CopyTexture(Texture& dst, Texture& src)
{
    const TextureDesc& desc = src.Desc();
    std::vector<VkImageCopy> regions;
    for (uint32_t mip = 0; mip < desc.mipLevels; ++mip)
    {
        VkImageCopy region = {};
        region.srcSubresource = region.dstSubresource = { AspectOf(desc.format), mip, 0, desc.layers };
        region.extent = { (std::max)(desc.width >> mip, 1u), (std::max)(desc.height >> mip, 1u), 1 };
        regions.push_back(region);
    }
    vkCmdCopyImage(m_device.Main(), Raw(src), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Raw(dst),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(regions.size()), regions.data());
}

void VulkanCommandList::CopyTextureRegion(Texture& dst, uint32_t dstMip, uint32_t dstLayer, uint32_t dstX, uint32_t dstY,
                                          Texture& src, uint32_t srcMip, uint32_t srcLayer, const Rect& r)
{
    VkImageCopy region = {};
    region.srcSubresource = { AspectOf(src.Desc().format), srcMip, srcLayer, 1 };
    region.srcOffset = { r.x, r.y, 0 };
    region.dstSubresource = { AspectOf(dst.Desc().format), dstMip, dstLayer, 1 };
    region.dstOffset = { static_cast<int32_t>(dstX), static_cast<int32_t>(dstY), 0 };
    region.extent = { r.width, r.height, 1 };
    vkCmdCopyImage(m_device.Main(), Raw(src), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Raw(dst),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

void VulkanCommandList::GenerateMips(Texture& texture, State before)
{
    Unbind();
    const TextureDesc& desc = texture.Desc();
    const VkCommandBuffer commands = m_device.Main();
    const Access source = ToVk(State::CopySource, false), dest = ToVk(State::CopyDest, false);
    std::vector<VkImageMemoryBarrier2> barriers;
    barriers.push_back(ImageBarrier(texture, ToVk(before, false), source, 0, 1, 0, desc.layers));
    if (desc.mipLevels > 1)
        barriers.push_back(ImageBarrier(texture, ToVk(State::Undefined, false), dest, 1, desc.mipLevels - 1, 0, desc.layers));
    RecordBarriers(commands, barriers);
    const auto extent = [&](uint32_t mip) {
        return VkOffset3D{ static_cast<int32_t>((std::max)(desc.width >> mip, 1u)),
                           static_cast<int32_t>((std::max)(desc.height >> mip, 1u)), 1 };
    };
    for (uint32_t mip = 1; mip < desc.mipLevels; ++mip)
    {
        VkImageBlit region = {};
        region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip - 1, 0, desc.layers };
        region.srcOffsets[1] = extent(mip - 1);
        region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, desc.layers };
        region.dstOffsets[1] = extent(mip);
        vkCmdBlitImage(commands, Raw(texture), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Raw(texture),
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_LINEAR);
        RecordBarriers(commands, { ImageBarrier(texture, dest, source, mip, 1, 0, desc.layers) });
    }
    RecordBarriers(commands, { ImageBarrier(texture, source, ToVk(State::ShaderRead, false), 0, desc.mipLevels, 0, desc.layers) });
}

void ToHost(VkCommandBuffer commands)
{
    VkMemoryBarrier2 memory = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    memory.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    memory.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    memory.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    RecordBarriers(commands, {}, &memory);
}

ReadbackPtr VulkanCommandList::ReadTexture(Texture& texture, uint32_t mip, uint32_t layer)
{
    const TextureDesc& desc = texture.Desc();
    const FormatInfo format = GetFormatInfo(desc.format);
    const uint32_t width = (std::max)(desc.width >> mip, 1u), height = (std::max)(desc.height >> mip, 1u);
    auto readback = std::make_shared<VulkanReadback>();
    readback->rowPitch = (width + format.blockSize - 1) / format.blockSize * format.blockBytes;
    const uint32_t rows = (height + format.blockSize - 1) / format.blockSize;
    readback->buffer = m_device.CreateHostBuffer(uint64_t(readback->rowPitch) * rows, /*readback=*/true);
    if (!readback->buffer)
        return nullptr;
    VkBufferImageCopy region = {};
    region.imageSubresource = { AspectOf(desc.format), mip, layer, 1 };
    region.imageExtent = { width, height, 1 };
    vkCmdCopyImageToBuffer(m_device.Main(), Raw(texture), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback->buffer->buffer, 1, &region);
    ToHost(m_device.Main());
    readback->value = m_device.GetContext()->submitted + 1;
    return readback;
}

ReadbackPtr VulkanCommandList::ReadBuffer(const BufferSlice& slice)
{
    auto readback = std::make_shared<VulkanReadback>();
    readback->buffer = m_device.CreateHostBuffer(slice.size, /*readback=*/true);
    if (!readback->buffer)
        return nullptr;
    const VkBufferCopy region = { slice.offset, 0, slice.size };
    vkCmdCopyBuffer(m_device.Main(), Raw(*slice.buffer), readback->buffer->buffer, 1, &region);
    ToHost(m_device.Main());
    readback->value = m_device.GetContext()->submitted + 1;
    return readback;
}

void VulkanCommandList::BeginScope(const char* name)
{
    m_device.OpenScope(name);
    if (!m_device.beginLabel)
        return;
    VkDebugUtilsLabelEXT label = { VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT };
    label.pLabelName = name;
    m_device.beginLabel(m_device.Main(), &label);
}

void VulkanCommandList::EndScope()
{
    m_device.CloseScope();
    if (m_device.endLabel)
        m_device.endLabel(m_device.Main());
}

void* VulkanCommandList::Native() { return m_device.Main(); }

void VulkanCommandList::InvalidateState()
{
    Unbind();
    m_pipeline.reset();
    m_missing = 0;
}

void VulkanCommandList::Unbind()
{
    m_pass = m_bound = {};
    m_dirty = true;
}

// --- Device: start and end -------------------------------------------------------

VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDevice::OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                                       const VkDebugUtilsMessengerCallbackDataEXT* data, void* user)
{
    // Passes without the normal and velocity targets still use the lit shader.
    if (data->pMessageIdName && std::strstr(data->pMessageIdName, "ShaderOutputNotConsumed"))
        return VK_FALSE;
    // Storage image formats inside AMD's FSR 4 shaders, whose variables are called rw_*.
    if (std::strstr(data->pMessage, "storage image descriptor") && std::strstr(data->pMessage, "variable \"rw_"))
        return VK_FALSE;
    ++static_cast<VulkanDevice*>(user)->m_messageCount;
    SE_LOG_WARN("Vulkan: %s", data->pMessage);
    std::fprintf(stderr, "Vulkan: %s\n", data->pMessage);
    return VK_FALSE;
}

bool VulkanDevice::Init(const DeviceDesc& desc)
{
    m_window = desc.offscreen ? nullptr : desc.window;
    m_offscreen = desc.offscreen;
    m_width = desc.width;
    m_height = desc.height;
    if (!CreateInstance(desc))
        return false;
    if (m_window && !SDL_Vulkan_CreateSurface(m_window, m_instance, nullptr, &m_surface))
    {
        SE_LOG_ERROR("RHI Vulkan: no surface for the window: %s", SDL_GetError());
        return false;
    }
    if (!PickAdapter() || !CreateLogicalDevice(desc) || !CreateFrames())
        return false;
    m_compiler = std::make_unique<SpirvCompiler>(desc.cacheDirectory);
    LoadPipelineCache(desc.cacheDirectory);
    if (m_offscreen)
        return CreateBackBuffer(desc.width, desc.height);
    // A window that starts without an area gets its swap chain later.
    return !m_window || (PickFormat() && (CreateSwapchain() || m_recreate));
}

bool VulkanDevice::CreateInstance(const DeviceDesc& desc)
{
    std::vector<const char*> extensions, layers;
    if (m_window)
    {
        uint32_t count = 0;
        const char* const* needed = SDL_Vulkan_GetInstanceExtensions(&count);
        extensions.assign(needed, needed + (needed ? count : 0));
    }
    if (m_offscreen)
        extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME); // the swap chain extension needs it
    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
    const bool debugUtils = std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& e) {
        return std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
    });
    if (debugUtils)
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    bool validation = false;
    if (desc.debug)
    {
#ifdef FOX_VULKAN_LAYER_PATH // the layer built with the engine's dependencies
        SDL_setenv_unsafe("VK_ADD_LAYER_PATH", FOX_VULKAN_LAYER_PATH, /*overwrite=*/0);
#endif
        vkEnumerateInstanceLayerProperties(&count, nullptr);
        std::vector<VkLayerProperties> properties(count);
        vkEnumerateInstanceLayerProperties(&count, properties.data());
        validation = debugUtils && std::any_of(properties.begin(), properties.end(), [](const VkLayerProperties& l) {
            return std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0;
        });
        if (validation)
            layers.push_back("VK_LAYER_KHRONOS_validation");
        else
            SE_LOG_WARN("RHI Vulkan: validation layer unavailable");
    }
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = app.pEngineName = "FoxEngine";
    app.apiVersion = VK_API_VERSION_1_3;
    const VkValidationFeatureEnableEXT enabled[] = { VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT };
    VkValidationFeaturesEXT features = { VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT };
    features.enabledValidationFeatureCount = static_cast<uint32_t>(std::size(enabled));
    features.pEnabledValidationFeatures = enabled;
    VkInstanceCreateInfo info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, validation ? &features : nullptr };
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    info.enabledLayerCount = static_cast<uint32_t>(layers.size());
    info.ppEnabledLayerNames = layers.data();
    if (!Check(vkCreateInstance(&info, nullptr, &m_instance), "creating the instance"))
        return false;
    if (validation)
    {
        VkDebugUtilsMessengerCreateInfoEXT messenger = { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
        messenger.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        messenger.pfnUserCallback = OnMessage;
        messenger.pUserData = this;
        const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
        create(m_instance, &messenger, nullptr, &m_messenger);
    }
    if (debugUtils)
    {
        m_context->setName = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
            vkGetInstanceProcAddr(m_instance, "vkSetDebugUtilsObjectNameEXT"));
        beginLabel = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
            vkGetInstanceProcAddr(m_instance, "vkCmdBeginDebugUtilsLabelEXT"));
        endLabel = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
            vkGetInstanceProcAddr(m_instance, "vkCmdEndDebugUtilsLabelEXT"));
    }
    return true;
}

// The first discrete GPU, else the first that can draw to the window.
bool VulkanDevice::PickAdapter()
{
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(m_instance, &count, devices.data());
    for (const VkPhysicalDevice device : devices)
    {
        VkPhysicalDeviceIDProperties id = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
        VkPhysicalDeviceProperties2 properties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
        vkGetPhysicalDeviceProperties2(device, &properties);
        if (properties.properties.apiVersion < VK_API_VERSION_1_3)
            continue;
        const bool discrete = properties.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        if (m_physical && (!discrete || m_properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU))
            continue;
        uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device, &families, nullptr);
        std::vector<VkQueueFamilyProperties> queues(families);
        vkGetPhysicalDeviceQueueFamilyProperties(device, &families, queues.data());
        for (uint32_t i = 0; i < families; ++i)
        {
            VkBool32 presents = VK_TRUE;
            if (m_surface)
                vkGetPhysicalDeviceSurfaceSupportKHR(device, i, m_surface, &presents);
            if (!(queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !(queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT) || !presents)
                continue;
            m_physical = device;
            m_properties = properties.properties;
            m_queueFamily = i;
            m_queueCount = m_surface ? (std::min)(queues[i].queueCount, FrameGeneration::k_queues) : 1;
            m_adapterName = m_properties.deviceName;
            m_adapterLuid = 0;
            if (id.deviceLUIDValid)
                std::memcpy(&m_adapterLuid, id.deviceLUID, sizeof(m_adapterLuid));
            break;
        }
    }
    if (!m_physical)
        SE_LOG_ERROR("RHI Vulkan: no Vulkan 1.3 graphics adapter");
    return m_physical != VK_NULL_HANDLE;
}

bool VulkanDevice::CreateLogicalDevice(const DeviceDesc& desc)
{
    const bool allowRayTracing = desc.rayTracing;
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(m_physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateDeviceExtensionProperties(m_physical, nullptr, &count, available.data());
    std::vector<const char*> extensions = { VK_EXT_ROBUSTNESS_2_EXTENSION_NAME };
    if (m_window || m_offscreen) // offscreen for State::Present's layout
        extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    const auto supports = [&](const char* name) {
        return std::any_of(available.begin(), available.end(),
                           [name](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
    };
    for (const char* name : extensions)
        if (!supports(name))
        {
            SE_LOG_ERROR("RHI Vulkan: %s lacks %s", m_adapterName.c_str(), name);
            return false;
        }

    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR };
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR matrices = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR };
    VkPhysicalDeviceRobustness2FeaturesEXT robustness = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
    VkPhysicalDeviceVulkan13Features v13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &robustness };
    VkPhysicalDeviceVulkan12Features v12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13 };
    VkPhysicalDeviceVulkan11Features v11 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &v12 };
    VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v11 };
    if (supports(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME))
        robustness.pNext = &derivatives;
    if (supports(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME))
    {
        matrices.pNext = robustness.pNext;
        robustness.pNext = &matrices;
    }
    VkPhysicalDeviceAccelerationStructureFeaturesKHR structures = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
    VkPhysicalDeviceRayQueryFeaturesKHR rayQueries = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, &structures };
    bool rayTracing = allowRayTracing && supports(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
                      supports(VK_KHR_RAY_QUERY_EXTENSION_NAME) && supports(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    if (rayTracing)
    {
        structures.pNext = robustness.pNext;
        robustness.pNext = &rayQueries;
    }
    vkGetPhysicalDeviceFeatures2(m_physical, &features);
    rayTracing = rayTracing && structures.accelerationStructure && rayQueries.rayQuery && v12.bufferDeviceAddress &&
                 features.features.shaderInt64 && v12.shaderSampledImageArrayNonUniformIndexing &&
                 features.features.shaderStorageImageReadWithoutFormat && features.features.shaderStorageImageWriteWithoutFormat;
    const std::pair<VkBool32, const char*> needed[] = {
        { robustness.nullDescriptor, "nullDescriptor" },              // empty slots
        { robustness.robustBufferAccess2, "robustBufferAccess2" },    // reads past the end are zero
        { features.features.robustBufferAccess, "robustBufferAccess" },
        { v13.dynamicRendering, "dynamicRendering" },
        { v13.synchronization2, "synchronization2" },
        { v13.shaderDemoteToHelperInvocation, "shaderDemoteToHelperInvocation" }, // clip()
        { v12.timelineSemaphore, "timelineSemaphore" },
        { v12.scalarBlockLayout, "scalarBlockLayout" },
        { v12.hostQueryReset, "hostQueryReset" },
        { v12.descriptorIndexing, "descriptorIndexing" },             // the bindless textures; also guarantees their number
        { v12.runtimeDescriptorArray, "runtimeDescriptorArray" },
        { v12.descriptorBindingPartiallyBound, "descriptorBindingPartiallyBound" },
        { v12.descriptorBindingSampledImageUpdateAfterBind, "descriptorBindingSampledImageUpdateAfterBind" },
        { v12.descriptorBindingUpdateUnusedWhilePending, "descriptorBindingUpdateUnusedWhilePending" },
        { features.features.shaderSampledImageArrayDynamicIndexing, "shaderSampledImageArrayDynamicIndexing" },
        { features.features.multiDrawIndirect, "multiDrawIndirect" },
        { features.features.drawIndirectFirstInstance, "drawIndirectFirstInstance" },
        { v11.shaderDrawParameters, "shaderDrawParameters" },
        { features.features.depthClamp, "depthClamp" },
        { features.features.depthBiasClamp, "depthBiasClamp" },
        { features.features.fillModeNonSolid, "fillModeNonSolid" },
        { features.features.independentBlend, "independentBlend" },
        { features.features.samplerAnisotropy, "samplerAnisotropy" },
        { features.features.textureCompressionBC, "textureCompressionBC" },
        { features.features.shaderStorageImageExtendedFormats, "shaderStorageImageExtendedFormats" },
    };
    for (const auto& [supported, name] : needed)
        if (!supported)
        {
            SE_LOG_ERROR("RHI Vulkan: %s does not support %s", m_adapterName.c_str(), name);
            return false;
        }

    // FSR's libraries take for granted that whatever the GPU supports of these is enabled.
    const VkPhysicalDeviceVulkan12Features has12 = v12;
    const VkPhysicalDeviceVulkan13Features has13 = v13;
    const VkPhysicalDeviceVulkan11Features has11 = v11;
    VkPhysicalDeviceFeatures2 enable = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    enable.features.shaderInt16 = features.features.shaderInt16;
    enable.features.shaderStorageImageReadWithoutFormat = features.features.shaderStorageImageReadWithoutFormat;
    enable.features.shaderStorageImageWriteWithoutFormat = features.features.shaderStorageImageWriteWithoutFormat;
    enable.features.robustBufferAccess = enable.features.depthClamp = enable.features.depthBiasClamp = VK_TRUE;
    enable.features.fillModeNonSolid = enable.features.independentBlend = enable.features.samplerAnisotropy = VK_TRUE;
    enable.features.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
    enable.features.multiDrawIndirect = enable.features.drawIndirectFirstInstance = VK_TRUE;
    enable.features.textureCompressionBC = enable.features.shaderStorageImageExtendedFormats = VK_TRUE;
    robustness = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, &enable };
    robustness.nullDescriptor = robustness.robustBufferAccess2 = VK_TRUE;
    v13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &robustness };
    v13.dynamicRendering = v13.synchronization2 = v13.shaderDemoteToHelperInvocation = VK_TRUE;
    v13.subgroupSizeControl = has13.subgroupSizeControl;
    v13.computeFullSubgroups = has13.computeFullSubgroups;
    v13.shaderIntegerDotProduct = has13.shaderIntegerDotProduct;
    v12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13 };
    v12.timelineSemaphore = v12.scalarBlockLayout = v12.hostQueryReset = VK_TRUE;
    v12.shaderFloat16 = has12.shaderFloat16;
    v12.shaderInt8 = has12.shaderInt8;
    v12.storageBuffer8BitAccess = has12.storageBuffer8BitAccess;
    v12.vulkanMemoryModel = has12.vulkanMemoryModel;
    v12.vulkanMemoryModelDeviceScope = has12.vulkanMemoryModelDeviceScope;
    v12.runtimeDescriptorArray = v12.descriptorBindingPartiallyBound = VK_TRUE;
    v12.descriptorBindingSampledImageUpdateAfterBind = v12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
    v12.bufferDeviceAddress = rayTracing;
    enable.features.shaderInt64 = rayTracing; // addresses
    v12.shaderSampledImageArrayNonUniformIndexing = rayTracing;
    v11 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &v12 };
    v11.shaderDrawParameters = VK_TRUE;
    v11.storageBuffer16BitAccess = has11.storageBuffer16BitAccess;
    const void* chain = &v11;
    if (supports(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME))
    {
        extensions.push_back(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
        derivatives.pNext = const_cast<void*>(chain);
        chain = &derivatives;
    }
    if (supports(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME))
    {
        extensions.push_back(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
        matrices.pNext = const_cast<void*>(chain);
        matrices.cooperativeMatrixRobustBufferAccess = VK_FALSE;
        chain = &matrices;
    }
    if (rayTracing)
    {
        extensions.insert(extensions.end(), { VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                              VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME });
        structures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, const_cast<void*>(chain) };
        structures.accelerationStructure = VK_TRUE;
        rayQueries = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, &structures };
        rayQueries.rayQuery = VK_TRUE;
        chain = &rayQueries;
    }

    m_memoryBudget = supports(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    if (m_memoryBudget)
        extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);

    const float priorities[FrameGeneration::k_queues] = { 1.0f, 1.0f, 1.0f, 1.0f };
    VkDeviceQueueCreateInfo queue = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    queue.queueFamilyIndex = m_queueFamily;
    queue.queueCount = m_queueCount;
    queue.pQueuePriorities = priorities;
    VkDeviceCreateInfo info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, chain };
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    if (!Check(vkCreateDevice(m_physical, &info, nullptr, &m_context->device), "creating the device", m_adapterName))
        return false;
    vkGetDeviceQueue(m_context->device, m_queueFamily, 0, &m_queue);
    m_native = { m_instance, m_physical, m_context->device };
    if (rayTracing)
    {
        auto& rays = m_context->rays;
        const auto load = [&](auto& function, const char* name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(vkGetDeviceProcAddr(m_context->device, name));
        };
        load(rays.create, "vkCreateAccelerationStructureKHR");
        load(rays.destroy, "vkDestroyAccelerationStructureKHR");
        load(rays.sizes, "vkGetAccelerationStructureBuildSizesKHR");
        load(rays.address, "vkGetAccelerationStructureDeviceAddressKHR");
        load(rays.build, "vkCmdBuildAccelerationStructuresKHR");
        load(rays.writeProperties, "vkCmdWriteAccelerationStructuresPropertiesKHR");
        load(rays.copy, "vkCmdCopyAccelerationStructureKHR");
        VkPhysicalDeviceAccelerationStructurePropertiesKHR limits = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR };
        VkPhysicalDeviceProperties2 properties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits };
        vkGetPhysicalDeviceProperties2(m_physical, &properties);
        rays.scratchAlignment = limits.minAccelerationStructureScratchOffsetAlignment;
    }
    SE_LOG_INFO("RHI Vulkan: ray tracing %s", rayTracing ? "available" : "not supported");

    VmaAllocatorCreateInfo allocator = {};
    allocator.flags = (rayTracing ? VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT : 0) |
                      (m_memoryBudget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0);
    // The default of 256 MB strands up to a gigabyte after a level load, in blocks that are nearly empty.
    allocator.preferredLargeHeapBlockSize = 64u << 20;
    allocator.physicalDevice = m_physical;
    allocator.device = m_context->device;
    allocator.instance = m_instance;
    allocator.vulkanApiVersion = VK_API_VERSION_1_3;
    std::array<VkDeviceSize, VK_MAX_MEMORY_HEAPS> limits;
    limits.fill(desc.memoryLimit);
    if (desc.memoryLimit)
        allocator.pHeapSizeLimit = limits.data();
    return Check(vmaCreateAllocator(&allocator, &m_context->allocator), "creating the allocator");
}

bool VulkanDevice::CreateFrames()
{
    const VkDevice device = m_context->device;
    m_zeros = CreateHostBuffer(k_uploadPageSize, /*readback=*/false);
    if (!m_zeros)
        return false;
    std::memset(m_zeros->mapped, 0, k_uploadPageSize);
    VkSemaphoreTypeCreateInfo timeline = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    timeline.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &timeline };
    if (!Check(vkCreateSemaphore(device, &semaphore, nullptr, &m_context->timeline), "timeline semaphore"))
        return false;
    semaphore.pNext = nullptr;
    for (Frame& frame : m_frames)
    {
        VkCommandPoolCreateInfo pool = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = m_queueFamily;
        VkQueryPoolCreateInfo queries = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
        queries.queryCount = k_maxStamps;
        if (!Check(vkCreateCommandPool(device, &pool, nullptr, &frame.commandPool), "command pool") ||
            !Check(vkCreateSemaphore(device, &semaphore, nullptr, &frame.acquired), "semaphore") ||
            !Check(vkCreateQueryPool(device, &queries, nullptr, &frame.queries), "query pool"))
            return false;
        vkResetQueryPool(device, frame.queries, 0, k_maxStamps);
    }
    VkSamplerCreateInfo sampler = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO }; // empty slots and ImGui
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!Check(vkCreateSampler(device, &sampler, nullptr, &m_defaultSampler), "sampler"))
        return false;

    const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, k_maxBindlessTextures };
    VkDescriptorPoolCreateInfo pool = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    pool.maxSets = 1;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    const VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, k_maxBindlessTextures,
                                                   VK_SHADER_STAGE_ALL, nullptr };
    const VkDescriptorBindingFlags flags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
        VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo flagInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO };
    flagInfo.bindingCount = 1;
    flagInfo.pBindingFlags = &flags;
    VkDescriptorSetLayoutCreateInfo layout = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &flagInfo };
    layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    layout.bindingCount = 1;
    layout.pBindings = &binding;
    if (!Check(vkCreateDescriptorPool(device, &pool, nullptr, &m_texturePool), "texture pool") ||
        !Check(vkCreateDescriptorSetLayout(device, &layout, nullptr, &m_textureLayout), "texture layout"))
        return false;
    VkDescriptorSetAllocateInfo allocate = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    allocate.descriptorPool = m_texturePool;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &m_textureLayout;
    if (!Check(vkAllocateDescriptorSets(device, &allocate, &m_textureSet), "texture set"))
        return false;
    WriteTexture(0, VK_NULL_HANDLE);
    return true;
}

// Compiled pipelines of earlier runs, one file per GPU. The driver ignores data that another
// version of it wrote.
void VulkanDevice::LoadPipelineCache(const std::filesystem::path& directory)
{
    std::string data;
    if (!directory.empty())
    {
        char name[40];
        std::snprintf(name, sizeof(name), "pipelines-%04x-%04x.bin", m_properties.vendorID, m_properties.deviceID);
        m_pipelineCacheFile = directory / name;
        if (!ReadCacheFile(m_pipelineCacheFile, data))
            data.clear();
    }
    VkPipelineCacheCreateInfo info = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    m_loadedCacheHash = HashBytes(data.data(), data.size());
    info.initialDataSize = data.size();
    info.pInitialData = data.data();
    Check(vkCreatePipelineCache(m_context->device, &info, nullptr, &m_pipelineCache), "pipeline cache");
}

void VulkanDevice::SavePipelineCache()
{
    size_t size = 0;
    if (m_pipelineCacheFile.empty() || !m_pipelineCache ||
        vkGetPipelineCacheData(m_context->device, m_pipelineCache, &size, nullptr) != VK_SUCCESS)
        return;
    std::string data(size, '\0');
    if (vkGetPipelineCacheData(m_context->device, m_pipelineCache, &size, data.data()) != VK_SUCCESS)
        return;
    data.resize(size);
    if (HashBytes(data.data(), size) != m_loadedCacheHash)
        WriteCacheFile(m_pipelineCacheFile, data);
}

VulkanDevice::~VulkanDevice()
{
    if (const VkDevice device = m_context->device)
    {
        if (m_generation)
            DestroySwapchain();
        vkDeviceWaitIdle(device);
        m_commands.InvalidateState();
        for (Frame& frame : m_frames)
            frame.pages.clear();
        m_zeros.reset();
        m_images.clear();
        m_backBuffer.reset();
        m_geometries.reset();
        m_rayBuilds.clear();
        m_rayScratch.reset();
        for (const RayShrink& shrink : m_rayShrinks)
            vkDestroyQueryPool(device, shrink.sizes, nullptr);
        m_context->Collect(/*all=*/true);
        if (Counted::Live() > 0)
            SE_LOG_ERROR("RHI: %d resource(s) outlive the device", Counted::Live());
        m_context->alive = false;
        for (Frame& frame : m_frames)
        {
            vkDestroyCommandPool(device, frame.commandPool, nullptr);
            for (const VkDescriptorPool pool : frame.descriptorPools)
                vkDestroyDescriptorPool(device, pool, nullptr);
            vkDestroyQueryPool(device, frame.queries, nullptr);
            vkDestroySemaphore(device, frame.acquired, nullptr);
        }
        if (m_swapchain) // without a window its extension is not enabled
            vkDestroySwapchainKHR(device, m_swapchain, nullptr);
        for (const VkSemaphore semaphore : m_rendered)
            vkDestroySemaphore(device, semaphore, nullptr);
        SavePipelineCache();
        vkDestroyPipelineCache(device, m_pipelineCache, nullptr);
        vkDestroySampler(device, m_defaultSampler, nullptr);
        vkDestroyDescriptorPool(device, m_texturePool, nullptr);
        vkDestroyDescriptorSetLayout(device, m_textureLayout, nullptr);
        vkDestroySemaphore(device, m_context->timeline, nullptr);
        if (m_context->allocator && Counted::Live() == 0)
            vmaDestroyAllocator(m_context->allocator);
        vkDestroyDevice(device, nullptr);
    }
    m_context->alive = false;
    if (m_surface)
        SDL_Vulkan_DestroySurface(m_instance, m_surface, nullptr);
    if (m_messenger)
        reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"))(m_instance, m_messenger, nullptr);
    if (m_instance)
        vkDestroyInstance(m_instance, nullptr);
}

// --- Device: recording and submission --------------------------------------------

VkCommandBuffer VulkanDevice::NextCommandBuffer()
{
    Frame& frame = m_frames[m_frame];
    if (frame.usedCommandBuffers == frame.commandBuffers.size())
    {
        VkCommandBufferAllocateInfo info = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        info.commandPool = frame.commandPool;
        info.commandBufferCount = 1;
        Check(vkAllocateCommandBuffers(m_context->device, &info, &frame.commandBuffers.emplace_back()), "command buffer");
    }
    const VkCommandBuffer commands = frame.commandBuffers[frame.usedCommandBuffers++];
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(commands, &begin);
    return commands;
}

void VulkanDevice::Begin()
{
    if (m_main)
        return;
    m_setup = NextCommandBuffer();
    m_main = NextCommandBuffer();
}

bool VulkanDevice::Flush(bool present)
{
    if (!m_main && !present)
        return true;
    Begin();
    // Uploads become visible to everything after them.
    VkMemoryBarrier2 uploads = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    uploads.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    uploads.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    uploads.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    uploads.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    RecordBarriers(m_setup, {}, &uploads);
    BuildRayMeshes();
    Check(vkEndCommandBuffer(m_setup), "recording uploads");
    Check(vkEndCommandBuffer(m_main), "recording commands");

    VkCommandBufferSubmitInfo commands[2] = { { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO },
                                              { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO } };
    commands[0].commandBuffer = m_setup;
    commands[1].commandBuffer = m_main;
    VkSemaphoreSubmitInfo wait = { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
    wait.semaphore = m_frames[m_frame].acquired;
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSemaphoreSubmitInfo signals[2] = { { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO }, { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO } };
    signals[0].semaphore = m_context->timeline;
    signals[0].value = m_context->submitted + 1;
    signals[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    signals[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    if (present)
        signals[1].semaphore = m_rendered[m_image];
    VkSubmitInfo2 submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
    submit.waitSemaphoreInfoCount = m_waitForImage ? 1 : 0;
    submit.pWaitSemaphoreInfos = &wait;
    submit.commandBufferInfoCount = 2;
    submit.pCommandBufferInfos = commands;
    submit.signalSemaphoreInfoCount = present ? 2 : 1;
    submit.pSignalSemaphoreInfos = signals;
    const bool ok = m_context->CheckDevice(vkQueueSubmit2(m_queue, 1, &submit, VK_NULL_HANDLE), "submitting commands");
    if (ok)
        m_frames[m_frame].submitted = ++m_context->submitted;
    m_waitForImage = false;
    m_setup = m_main = VK_NULL_HANDLE;
    m_commands.InvalidateState();
    return ok;
}

// Moves to the other frame's memory once the GPU is done with it.
void VulkanDevice::NextFrame()
{
    m_frame = (m_frame + 1) % k_framesInFlight;
    Frame& frame = m_frames[m_frame];
    if (frame.submitted)
        m_context->Wait(frame.submitted);
    CollectTimings(frame);
    vkResetCommandPool(m_context->device, frame.commandPool, 0);
    frame.usedCommandBuffers = 0;
    for (const VkDescriptorPool pool : frame.descriptorPools)
        vkResetDescriptorPool(m_context->device, pool, 0);
    frame.usedDescriptorPools = 0;
    // One huge upload, or a level load's many, must not cost their memory forever.
    // One spare page stays, so that a load near a page's size does not allocate every other frame.
    if (frame.page + 2 < frame.pages.size())
        frame.pages.resize(frame.page + 2);
    frame.pages.erase(std::remove_if(frame.pages.begin(), frame.pages.end(),
                                     [](const Page& page) { return page.buffer->Desc().size > k_uploadPageSize; }),
                      frame.pages.end());
    for (Page& page : frame.pages)
        page.used = 0;
    frame.page = 0;
    m_uploadsFailed = false;
    m_context->Collect();
}

bool VulkanDevice::BeginFrame()
{
    if (m_window && !m_context->lost)
    {
        m_presenting = AcquireImage();
        if (!m_backBuffer && !CreateBackBuffer(m_width, m_height))
            return false;
    }
    else if (m_offscreen && m_recreate)
    {
        if (!CreateBackBuffer(m_width, m_height))
            return false;
        m_recreate = false;
    }
    return m_inFrame = !m_context->lost;
}

// False when this frame cannot be shown.
bool VulkanDevice::AcquireImage()
{
    if (m_recreate || !m_swapchain)
        if (!CreateSwapchain())
            return false;
    const auto acquire = [this] {
        const auto function = m_generation ? m_generation->acquire : vkAcquireNextImageKHR;
        return function(m_context->device, m_swapchain, UINT64_MAX, m_frames[m_frame].acquired, VK_NULL_HANDLE, &m_image);
    };
    VkResult result = acquire();
    if (result == VK_ERROR_OUT_OF_DATE_KHR)
    {
        if (!CreateSwapchain())
            return false;
        result = acquire();
    }
    // Neither of the last two signals the semaphore.
    if (result == VK_ERROR_OUT_OF_DATE_KHR || !m_context->CheckDevice(result, "acquiring an image") || result == VK_NOT_READY ||
        result == VK_TIMEOUT)
    {
        m_recreate = true;
        return false;
    }
    m_recreate = result == VK_SUBOPTIMAL_KHR;
    return m_waitForImage = true;
}

void VulkanDevice::EndFrame(bool vsync)
{
    m_openScopes.clear();
    ShrinkRayMeshes(); // only here: until the frame ends, scenes built in it refer to the old ones
    if (m_presenting)
    {
        const Access drawn = ToVk(State::Present, false), source = ToVk(State::CopySource, false);
        const Access dest = ToVk(State::CopyDest, false);
        Texture& image = *m_images[m_image];
        RecordBarriers(Main(), { ImageBarrier(*m_backBuffer, drawn, source, 0, 1, 0, 1),
                                 ImageBarrier(image, ToVk(State::Undefined, false), dest, 0, 1, 0, 1) });
        m_commands.CopyTexture(image, *m_backBuffer);
        // AMD's swap chain hands out images of its own, which it samples.
        RecordBarriers(Main(), { ImageBarrier(image, dest, m_generation ? ToVk(State::ShaderRead, false) : drawn, 0, 1, 0, 1) });
    }
    if (Flush(m_presenting) && m_presenting)
    {
        VkPresentInfoKHR present = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &m_rendered[m_image];
        present.swapchainCount = 1;
        present.pSwapchains = &m_swapchain;
        present.pImageIndices = &m_image;
        const VkResult result = m_generation ? m_generation->Present(m_queue, present) : vkQueuePresentKHR(m_queue, &present);
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
            m_recreate = true;
        else
            m_context->CheckDevice(result, "presenting");
        if (vsync != m_vsync)
        {
            m_vsync = vsync;
            m_recreate = true;
        }
    }
    else if (m_window)
        SDL_Delay(10); // no display sets the pace
    m_inFrame = m_presenting = false;
    NextFrame();
}

void VulkanDevice::WaitIdle()
{
    Flush(false);
    // AMD's threads present on queues of their own at any time, which vkDeviceWaitIdle must not overlap.
    if (m_generation)
        vkQueueWaitIdle(m_queue);
    else
        vkDeviceWaitIdle(m_context->device);
}

// --- Device: swap chain ----------------------------------------------------------

void VulkanDevice::DestroySwapchain()
{
    WaitIdle();
    m_images.clear();
    m_backBuffer.reset();
    m_scene.reset();
    m_context->Collect(/*all=*/true); // nothing is in flight or being recorded
    if (m_generation)
        m_generation.reset(); // with its swap chain
    else
        vkDestroySwapchainKHR(m_context->device, m_swapchain, nullptr); // it may still wait for the semaphores
    m_swapchain = VK_NULL_HANDLE;
    for (const VkSemaphore semaphore : m_rendered)
        vkDestroySemaphore(m_context->device, semaphore, nullptr);
    m_rendered.clear();
}

bool VulkanDevice::SetFrameGeneration(bool enabled)
{
    if (enabled != m_generate)
    {
        m_generate = enabled;
        m_generateFailed = false;
        m_recreate = m_window != nullptr;
    }
    return m_generation != nullptr && m_generate;
}

void VulkanDevice::GenerateFrame(const GenerateFrameDesc& desc)
{
    if (!m_generation || !m_presenting)
        return;
    const Access target = ToVk(State::RenderTarget, false), source = ToVk(State::CopySource, false);
    const Access dest = ToVk(State::CopyDest, false), read = ToVk(State::ShaderRead, false);
    RecordBarriers(Main(), { ImageBarrier(*m_backBuffer, target, source, 0, 1, 0, 1),
                             ImageBarrier(*m_scene, ToVk(State::Undefined, false), dest, 0, 1, 0, 1) });
    m_commands.CopyTexture(*m_scene, *m_backBuffer);
    RecordBarriers(Main(), { ImageBarrier(*m_backBuffer, source, target, 0, 1, 0, 1),
                             ImageBarrier(*m_scene, dest, read, 0, 1, 0, 1) });
    m_generation->Prepare(Main(), desc, *m_scene);
    m_commands.InvalidateState();
}

bool VulkanDevice::CreateBackBuffer(uint32_t width, uint32_t height)
{
    TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = m_format;
    desc.usage = Usage::RenderTarget | Usage::CopySource;
    desc.name = "back buffer";
    m_backBuffer = CreateTexture(desc, {});
    return m_backBuffer != nullptr;
}

// RGBA8, or BGRA8 where the window takes nothing else (X11).
bool VulkanDevice::PickFormat()
{
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical, m_surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical, m_surface, &count, formats.data());
    for (const Format format : { Format::RGBA8_UNorm, Format::BGRA8_UNorm })
        for (const VkSurfaceFormatKHR& offered : formats)
            if (offered.format == ToVk(format) && offered.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            {
                m_format = format;
                return true;
            }
    SE_LOG_ERROR("RHI Vulkan: the window takes neither RGBA8 nor BGRA8 images");
    return false;
}

// False while the window has no area; the old swap chain and back buffer then stay.
bool VulkanDevice::CreateSwapchain()
{
    VkSurfaceCapabilitiesKHR caps = {};
    // AMD's driver fails here while the monitor is off: try again each frame, but say so once.
    const VkResult known = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physical, m_surface, &caps);
    if (known != VK_SUCCESS && !std::exchange(m_surfaceFailed, true))
        Check(known, "surface capabilities (is a monitor on?)");
    if (known != VK_SUCCESS)
    {
        m_recreate = true;
        return false;
    }
    m_surfaceFailed = false;
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) // Wayland: the swap chain decides
    {
        int width = 0, height = 0;
        SDL_GetWindowSizeInPixels(m_window, &width, &height);
        extent = { std::clamp(static_cast<uint32_t>(width), caps.minImageExtent.width, caps.maxImageExtent.width),
                   std::clamp(static_cast<uint32_t>(height), caps.minImageExtent.height, caps.maxImageExtent.height) };
    }
    if (extent.width == 0 || extent.height == 0)
    {
        m_recreate = true;
        return false;
    }
    DestroySwapchain();
    uint32_t count = 0;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!m_vsync)
    {
        vkGetPhysicalDeviceSurfacePresentModesKHR(m_physical, m_surface, &count, nullptr);
        std::vector<VkPresentModeKHR> modes(count);
        vkGetPhysicalDeviceSurfacePresentModesKHR(m_physical, m_surface, &count, modes.data());
        for (const VkPresentModeKHR wanted : { VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR })
            if (std::find(modes.begin(), modes.end(), wanted) != modes.end())
                mode = wanted;
    }
    VkSwapchainCreateInfoKHR info = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    info.surface = m_surface;
    info.minImageCount = (std::max)(caps.minImageCount, 3u); // decouples the CPU from composition
    if (caps.maxImageCount)
        info.minImageCount = (std::min)(info.minImageCount, caps.maxImageCount);
    info.imageFormat = ToVk(m_format);
    info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                                                                         : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    info.presentMode = mode;
    info.clipped = VK_TRUE;
    if (!CreateBackBuffer(extent.width, extent.height))
        return false;
    if (m_generate && !m_generateFailed)
    {
        if (m_queueCount == FrameGeneration::k_queues)
        {
            VkQueue queues[FrameGeneration::k_queues];
            for (uint32_t i = 0; i < FrameGeneration::k_queues; ++i)
                vkGetDeviceQueue(m_context->device, m_queueFamily, i, &queues[i]);
            TextureDesc scene = m_backBuffer->Desc();
            scene.usage = Usage::ShaderRead | Usage::CopyDest;
            scene.name = "frame without user interface";
            m_scene = CreateTexture(scene, {});
            if (m_scene)
                m_generation = FrameGeneration::Create(m_native, queues, m_queueFamily, info, m_format);
        }
        else
            SE_LOG_WARN("Frame generation is not available (%s has %u graphics queue(s), it needs %u)", m_adapterName.c_str(),
                        m_queueCount, FrameGeneration::k_queues);
        m_generateFailed = !m_generation;
        if (!m_generation)
            m_scene.reset();
    }
    if (m_generation)
        m_swapchain = m_generation->swapchain;
    else if (!Check(vkCreateSwapchainKHR(m_context->device, &info, nullptr, &m_swapchain), "creating the swap chain"))
        return false;
    const auto getImages = m_generation ? m_generation->getImages : vkGetSwapchainImagesKHR;
    bool ok = Check(getImages(m_context->device, m_swapchain, &count, nullptr), "swap chain images");
    std::vector<VkImage> images(count);
    ok = ok && Check(getImages(m_context->device, m_swapchain, &count, images.data()), "swap chain images");
    for (const VkImage image : images)
    {
        TextureDesc desc;
        desc.width = extent.width;
        desc.height = extent.height;
        desc.format = m_format;
        desc.usage = Usage::CopyDest;
        desc.name = "swap chain";
        auto texture = std::make_shared<VulkanTexture>(desc, m_context);
        texture->image = image;
        m_images.push_back(std::move(texture));
        VkSemaphoreCreateInfo semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        ok = Check(vkCreateSemaphore(m_context->device, &semaphore, nullptr, &m_rendered.emplace_back()), "semaphore") && ok;
    }
    if (!ok)
    {
        DestroySwapchain();
        return false;
    }
    m_recreate = false;
    return true;
}

// --- Device: resources -----------------------------------------------------------

constexpr VkBufferUsageFlags k_rayInput = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

std::shared_ptr<VulkanBuffer> VulkanDevice::CreateHostBuffer(uint64_t size, bool readback)
{
    BufferDesc desc;
    desc.size = size;
    desc.name = readback ? "readback" : "upload ring";
    auto buffer = std::make_shared<VulkanBuffer>(desc, m_context);
    VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size = size;
    info.usage = readback ? VK_BUFFER_USAGE_TRANSFER_DST_BIT
                          : VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                            VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (!readback && RayTracing())
        info.usage |= k_rayInput;
    VmaAllocationCreateInfo allocation = {};
    allocation.usage = VMA_MEMORY_USAGE_AUTO;
    allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | (readback ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT
                                                                    : VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
    if (!readback)
        allocation.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo mapped = {};
    if (!Check(vmaCreateBuffer(m_context->allocator, &info, &allocation, &buffer->buffer, &buffer->allocation, &mapped),
               "buffer", desc.name))
        return nullptr;
    buffer->mapped = static_cast<uint8_t*>(mapped.pMappedData);
    buffer->use = m_context->Track(MemoryKind::Upload, desc.name, buffer->allocation);
    m_context->Name(VK_OBJECT_TYPE_BUFFER, Handle(buffer->buffer), desc.name);
    return buffer;
}

BufferSlice VulkanDevice::Upload(const void* data, uint64_t size, Usage usage)
{
    // Copies to textures start at a multiple of the texel or block size: up to 16 bytes, and 12 for RGB32.
    const uint64_t alignment = usage == Usage::Constant || usage == Usage::ShaderRead ? k_sliceAlignment
                             : usage == Usage::CopySource                             ? 48 : 16;
    Frame& frame = m_frames[m_frame];
    for (;; ++frame.page)
    {
        if (frame.page == frame.pages.size())
        {
            Page page;
            if (!m_uploadsFailed)
                page.buffer = CreateHostBuffer((std::max)(size, k_uploadPageSize), /*readback=*/false);
            if (!page.buffer)
            {
                m_uploadsFailed |= size <= k_uploadPageSize; // logged once a frame
                if (frame.page > 0)
                    --frame.page; // smaller ones may still fit
                // A failed copy is for the caller to handle. Whatever else the frame needs reads as zeros, and
                // what depends on it is missing from the picture.
                if (usage == Usage::CopySource || size > k_uploadPageSize)
                    return {};
                return { m_zeros.get(), 0, size };
            }
            frame.pages.push_back(std::move(page));
        }
        Page& page = frame.pages[frame.page];
        const uint64_t offset = (page.used + alignment - 1) / alignment * alignment;
        if (offset + size > page.buffer->Desc().size)
            continue;
        std::memcpy(page.buffer->mapped + offset, data, static_cast<size_t>(size));
        page.used = offset + size;
        return { page.buffer.get(), offset, size };
    }
}

BufferPtr VulkanDevice::CreateBuffer(const BufferDesc& desc, const void* data)
{
    auto buffer = std::make_shared<VulkanBuffer>(desc, m_context);
    VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size = desc.size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (Has(desc.usage, Usage::ShaderRead) || Has(desc.usage, Usage::Storage)) info.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (Has(desc.usage, Usage::Constant)) info.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (Has(desc.usage, Usage::Vertex)) info.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (Has(desc.usage, Usage::Index)) info.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (Has(desc.usage, Usage::Indirect)) info.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (Has(desc.usage, Usage::CopySource)) info.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (Has(desc.usage, Usage::RayTracing) && RayTracing()) info.usage |= k_rayInput;
    VmaAllocationCreateInfo allocation = {};
    allocation.usage = VMA_MEMORY_USAGE_AUTO;
    if (!Check(vmaCreateBuffer(m_context->allocator, &info, &allocation, &buffer->buffer, &buffer->allocation, nullptr),
               "buffer", desc.name))
        return nullptr;
    const bool geometry = Has(desc.usage, Usage::Vertex) || Has(desc.usage, Usage::Index);
    buffer->use = m_context->Track(geometry ? MemoryKind::Geometry : MemoryKind::Other, desc.name, buffer->allocation);
    m_context->Name(VK_OBJECT_TYPE_BUFFER, Handle(buffer->buffer), desc.name);
    if (data && !FillBuffer(*buffer, 0, data, desc.size))
        return nullptr;
    return buffer;
}

bool VulkanDevice::FillBuffer(Buffer& buffer, uint64_t offset, const void* data, uint64_t size)
{
    const BufferSlice staged = Upload(data, size, Usage::CopySource);
    if (!staged.buffer)
        return false;
    Begin();
    const VkBufferCopy region = { staged.offset, offset, size };
    vkCmdCopyBuffer(m_setup, Raw(*staged.buffer), Raw(buffer), 1, &region);
    return true;
}

TexturePtr VulkanDevice::CreateTexture(const TextureDesc& desc, const std::vector<TextureData>& data)
{
    const bool everyMip = data.size() == static_cast<size_t>(desc.layers) * desc.mipLevels;
    if (!data.empty() && !everyMip && data.size() != desc.layers)
    {
        SE_LOG_ERROR("RHI: texture '%s' has %u layers of %u mips, got data for %zu", desc.name.c_str(), desc.layers,
                     desc.mipLevels, data.size());
        return nullptr;
    }
    auto texture = std::make_shared<VulkanTexture>(desc, m_context);
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = ToVk(desc.format);
    info.extent = { desc.width, desc.height, 1 };
    info.mipLevels = desc.mipLevels;
    info.arrayLayers = desc.layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (Has(desc.usage, Usage::ShaderRead)) info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (Has(desc.usage, Usage::Storage)) info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (Has(desc.usage, Usage::RenderTarget)) info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (Has(desc.usage, Usage::DepthStencil)) info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (desc.cube)
        info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    const VkFormat pair[2] = { ToVk(ToLinear(desc.format)), ToVk(ToSrgb(desc.format)) };
    VkImageFormatListCreateInfo formats = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
    formats.viewFormatCount = 2;
    formats.pViewFormats = pair;
    if (pair[0] != pair[1])
    {
        info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        if (Has(desc.usage, Usage::Storage))
            info.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT; // sRGB formats cannot be storage
        info.pNext = &formats;
    }
    VmaAllocationCreateInfo allocation = {};
    allocation.usage = VMA_MEMORY_USAGE_AUTO;
    if (!Check(vmaCreateImage(m_context->allocator, &info, &allocation, &texture->image, &texture->allocation, nullptr),
               "texture", desc.name))
        return nullptr;
    const bool written = Has(desc.usage, Usage::RenderTarget) || Has(desc.usage, Usage::DepthStencil) ||
                         Has(desc.usage, Usage::Storage);
    texture->use = m_context->Track(written ? MemoryKind::Targets : MemoryKind::Textures, desc.name, texture->allocation);
    m_context->Name(VK_OBJECT_TYPE_IMAGE, Handle(texture->image), desc.name);
    if (data.empty())
        return texture;

    const FormatInfo format = GetFormatInfo(desc.format);
    const uint32_t mips = everyMip ? desc.mipLevels : 1;
    std::vector<uint8_t> tight;
    struct Copy { VkBuffer buffer; VkBufferImageCopy region; };
    std::vector<Copy> copies;
    for (uint32_t layer = 0; layer < desc.layers; ++layer)
        for (uint32_t mip = 0; mip < mips; ++mip)
        {
            const TextureData& source = data[size_t(layer) * mips + mip];
            const uint32_t width = (std::max)(desc.width >> mip, 1u), height = (std::max)(desc.height >> mip, 1u);
            const uint32_t row = (width + format.blockSize - 1) / format.blockSize * format.blockBytes;
            const uint32_t rows = (height + format.blockSize - 1) / format.blockSize;
            const void* pixels = source.pixels;
            if (source.rowPitch != row)
            {
                tight.resize(size_t(row) * rows);
                for (uint32_t y = 0; y < rows; ++y)
                    std::memcpy(tight.data() + size_t(y) * row,
                                static_cast<const uint8_t*>(source.pixels) + size_t(y) * source.rowPitch, row);
                pixels = tight.data();
            }
            const BufferSlice staged = Upload(pixels, uint64_t(row) * rows, Usage::CopySource);
            if (!staged.buffer)
                return nullptr;
            Copy copy = { Raw(*staged.buffer), {} };
            copy.region.bufferOffset = staged.offset;
            copy.region.imageSubresource = { AspectOf(desc.format), mip, layer, 1 };
            copy.region.imageExtent = { width, height, 1 };
            copies.push_back(copy);
        }
    Begin();
    const Access dest = ToVk(State::CopyDest, false);
    RecordBarriers(m_setup, { ImageBarrier(*texture, { VK_PIPELINE_STAGE_2_NONE, 0, VK_IMAGE_LAYOUT_UNDEFINED }, dest, 0,
                                      desc.mipLevels, 0, desc.layers) });
    for (const Copy& copy : copies)
        vkCmdCopyBufferToImage(m_setup, copy.buffer, texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy.region);
    Access read = ToVk(State::ShaderRead, IsDepth(desc.format));
    read.stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; // the first barrier may move it on from any stage
    RecordBarriers(m_setup, { ImageBarrier(*texture, dest, read, 0, desc.mipLevels, 0, desc.layers) });
    return texture;
}

SamplerPtr VulkanDevice::CreateSampler(const SamplerDesc& desc)
{
    std::weak_ptr<Sampler>& cached = m_samplers[{ desc.filter, desc.mipFilter, desc.addressU, desc.addressV, desc.maxAnisotropy,
                                                  desc.mipBias, desc.maxLod, desc.comparison, desc.compare, desc.borderWhite }];
    if (SamplerPtr sampler = cached.lock())
        return sampler;
    const auto address = [](AddressMode mode) {
        return mode == AddressMode::Clamp  ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
             : mode == AddressMode::Border ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER
             : mode == AddressMode::Mirror ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    };
    const bool anisotropic = desc.filter == Filter::Anisotropic;
    VkSamplerCreateInfo info = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    info.magFilter = info.minFilter = desc.filter == Filter::Point ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    info.mipmapMode = anisotropic || desc.mipFilter != Filter::Point ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = address(desc.addressU);
    info.addressModeV = address(desc.addressV);
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; // no 3D textures
    info.mipLodBias = desc.mipBias;
    info.anisotropyEnable = anisotropic;
    info.maxAnisotropy = std::clamp(static_cast<float>(desc.maxAnisotropy), 1.0f, m_properties.limits.maxSamplerAnisotropy);
    info.compareEnable = desc.comparison;
    info.compareOp = static_cast<VkCompareOp>(desc.compare); // the same order
    info.maxLod = desc.maxLod;
    info.borderColor = desc.borderWhite ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    auto sampler = std::make_shared<VulkanSampler>(m_context);
    if (!Check(vkCreateSampler(m_context->device, &info, nullptr, &sampler->sampler), "sampler"))
        return nullptr;
    cached = sampler;
    return sampler;
}

void VulkanDevice::WriteTexture(uint32_t index, VkImageView view)
{
    const VkDescriptorImageInfo image = { VK_NULL_HANDLE, view, ReadLayout(false) };
    VkWriteDescriptorSet write = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    write.dstSet = m_textureSet;
    write.dstArrayElement = index;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(m_context->device, 1, &write, 0, nullptr);
}

uint32_t VulkanDevice::TextureIndex(const TextureView& view)
{
    const VkImageView image = GetView(view, ViewUse::Sampled);
    if (!image)
        return 0;
    std::map<VkImageView, uint32_t>& indices = static_cast<VulkanTexture&>(*view.texture).indices;
    if (const auto known = indices.find(image); known != indices.end())
        return known->second;
    uint32_t index = m_textureCount;
    if (!m_context->freeTextureIndices.empty())
    {
        index = m_context->freeTextureIndices.back();
        m_context->freeTextureIndices.pop_back();
    }
    else if (m_textureCount < k_maxBindlessTextures)
        ++m_textureCount;
    else
    {
        SE_LOG_ERROR("RHI: '%s' does not fit, all %u bindless textures are in use", view.texture->Desc().name.c_str(),
                     k_maxBindlessTextures);
        index = 0;
    }
    if (index)
        WriteTexture(index, image);
    indices[image] = index;
    return index;
}

VkDescriptorSet VulkanDevice::AllocateSet(VkDescriptorSetLayout layout)
{
    Frame& frame = m_frames[m_frame];
    for (;; ++frame.usedDescriptorPools)
    {
        const bool fresh = frame.usedDescriptorPools == frame.descriptorPools.size();
        if (fresh)
        {
            const VkDescriptorPoolSize sizes[] = {
                { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, k_setsPerPool * 8 }, { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, k_setsPerPool * 24 },
                { VK_DESCRIPTOR_TYPE_SAMPLER, k_setsPerPool * 6 },        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, k_setsPerPool * 4 },
                { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, k_setsPerPool },
                { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, k_setsPerPool }, // the last: only with ray tracing
            };
            VkDescriptorPoolCreateInfo info = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            info.maxSets = k_setsPerPool;
            info.poolSizeCount = static_cast<uint32_t>(std::size(sizes)) - (RayTracing() ? 0 : 1);
            info.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (!Check(vkCreateDescriptorPool(m_context->device, &info, nullptr, &pool), "descriptor pool"))
                return VK_NULL_HANDLE;
            frame.descriptorPools.push_back(pool);
        }
        VkDescriptorSetAllocateInfo info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        info.descriptorPool = frame.descriptorPools[frame.usedDescriptorPools];
        info.descriptorSetCount = 1;
        info.pSetLayouts = &layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        const VkResult result = vkAllocateDescriptorSets(m_context->device, &info, &set);
        if (result == VK_SUCCESS || (fresh && !Check(result, "descriptor set")))
            return set;
    }
}

// --- Device: ray tracing ---------------------------------------------------------

std::shared_ptr<VulkanBuffer> VulkanDevice::CreateScratch(uint64_t size)
{
    BufferDesc desc;
    desc.size = size;
    desc.name = "ray tracing scratch";
    auto buffer = std::make_shared<VulkanBuffer>(desc, m_context);
    VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size = size;
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | k_rayInput; // input: the address of an empty scene's instances
    VmaAllocationCreateInfo allocation = {};
    allocation.usage = VMA_MEMORY_USAGE_AUTO;
    if (!Check(vmaCreateBufferWithAlignment(m_context->allocator, &info, &allocation, m_context->rays.scratchAlignment,
                                            &buffer->buffer, &buffer->allocation, nullptr), "buffer", desc.name))
        return nullptr;
    buffer->use = m_context->Track(MemoryKind::RayTracing, desc.name, buffer->allocation);
    return buffer;
}

// Gives the structure memory and a handle; its contents come from a build or copy.
bool VulkanDevice::Allocate(VulkanAccelerationStructure& structure, VkAccelerationStructureTypeKHR type, uint64_t size)
{
    BufferDesc desc;
    desc.size = size;
    desc.name = structure.name;
    auto buffer = std::make_shared<VulkanBuffer>(desc, m_context);
    VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size = size;
    info.usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VmaAllocationCreateInfo allocation = {};
    allocation.usage = VMA_MEMORY_USAGE_AUTO;
    if (!Check(vmaCreateBuffer(m_context->allocator, &info, &allocation, &buffer->buffer, &buffer->allocation, nullptr),
               "buffer", desc.name))
        return false;
    buffer->use = m_context->Track(MemoryKind::RayTracing, desc.name, buffer->allocation);
    VkAccelerationStructureCreateInfoKHR create = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
    create.buffer = buffer->buffer;
    create.size = size;
    create.type = type;
    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    if (!Check(m_context->rays.create(m_context->device, &create, nullptr, &handle), "acceleration structure", desc.name))
        return false;
    structure.Release();
    structure.handle = handle;
    structure.buffer = std::move(buffer);
    VkAccelerationStructureDeviceAddressInfoKHR address = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
    address.accelerationStructure = handle;
    structure.address = m_context->rays.address(m_context->device, &address);
    m_context->Name(VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, Handle(handle), desc.name);
    return true;
}

AccelerationStructurePtr VulkanDevice::CreateRayScene(const std::string& name)
{
    if (!RayTracing())
        return nullptr;
    auto scene = std::make_shared<VulkanAccelerationStructure>(m_context);
    scene->name = name;
    return scene;
}

VkAccelerationStructureBuildGeometryInfoKHR MeshBuild(const std::vector<VkAccelerationStructureGeometryKHR>& parts)
{
    VkAccelerationStructureBuildGeometryInfoKHR build = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
    build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                  VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount = static_cast<uint32_t>(parts.size());
    build.pGeometries = parts.data();
    return build;
}

// Builds are batched as far as this much scratch memory allows.
constexpr uint64_t k_rayScratchSize = 32u << 20;

AccelerationStructurePtr VulkanDevice::CreateRayMesh(const std::vector<RayTriangles>& parts, const std::string& name)
{
    if (!RayTracing() || parts.empty())
        return nullptr;
    RayBuild pending;
    std::vector<uint32_t> counts;
    for (const RayTriangles& part : parts)
    {
        VkAccelerationStructureGeometryKHR& geometry = pending.parts.emplace_back();
        geometry = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags = part.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
        auto& triangles = geometry.geometry.triangles;
        triangles = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR };
        triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexData.deviceAddress = AddressOf(*part.positions.buffer) + part.positions.offset;
        triangles.vertexStride = part.stride;
        triangles.maxVertex = static_cast<uint32_t>(part.positions.size / part.stride) - 1;
        triangles.indexType = VK_INDEX_TYPE_UINT32;
        triangles.indexData.deviceAddress = AddressOf(*part.indices.buffer) + part.indices.offset;
        counts.push_back(static_cast<uint32_t>(part.indices.size / (3 * sizeof(uint32_t))));
        pending.ranges.push_back({ counts.back(), 0, 0, 0 });
    }
    const VkAccelerationStructureBuildGeometryInfoKHR build = MeshBuild(pending.parts);
    VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    m_context->rays.sizes(m_context->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, counts.data(), &sizes);
    const uint64_t alignment = m_context->rays.scratchAlignment;
    pending.scratch = (sizes.buildScratchSize + alignment - 1) / alignment * alignment;
    if (!m_rayScratch || m_rayScratch->Desc().size < pending.scratch)
    {
        std::shared_ptr<VulkanBuffer> scratch = CreateScratch((std::max)(pending.scratch, k_rayScratchSize));
        if (!scratch)
            return nullptr;
        m_rayScratch = std::move(scratch);
    }
    auto mesh = std::make_shared<VulkanAccelerationStructure>(m_context);
    mesh->name = name;
    if (!Allocate(*mesh, build.type, sizes.accelerationStructureSize))
        return nullptr;
    pending.mesh = mesh;
    Begin(); // so that the next submission happens
    m_rayBuilds.push_back(std::move(pending));
    return mesh;
}

void VulkanDevice::BuildRayMeshes()
{
    if (m_rayBuilds.empty())
    {
        m_rayScratch.reset(); // of a mesh that failed
        return;
    }
    const VkDeviceAddress memory = AddressOf(*m_rayScratch);

    // A batch ends before its scratch memory, its vertices or the finished structures are used again.
    VkMemoryBarrier2 built = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    built.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    built.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    built.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    built.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
    std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges;
    for (size_t i = 0; i < m_rayBuilds.size();)
    {
        infos.clear();
        ranges.clear();
        for (uint64_t used = 0; i < m_rayBuilds.size() && used + m_rayBuilds[i].scratch <= m_rayScratch->Desc().size; ++i)
        {
            const RayBuild& build = m_rayBuilds[i];
            VkAccelerationStructureBuildGeometryInfoKHR& info = infos.emplace_back(MeshBuild(build.parts));
            info.dstAccelerationStructure = build.mesh->handle;
            info.scratchData.deviceAddress = memory + used;
            ranges.push_back(build.ranges.data());
            used += build.scratch;
        }
        m_context->rays.build(m_setup, static_cast<uint32_t>(infos.size()), infos.data(), ranges.data());
        RecordBarriers(m_setup, {}, &built);
    }

    RayShrink shrink;
    VkQueryPoolCreateInfo queries = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    queries.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
    queries.queryCount = static_cast<uint32_t>(m_rayBuilds.size());
    if (Check(vkCreateQueryPool(m_context->device, &queries, nullptr, &shrink.sizes), "query pool"))
    {
        vkResetQueryPool(m_context->device, shrink.sizes, 0, queries.queryCount);
        std::vector<VkAccelerationStructureKHR> handles;
        for (const RayBuild& build : m_rayBuilds)
        {
            handles.push_back(build.mesh->handle);
            shrink.meshes.push_back(build.mesh);
        }
        m_context->rays.writeProperties(m_setup, queries.queryCount, handles.data(), queries.queryType, shrink.sizes, 0);
        shrink.submitted = m_context->submitted + 1;
        m_rayShrinks.push_back(std::move(shrink));
    }
    m_rayBuilds.clear();
    m_rayScratch.reset();
}

// Moves meshes whose build is done to memory of just the size they need, typically half.
void VulkanDevice::ShrinkRayMeshes()
{
    if (m_rayShrinks.empty() || m_context->Completed() < m_rayShrinks.front().submitted)
        return;
    Begin();
    const RayShrink shrink = std::move(m_rayShrinks.front());
    m_rayShrinks.erase(m_rayShrinks.begin());
    std::vector<VkDeviceSize> sizes(shrink.meshes.size());
    const bool known = Check(vkGetQueryPoolResults(m_context->device, shrink.sizes, 0, static_cast<uint32_t>(sizes.size()),
                                                   sizes.size() * sizeof(sizes[0]), sizes.data(), sizeof(sizes[0]),
                                                   VK_QUERY_RESULT_64_BIT), "compacted sizes");
    m_context->Retire([device = m_context->device, pool = shrink.sizes] { vkDestroyQueryPool(device, pool, nullptr); });
    for (size_t i = 0; known && i < sizes.size(); ++i)
    {
        const std::shared_ptr<VulkanAccelerationStructure> mesh = shrink.meshes[i].lock();
        if (!mesh || sizes[i] >= mesh->Size())
            continue;
        const VkAccelerationStructureKHR old = mesh->handle;
        const std::shared_ptr<VulkanBuffer> memory = mesh->buffer;
        if (!Allocate(*mesh, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sizes[i]))
            continue;
        VkCopyAccelerationStructureInfoKHR copy = { VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR };
        copy.src = old;
        copy.dst = mesh->handle;
        copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
        m_context->rays.copy(m_setup, &copy);
    }
    VkMemoryBarrier2 copied = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    copied.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    copied.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    copied.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    copied.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    RecordBarriers(m_setup, {}, &copied);
}

// --- Device: shaders and pipelines -----------------------------------------------

const SpirvShader* VulkanDevice::Compile(const ShaderDesc& shader, ShaderStage stage)
{
    const std::string key = KeyOf(shader, stage);
    if (const auto cached = m_shaders.find(key); cached != m_shaders.end())
        return &cached->second.code;
    CachedShader entry;
    if (shader.spirv)
        entry.code.code = *shader.spirv;
    else if (!m_compiler->Compile(std::filesystem::u8path(shader.path), shader.entry.c_str(), stage, Defines(shader), entry.code))
        return nullptr;
    entry.desc = shader;
    entry.stage = stage;
    entry.Watch();
    return &(m_shaders[key] = std::move(entry)).code;
}

VkShaderModule VulkanDevice::CreateModule(const SpirvShader& shader)
{
    VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    info.codeSize = shader.code.size() * sizeof(uint32_t);
    info.pCode = shader.code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    Check(vkCreateShaderModule(m_context->device, &info, nullptr, &module), "shader module");
    return module;
}

bool VulkanDevice::CreateLayout(VulkanPipeline& pipeline, std::initializer_list<const SpirvShader*> shaders,
                                VkShaderStageFlags stages)
{
    std::map<uint32_t, VkDescriptorType> bindings;
    for (const SpirvShader* shader : shaders)
    {
        if (!shader)
            continue;
        for (const ShaderBinding& b : ReflectBindings(shader->code))
        {
            if (b.set != 0)
            {
                pipeline.bindless = true;
                continue;
            }
            const uint32_t end = b.binding >= k_vulkanUavShift       ? k_vulkanUavShift + k_maxStorageSlots
                               : b.binding >= k_vulkanSamplerShift ? k_vulkanSamplerShift + k_maxSamplerSlots
                               : b.binding >= k_vulkanSrvShift     ? k_vulkanSrvShift + k_maxTextureSlots
                                                                   : k_vulkanCbvShift + k_maxConstantSlots;
            if (b.array || b.binding >= end)
            {
                SE_LOG_ERROR("RHI: shader resource '%s' (binding %u) %s", b.name.c_str(), b.binding,
                             b.array ? "is an array, which only set 1 may hold" : "is beyond the last slot");
                return false;
            }
            bindings[b.binding] = b.type;
        }
    }
    std::vector<VkDescriptorSetLayoutBinding> layout;
    pipeline.bindings.clear();
    for (const auto& [binding, type] : bindings)
    {
        layout.push_back({ binding, type, 1, stages, nullptr });
        pipeline.bindings.push_back({ binding, 0, type, {} });
    }
    VkDescriptorSetLayoutCreateInfo set = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    set.bindingCount = static_cast<uint32_t>(layout.size());
    set.pBindings = layout.data();
    if (!Check(vkCreateDescriptorSetLayout(m_context->device, &set, nullptr, &pipeline.setLayout), "descriptor layout"))
        return false;
    VkPipelineLayoutCreateInfo info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    const VkDescriptorSetLayout sets[] = { pipeline.setLayout, m_textureLayout };
    info.setLayoutCount = pipeline.bindless ? 2 : 1;
    info.pSetLayouts = sets;
    return Check(vkCreatePipelineLayout(m_context->device, &info, nullptr, &pipeline.layout), "pipeline layout");
}

VkBlendFactor ToVk(BlendFactor factor)
{
    constexpr VkBlendFactor k_factors[] = {
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
    };
    return k_factors[static_cast<size_t>(factor)];
}

// HLSL semantics ignore case.
bool SameSemantic(const char* a, const std::string& b)
{
    size_t i = 0;
    for (; a[i] && i < b.size(); ++i)
        if (std::toupper(static_cast<unsigned char>(a[i])) != std::toupper(static_cast<unsigned char>(b[i])))
            return false;
    return !a[i] && i == b.size();
}

// Fills `target` only when everything succeeds, so a failed reload keeps the old objects.
bool VulkanDevice::Build(const GraphicsPipelineDesc& desc, VulkanPipeline& target)
{
    const SpirvShader* vertex = Compile(desc.vertex, ShaderStage::Vertex);
    const SpirvShader* pixel = desc.pixel.Exists() ? Compile(desc.pixel, ShaderStage::Pixel) : nullptr;
    if (!vertex || (desc.pixel.Exists() && !pixel))
        return false;
    VulkanPipeline built(m_context);
    if (!CreateLayout(built, { vertex, pixel }, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT))
        return false;

    VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                                  { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = CreateModule(*vertex);
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = pixel ? CreateModule(*pixel) : VK_NULL_HANDLE;
    stages[0].pName = stages[1].pName = "main";

    std::vector<VkVertexInputAttributeDescription> attributes;
    for (const VertexAttribute& a : desc.attributes)
        for (const SpirvInput& input : vertex->inputs)
            if (input.semanticIndex == a.semanticIndex && SameSemantic(a.semantic, input.semantic))
                attributes.push_back({ input.location, a.stream, ToVk(a.format), a.offset });
    std::vector<VkVertexInputBindingDescription> streams;
    for (size_t i = 0; i < desc.streams.size(); ++i)
        streams.push_back({ static_cast<uint32_t>(i), desc.streams[i].stride,
                            desc.streams[i].perInstance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX });
    VkPipelineVertexInputStateCreateInfo input = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    input.vertexBindingDescriptionCount = static_cast<uint32_t>(streams.size());
    input.pVertexBindingDescriptions = streams.data();
    input.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributes.size());
    input.pVertexAttributeDescriptions = attributes.data();
    VkPipelineInputAssemblyStateCreateInfo assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    assembly.topology = desc.topology == Topology::LineList        ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                      : desc.topology == Topology::TriangleStrip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                                                                   : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    viewport.viewportCount = viewport.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    raster.depthClampEnable = !desc.raster.depthClip;
    raster.polygonMode = desc.raster.wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    raster.cullMode = desc.raster.cull == Cull::None  ? VK_CULL_MODE_NONE
                    : desc.raster.cull == Cull::Front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
    raster.frontFace = desc.raster.frontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    raster.depthBiasEnable = desc.raster.depthBias != 0 || desc.raster.slopeScaledDepthBias != 0.0f;
    raster.depthBiasConstantFactor = static_cast<float>(desc.raster.depthBias);
    raster.depthBiasClamp = desc.raster.depthBiasClamp;
    raster.depthBiasSlopeFactor = desc.raster.slopeScaledDepthBias;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo samples = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    depth.depthTestEnable = desc.depth.test || desc.depth.write;
    depth.depthWriteEnable = desc.depth.write;
    depth.depthCompareOp = desc.depth.test ? static_cast<VkCompareOp>(desc.depth.compare) : VK_COMPARE_OP_ALWAYS;

    VkPipelineColorBlendAttachmentState blends[k_maxColorTargets] = {};
    VkFormat formats[k_maxColorTargets] = {};
    // Depth-only pipelines declare one unused color target: without any, Mesa's CPU driver (25.0 to 25.3) applies
    // the blend state and write mask of target 0 to all targets of the pipelines after it.
    uint32_t targets = 1;
    for (uint32_t i = 0; i < k_maxColorTargets; ++i)
    {
        const BlendState& b = desc.blend[i];
        blends[i] = { b.enable, ToVk(b.srcColor), ToVk(b.dstColor), static_cast<VkBlendOp>(b.colorOp), ToVk(b.srcAlpha),
                      ToVk(b.dstAlpha), static_cast<VkBlendOp>(b.alphaOp), b.writeMask };
        formats[i] = ToVk(desc.colorFormats[i]);
        if (formats[i] != VK_FORMAT_UNDEFINED)
            targets = i + 1;
    }
    VkPipelineColorBlendStateCreateInfo blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    blend.attachmentCount = targets;
    blend.pAttachments = blends;
    const VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dynamic.dynamicStateCount = static_cast<uint32_t>(std::size(dynamics));
    dynamic.pDynamicStates = dynamics;

    VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    rendering.colorAttachmentCount = targets;
    rendering.pColorAttachmentFormats = formats;
    rendering.depthAttachmentFormat = ToVk(desc.depthFormat);
    VkGraphicsPipelineCreateInfo info = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering };
    info.stageCount = pixel ? 2 : 1;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = built.layout;
    const bool ok = stages[0].module && (!pixel || stages[1].module) &&
                    Check(vkCreateGraphicsPipelines(m_context->device, m_pipelineCache, 1, &info, nullptr, &built.pipeline),
                          "pipeline", desc.name);
    for (const auto& stage : stages)
        vkDestroyShaderModule(m_context->device, stage.module, nullptr);
    if (!ok)
        return false;
    m_context->Name(VK_OBJECT_TYPE_PIPELINE, Handle(built.pipeline), desc.name);
    std::swap(target.pipeline, built.pipeline); // built retires the old ones
    std::swap(target.layout, built.layout);
    std::swap(target.setLayout, built.setLayout);
    target.bindless = built.bindless;
    target.bindings = std::move(built.bindings);
    target.graphics = desc;
    return true;
}

bool VulkanDevice::Build(const ComputePipelineDesc& desc, VulkanPipeline& target)
{
    const SpirvShader* shader = Compile(desc.compute, ShaderStage::Compute);
    if (!shader)
        return false;
    VulkanPipeline built(m_context);
    if (!CreateLayout(built, { shader }, VK_SHADER_STAGE_COMPUTE_BIT))
        return false;
    VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = CreateModule(*shader);
    info.stage.pName = "main";
    info.layout = built.layout;
    const bool ok = info.stage.module &&
                    Check(vkCreateComputePipelines(m_context->device, m_pipelineCache, 1, &info, nullptr, &built.pipeline),
                          "pipeline", desc.name);
    vkDestroyShaderModule(m_context->device, info.stage.module, nullptr);
    if (!ok)
        return false;
    m_context->Name(VK_OBJECT_TYPE_PIPELINE, Handle(built.pipeline), desc.name);
    std::swap(target.pipeline, built.pipeline);
    std::swap(target.layout, built.layout);
    std::swap(target.setLayout, built.setLayout);
    target.bindless = built.bindless;
    target.bindings = std::move(built.bindings);
    target.compute = desc;
    return true;
}

void VulkanDevice::PollShaderReload(float deltaTime)
{
    m_reloadTimer += deltaTime;
    if (m_reloadTimer < k_reloadPollSeconds)
        return;
    m_reloadTimer = 0.0f;
    bool changed = false;
    for (auto& [key, shader] : m_shaders)
        if (shader.Changed())
        {
            SpirvShader code;
            shader.reloaded = m_compiler->Compile(std::filesystem::u8path(shader.desc.path), shader.desc.entry.c_str(),
                                                  shader.stage, Defines(shader.desc), code);
            shader.failed = !shader.reloaded;
            if (shader.reloaded)
            {
                SE_LOG_INFO("RHI: reloaded %s", key.c_str());
                shader.code = std::move(code);
                shader.Watch();
                changed = true;
            }
        }
    if (!changed)
        return;
    m_pipelines.erase(std::remove_if(m_pipelines.begin(), m_pipelines.end(),
                                     [](const std::weak_ptr<VulkanPipeline>& p) { return p.expired(); }),
                      m_pipelines.end());
    for (const auto& weak : m_pipelines)
    {
        const auto pipeline = weak.lock();
        // Both stages must match: with one broken, the old pair stays until it is fixed.
        if (pipeline->graphics && (HasFailed(pipeline->graphics->vertex, ShaderStage::Vertex) ||
                                   HasFailed(pipeline->graphics->pixel, ShaderStage::Pixel)))
            continue;
        if (pipeline->graphics && (IsReloaded(pipeline->graphics->vertex, ShaderStage::Vertex) ||
                                   IsReloaded(pipeline->graphics->pixel, ShaderStage::Pixel)))
            Build(GraphicsPipelineDesc(*pipeline->graphics), *pipeline);
        else if (pipeline->compute && IsReloaded(pipeline->compute->compute, ShaderStage::Compute))
            Build(ComputePipelineDesc(*pipeline->compute), *pipeline);
    }
    for (auto& [key, shader] : m_shaders)
        shader.reloaded = false;
}

// --- Device: timings -------------------------------------------------------------

size_t VulkanDevice::Stamp()
{
    Frame& frame = m_frames[m_frame];
    vkCmdWriteTimestamp2(Main(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, frame.queries, frame.stamps);
    return frame.stamps++;
}

size_t VulkanDevice::OpenScope(const char* name)
{
    Frame& frame = m_frames[m_frame];
    if (!m_inFrame || frame.stamps + 2 * (m_openScopes.size() + 1) > k_maxStamps)
    {
        m_openScopes.push_back(SIZE_MAX);
        return SIZE_MAX;
    }
    size_t index = 0;
    while (index < m_timings.size() && m_timings[index].name != name)
        ++index;
    if (index == m_timings.size())
    {
        m_timings.push_back({ name, 0.0f });
        m_sampled.push_back(false);
    }
    const size_t stamp = Stamp();
    m_openScopes.push_back(frame.scopes.size());
    frame.scopes.push_back({ index, stamp, stamp });
    return index;
}

void VulkanDevice::CloseScope()
{
    if (m_openScopes.empty())
        return;
    if (const size_t scope = m_openScopes.back(); scope != SIZE_MAX)
        m_frames[m_frame].scopes[scope].end = Stamp();
    m_openScopes.pop_back();
}

void VulkanDevice::CollectTimings(Frame& frame)
{
    m_ticks.resize(frame.stamps);
    const bool ready = frame.stamps > 0 &&
        vkGetQueryPoolResults(m_context->device, frame.queries, 0, frame.stamps, m_ticks.size() * sizeof(uint64_t),
                              m_ticks.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
    if (ready && !frame.scopes.empty())
    {
        const auto ms = [&](uint64_t begin, uint64_t end) {
            return static_cast<float>(static_cast<double>(end - begin) * m_properties.limits.timestampPeriod * 1e-6);
        };
        const auto smooth = [](float& average, float value, bool first) {
            average = first ? value : average + k_timingSmoothing * (value - average);
        };
        m_sums.assign(m_timings.size(), -1.0f); // a scope opened twice counts both
        uint64_t last = 0;
        for (const Scope& scope : frame.scopes)
        {
            m_sums[scope.timing] = (std::max)(m_sums[scope.timing], 0.0f) + ms(m_ticks[scope.begin], m_ticks[scope.end]);
            last = (std::max)(last, m_ticks[scope.end]);
        }
        for (size_t i = 0; i < m_sums.size(); ++i)
        {
            if (m_sums[i] < 0.0f && !m_sampled[i])
                continue; // first opened in a later frame
            smooth(m_timings[i].ms, (std::max)(m_sums[i], 0.0f), !m_sampled[i]);
            m_sampled[i] = true;
        }
        smooth(m_frameMs, ms(m_ticks[frame.scopes.front().begin], last), !m_haveSample);
        m_haveSample = true;
    }
    if (frame.stamps)
        vkResetQueryPool(m_context->device, frame.queries, 0, frame.stamps);
    frame.stamps = 0;
    frame.scopes.clear();
}

MemoryStats VulkanDevice::Memory()
{
    MemoryStats stats;
    stats.kinds = m_context->memoryKinds;
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;
    vmaGetMemoryProperties(m_context->allocator, &memory);
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> heaps = {};
    vmaSetCurrentFrameIndex(m_context->allocator, ++m_memoryQueries); // else it estimates from the last answer
    vmaGetHeapBudgets(m_context->allocator, heaps.data());
    for (uint32_t i = 0; i < memory->memoryHeapCount; ++i)
    {
        const VmaStatistics& own = heaps[i].statistics;
        stats.unused += own.blockBytes - own.allocationBytes;
        if (!m_memoryBudget)
            continue;
        if (!(memory->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
        {
            stats.system += heaps[i].usage;
            continue;
        }
        stats.used += heaps[i].usage;
        stats.budget += heaps[i].budget;
        stats.foreign += heaps[i].usage - (std::min)(heaps[i].usage, own.blockBytes);
    }
    return stats;
}

std::vector<MemoryUse> VulkanDevice::MemoryUses() const
{
    std::vector<MemoryUse> uses;
    for (const auto& [key, use] : m_context->memoryUses)
        if (use.count)
            uses.push_back(use);
    std::sort(uses.begin(), uses.end(), [](const MemoryUse& a, const MemoryUse& b) { return a.bytes > b.bytes; });
    return uses;
}

// --- Device: Dear ImGui ----------------------------------------------------------

bool VulkanDevice::InitImGui(ImGuiContext* context)
{
    ImGui::SetCurrentContext(context);
    ImGui_ImplVulkan_InitInfo info = {};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = m_instance;
    info.PhysicalDevice = m_physical;
    info.Device = m_context->device;
    info.QueueFamily = m_queueFamily;
    info.Queue = m_queue;
    info.DescriptorPoolSize = 4096; // thumbnails take one each
    info.MinImageCount = 2;
    info.ImageCount = (std::max)(static_cast<uint32_t>(m_images.size()), 3u);
    info.UseDynamicRendering = true;
    const VkFormat format = ToVk(m_format);
    info.PipelineInfoMain.PipelineRenderingCreateInfo = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &format;
    info.CheckVkResultFn = [](VkResult result) { Check(result, "ImGui"); };
    return m_context->imgui = ImGui_ImplVulkan_Init(&info);
}

void VulkanDevice::ShutdownImGui()
{
    WaitIdle();
    m_context->imgui = false;
    ImGui_ImplVulkan_Shutdown();
}

void VulkanDevice::DrawImGui()
{
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), Main());
    m_commands.InvalidateState();
}

uint64_t VulkanDevice::ImGuiTexture(const TextureView& view)
{
    const VkImageView image = GetView(view, ViewUse::Sampled);
    if (!image || !m_context->imgui)
        return 0;
    VkDescriptorSet& set = static_cast<VulkanTexture&>(*view.texture).imguiSets[image];
    if (!set)
        set = ImGui_ImplVulkan_AddTexture(m_defaultSampler, image, ReadLayout(IsDepth(view.texture->Desc().format)));
    return Handle(set);
}

} // namespace

std::unique_ptr<Device> CreateDevice(const DeviceDesc& desc)
{
    auto device = std::make_unique<VulkanDevice>();
    if (!device->Init(desc))
        return nullptr;
    return device;
}

} // namespace SE::Rhi
