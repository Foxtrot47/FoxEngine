#pragma once
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// Rendering hardware interface, shaped after Vulkan: pipelines hold all fixed state,
// each draw names every resource it reads, and barriers are explicit. Owners hold
// resources by shared_ptr, everything else by plain pointer: destroying a resource is
// safe at any time, because the backend frees it only once the GPU is done with it.
struct ImGuiContext;
struct SDL_Window;

namespace SE::Rhi {

constexpr uint32_t k_maxConstantSlots = 14;
constexpr uint32_t k_maxTextureSlots  = 64;
constexpr uint32_t k_maxSamplerSlots  = 16;
constexpr uint32_t k_maxStorageSlots  = 8;
constexpr uint32_t k_maxVertexStreams = 8;
constexpr uint32_t k_maxColorTargets  = 4;
constexpr uint32_t k_maxBindlessTextures = 16384;
// Offsets of constant and shader-read slices are multiples of this (Device::Upload sees to it).
constexpr uint64_t k_sliceAlignment   = 256;

enum class Format : uint8_t
{
    Unknown,
    R8_UNorm, RG8_UNorm,
    RGBA8_UNorm, RGBA8_UNorm_sRGB, BGRA8_UNorm, BGRA8_UNorm_sRGB, RGB10A2_UNorm,
    R16_UInt, R16_UNorm, R16_Float, RG16_Float, RGBA16_Float,
    R32_UInt, R32_Float, RG32_Float, RGB32_Float, RGBA32_Float,
    BC1_UNorm, BC1_UNorm_sRGB, BC2_UNorm, BC2_UNorm_sRGB, BC3_UNorm, BC3_UNorm_sRGB,
    BC4_UNorm, BC5_UNorm, BC6H_UFloat, BC7_UNorm, BC7_UNorm_sRGB,
    D16_UNorm, D32_Float,
};

struct FormatInfo
{
    uint8_t blockBytes; // bytes per texel, or per 4x4 block
    uint8_t blockSize;  // 1 or 4
    bool    depth;
};
FormatInfo GetFormatInfo(Format format);
// The same data read as sRGB or as stored; formats without such a pair return themselves.
Format ToSrgb(Format format);
Format ToLinear(Format format);

// Constant combines with nothing else; a structured buffer (stride > 0) not with Vertex, Index or Indirect.
enum class Usage : uint32_t
{
    None          = 0,
    ShaderRead    = 1 << 0, // sampled texture, structured or raw buffer
    Storage       = 1 << 1, // written by compute
    RenderTarget  = 1 << 2,
    DepthStencil  = 1 << 3,
    Constant      = 1 << 4,
    Vertex        = 1 << 5,
    Index         = 1 << 6,
    Indirect      = 1 << 7,
    CopySource    = 1 << 8,
    CopyDest      = 1 << 9,
    RayTracing    = 1 << 10, // builds an AccelerationStructure or has a Device::Address; ignored without Device::RayTracing
};
constexpr Usage operator|(Usage a, Usage b) { return static_cast<Usage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b)); }
constexpr bool Has(Usage set, Usage bit) { return (static_cast<uint32_t>(set) & static_cast<uint32_t>(bit)) != 0; }

// What a resource is used for between two barriers.
enum class State : uint8_t
{
    // Contents may be discarded. As `before` in a barrier it still waits for every earlier use
    // of the resource, reads included, so a target can be rewritten each frame from Undefined.
    Undefined,
    ShaderRead, Storage, RenderTarget, DepthWrite, DepthRead,
    VertexIndex, Indirect, CopySource, CopyDest, Present,
};

// Counts what the application still holds. A device reports leftovers when it is destroyed,
// before they crash.
class Counted
{
public:
    static int Live();
protected:
    // Out of line: the count must be one for all shared libraries.
    Counted();
    ~Counted();
    Counted(const Counted&) = delete;
    Counted& operator=(const Counted&) = delete;
};

// --- Resources -------------------------------------------------------------------

struct BufferDesc
{
    uint64_t    size   = 0;
    uint32_t    stride = 0; // element size of a structured buffer, 0 for others
    Usage       usage  = Usage::None;
    std::string name;
};

class Buffer : Counted
{
public:
    virtual ~Buffer() = default;
    const BufferDesc& Desc() const { return m_desc; }
    // VkBuffer.
    virtual void* Native() const = 0;
protected:
    explicit Buffer(const BufferDesc& desc) : m_desc(desc) {}
    BufferDesc m_desc;
};
using BufferPtr = std::shared_ptr<Buffer>;

struct TextureDesc
{
    uint32_t    width     = 1;
    uint32_t    height    = 1;
    uint32_t    mipLevels = 1;
    uint32_t    layers    = 1; // 6 per cube
    Format      format    = Format::Unknown;
    Usage       usage     = Usage::ShaderRead;
    bool        cube      = false;
    std::string name;
};

struct TextureData
{
    const void* pixels     = nullptr;
    uint32_t    rowPitch   = 0;
    uint32_t    slicePitch = 0;
};

class Texture : Counted
{
public:
    virtual ~Texture() = default;
    const TextureDesc& Desc() const { return m_desc; }
    // VkImage: for FSR.
    virtual void* Native() const = 0;
protected:
    explicit Texture(const TextureDesc& desc) : m_desc(desc) {}
    TextureDesc m_desc;
};
using TexturePtr = std::shared_ptr<Texture>;

constexpr uint32_t k_all = ~0u;

// Texture2D reads textures with one layer; arrays are read as Texture2DArray or Cube.
// Render targets, depth attachments and storage use one mip, firstMip; attachments ignore the type.
enum class ViewType : uint8_t { Texture2D, Texture2DArray, Cube };

// Part of a texture, optionally read in the other member of an sRGB pair. Does not own it.
struct TextureView
{
    TextureView() = default;
    TextureView(Texture* t) : texture(t) {}
    TextureView(const TexturePtr& t) : texture(t.get()) {}

    Texture*   texture    = nullptr;
    Format     format     = Format::Unknown; // Unknown: the texture's own
    ViewType   type       = ViewType::Texture2D;
    uint32_t   firstMip   = 0;
    uint32_t   mipCount   = k_all;
    uint32_t   firstLayer = 0;
    uint32_t   layerCount = 1;
};

enum class Filter : uint8_t { Point, Linear, Anisotropic };
enum class AddressMode : uint8_t { Wrap, Clamp, Border, Mirror };
enum class Compare : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };

struct SamplerDesc
{
    Filter      filter        = Filter::Linear;
    Filter      mipFilter     = Filter::Linear; // Point or Linear
    AddressMode addressU      = AddressMode::Wrap;
    AddressMode addressV      = AddressMode::Wrap;
    uint32_t    maxAnisotropy = 1;
    float       mipBias       = 0.0f;
    float       maxLod        = 1000.0f;
    bool        comparison    = false;
    Compare     compare       = Compare::Never;
    bool        borderWhite   = false; // Border: opaque white instead of transparent black
};

class Sampler : Counted
{
public:
    virtual ~Sampler() = default;
};
using SamplerPtr = std::shared_ptr<Sampler>;

// --- Pipelines -------------------------------------------------------------------

// A shader entry point; the backend compiles it for its own bytecode.
struct ShaderDesc
{
    std::string path;  // "Engine/Shaders/Basic.hlsl"
    std::string entry; // "" without `spirv` = no such stage
    std::vector<std::pair<std::string, std::string>> defines;
    // Compiled already: entry point "main", bindings numbered as in SpirvCompiler.h. `path` is then only its unique name.
    std::shared_ptr<const std::vector<uint32_t>> spirv;

    bool Exists() const { return !entry.empty() || spirv; }
};

// Matched to the shader input by semantic (SPIR-V: through Slang's reflection).
struct VertexAttribute
{
    const char* semantic; // string literal
    uint32_t    semanticIndex;
    Format      format;
    uint32_t    offset;
    uint32_t    stream;
};

struct VertexStream
{
    uint32_t stride      = 0;
    bool     perInstance = false;
};

enum class Topology : uint8_t { TriangleList, TriangleStrip, LineList };
enum class Cull : uint8_t { None, Front, Back };
enum class BlendFactor : uint8_t
{
    Zero, One, SrcColor, InvSrcColor, DstColor, InvDstColor, SrcAlpha, InvSrcAlpha, DstAlpha, InvDstAlpha,
};
enum class BlendOp : uint8_t { Add, Subtract, RevSubtract, Min, Max };

struct RasterState
{
    Cull  cull                  = Cull::Back;
    bool  frontCounterClockwise = false;
    bool  wireframe             = false;
    bool  depthClip             = true;
    int   depthBias             = 0;
    float slopeScaledDepthBias  = 0.0f;
    float depthBiasClamp        = 0.0f;
};

struct DepthState
{
    bool    test    = false;
    bool    write   = false;
    Compare compare = Compare::LessEqual;
};

struct BlendState
{
    bool        enable    = false;
    BlendFactor srcColor  = BlendFactor::One;
    BlendFactor dstColor  = BlendFactor::Zero;
    BlendOp     colorOp   = BlendOp::Add;
    BlendFactor srcAlpha  = BlendFactor::One;
    BlendFactor dstAlpha  = BlendFactor::Zero;
    BlendOp     alphaOp   = BlendOp::Add;
    uint8_t     writeMask = 0xF; // RGBA in bits 0-3
};

struct GraphicsPipelineDesc
{
    ShaderDesc                   vertex;
    ShaderDesc                   pixel; // no entry: depth only
    std::vector<VertexAttribute> attributes;
    std::vector<VertexStream>    streams;
    Topology                     topology = Topology::TriangleList;
    RasterState                  raster;
    DepthState                   depth;
    BlendState                   blend[k_maxColorTargets];
    Format                       colorFormats[k_maxColorTargets] = {};
    Format                       depthFormat = Format::Unknown;
    std::string                  name;
};

struct ComputePipelineDesc
{
    ShaderDesc  compute;
    std::string name;
};

class Pipeline
{
public:
    virtual ~Pipeline() = default;
};
using PipelinePtr = std::shared_ptr<Pipeline>;

// --- Commands --------------------------------------------------------------------

// Part of a buffer. Slices from Device::Upload live until the end of the frame.
struct BufferSlice
{
    Buffer*  buffer = nullptr;
    uint64_t offset = 0;
    uint64_t size   = 0;
};

// Triangles to trace rays against. The buffers need Usage::RayTracing.
struct RayTriangles
{
    BufferSlice positions; // three floats every `stride` bytes
    uint32_t    stride = 0;
    BufferSlice indices;   // 32-bit, counted from the start of `positions`
    bool        opaque = true; // false: hits are candidates that the shader accepts or rejects
};

// What rays are traced against: the triangles of one mesh, or a scene of placed meshes.
class AccelerationStructure : Counted
{
public:
    virtual ~AccelerationStructure() = default;
    virtual uint64_t Size() const = 0; // bytes; a mesh shrinks some frames after it was built
};
using AccelerationStructurePtr = std::shared_ptr<AccelerationStructure>;

struct RayInstance
{
    const AccelerationStructure* mesh = nullptr;
    float    transform[3][4] = {}; // world position = transform * (x, y, z, 1)
    uint32_t id   = 0;             // InstanceID() in the shader, 24 bits
    uint8_t  mask = 0xFF;          // rays whose mask shares no bit pass through
};

// Fixed-capacity list, so describing a draw never allocates.
template <class T, uint32_t N>
class InlineList
{
public:
    void Add(const T& item)
    {
        assert(m_count < N);
        if (m_count < N)
            m_items[m_count++] = item;
    }
    void Clear() { m_count = 0; }
    const T* begin() const { return m_items; }
    const T* end() const { return m_items + m_count; }
    uint32_t Count() const { return m_count; }
    const T& operator[](uint32_t i) const { return m_items[i]; }

private:
    T        m_items[N];
    uint32_t m_count = 0;
};

// Resources by HLSL register. See CommandList::SetBindings.
class Bindings
{
public:
    Bindings& Constants(uint32_t slot, const BufferSlice& slice)     { constants.Add({ slot, slice }); return *this; }      // b
    Bindings& Texture(uint32_t slot, const TextureView& view)        { textures.Add({ slot, view }); return *this; }        // t
    Bindings& Buffer(uint32_t slot, const BufferSlice& slice)        { buffers.Add({ slot, slice }); return *this; }        // t
    Bindings& Sampler(uint32_t slot, const SamplerPtr& sampler)      { samplers.Add({ slot, sampler.get() }); return *this; } // s
    Bindings& StorageTexture(uint32_t slot, const TextureView& view) { storageTextures.Add({ slot, view }); return *this; } // u
    Bindings& StorageBuffer(uint32_t slot, const BufferSlice& slice) { storageBuffers.Add({ slot, slice }); return *this; } // u

    // The shader's RaytracingAccelerationStructure (t, whichever register); without one every ray misses.
    Bindings& RayScene(const AccelerationStructurePtr& scene)        { rayScene = scene.get(); return *this; }

    struct TextureBinding { uint32_t slot = 0; TextureView view; };
    struct BufferBinding  { uint32_t slot = 0; BufferSlice slice; };
    struct SamplerBinding { uint32_t slot = 0; Rhi::Sampler* sampler = nullptr; };

    InlineList<BufferBinding, k_maxConstantSlots> constants;
    InlineList<TextureBinding, 40>                textures;
    InlineList<BufferBinding, 16>                 buffers;
    InlineList<SamplerBinding, k_maxSamplerSlots> samplers;
    InlineList<TextureBinding, k_maxStorageSlots> storageTextures;
    InlineList<BufferBinding, k_maxStorageSlots>  storageBuffers;
    const AccelerationStructure*                  rayScene = nullptr;
};

enum class LoadOp : uint8_t { Load, Clear, Discard };

enum class StoreOp : uint8_t { Store, Discard };

struct ColorAttachment
{
    TextureView view;
    LoadOp      load     = LoadOp::Load;
    float       clear[4] = {};
};

struct DepthAttachment
{
    TextureView view;
    LoadOp      load     = LoadOp::Load;
    float       clear    = 1.0f;
    bool        readOnly = false; // State::DepthRead: may be sampled in the same pass
    StoreOp     store    = StoreOp::Store;
};

struct RenderPassDesc
{
    InlineList<ColorAttachment, k_maxColorTargets> colors;
    DepthAttachment                                depth;
};

struct Viewport
{
    float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f, minDepth = 0.0f, maxDepth = 1.0f;
};

struct Rect
{
    int32_t x = 0, y = 0;
    uint32_t width = 0, height = 0;
};

struct Barrier
{
    Texture* texture = nullptr; // or buffer
    Buffer*  buffer  = nullptr;
    State    before  = State::Undefined;
    State    after   = State::Undefined;
    uint32_t firstMip = 0,   mipCount   = k_all;
    uint32_t firstLayer = 0, layerCount = k_all;
};

// One indexed draw as the GPU reads it from an indirect buffer (VkDrawIndexedIndirectCommand).
struct DrawArguments
{
    uint32_t indexCount    = 0;
    uint32_t instanceCount = 0;
    uint32_t firstIndex    = 0;
    int32_t  vertexOffset  = 0;
    uint32_t firstInstance = 0;
};

// Data copied back from the GPU, available some frames after it was requested.
class Readback
{
public:
    virtual ~Readback() = default;
    // Null while the GPU is still working. `wait` blocks for it, which needs the copy to have
    // been submitted: after Device::EndFrame or Device::Submit.
    virtual const void* Data(bool wait = false) = 0;
    virtual uint32_t RowPitch() const = 0;
};
using ReadbackPtr = std::shared_ptr<Readback>;

class CommandList
{
public:
    virtual ~CommandList() = default;

    // Outside render passes, like every copy, clear and dispatch.
    virtual void Barriers(const Barrier* barriers, uint32_t count) = 0;

    // Sets the viewport and scissor to the whole target.
    virtual void BeginRenderPass(const RenderPassDesc& desc) = 0;
    virtual void EndRenderPass() = 0;
    virtual void SetViewport(const Viewport& viewport) = 0;
    virtual void SetScissor(const Rect& rect) = 0;

    // The pipeline comes first: it decides which stages bindings and vertex strides apply to.
    virtual void SetPipeline(const PipelinePtr& pipeline) = 0;
    // What a draw or dispatch reads: the pass bindings, overridden slot by slot by its own
    // bindings. A slot in neither reads as zero, whatever an earlier draw used. Each call
    // replaces the previous bindings of its kind; Barriers, BeginRenderPass and
    // EndRenderPass drop both. Pass bindings come first: setting them drops the draw's own. Storage
    // slots are for dispatches only.
    virtual void SetPassBindings(const Bindings& bindings) = 0;
    virtual void SetBindings(const Bindings& bindings) = 0;
    virtual void SetVertexBuffer(uint32_t stream, const BufferSlice& slice) = 0;
    virtual void SetIndexBuffer(const BufferSlice& slice, Format format) = 0;

    virtual void Draw(uint32_t vertexCount, uint32_t instanceCount = 1, uint32_t firstVertex = 0,
                      uint32_t firstInstance = 0) = 0;
    virtual void DrawIndexed(uint32_t indexCount, uint32_t instanceCount = 1, uint32_t firstIndex = 0,
                             int32_t vertexOffset = 0, uint32_t firstInstance = 0) = 0;
    // One draw per DrawArguments in the slice.
    virtual void DrawIndexedIndirect(const BufferSlice& arguments) = 0;
    virtual void Dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;

    // Replaces the contents of a structure from Device::CreateRayScene, between render passes. Shaders after
    // this call may trace against it, with no barrier. It must be rebuilt in every frame that traces.
    virtual void BuildRayScene(AccelerationStructure& scene, const RayInstance* instances, uint32_t count) = 0;

    // The buffer is in State::Storage and stays there; a barrier must follow before it is used.
    virtual void ClearStorageBuffer(Buffer& buffer, uint32_t value) = 0;
    // Copies expect State::CopySource and State::CopyDest.
    virtual void CopyBuffer(Buffer& dst, uint64_t dstOffset, const BufferSlice& src) = 0;
    virtual void CopyTexture(Texture& dst, Texture& src) = 0;
    virtual void CopyTextureRegion(Texture& dst, uint32_t dstMip, uint32_t dstLayer, uint32_t dstX, uint32_t dstY,
                                   Texture& src, uint32_t srcMip, uint32_t srcLayer, const Rect& srcRect) = 0;
    // Fills every mip from mip 0; needs Usage::ShaderRead and RenderTarget. The whole texture goes from `before` to State::ShaderRead.
    virtual void GenerateMips(Texture& texture, State before) = 0;
    // The source is in State::CopySource.
    virtual ReadbackPtr ReadTexture(Texture& texture, uint32_t mip = 0, uint32_t layer = 0) = 0;
    virtual ReadbackPtr ReadBuffer(const BufferSlice& slice) = 0;

    // Named scopes in RenderDoc and in Device::GpuTimings. They nest.
    virtual void BeginScope(const char* name) = 0;
    virtual void EndScope() = 0;

    // VkCommandBuffer: for FSR. Call InvalidateState when the
    // outside code is done; the pipeline, bindings, buffers, viewport and scissor must then be set again. Inside a
    // render pass its attachments stay.
    virtual void* Native() = 0;
    virtual void InvalidateState() = 0;
};

// Scope that ends when it leaves its block.
class GpuScope
{
public:
    GpuScope(CommandList& commands, const char* name) : m_commands(commands) { m_commands.BeginScope(name); }
    ~GpuScope() { m_commands.EndScope(); }
    GpuScope(const GpuScope&) = delete;
    GpuScope& operator=(const GpuScope&) = delete;
private:
    CommandList& m_commands;
};

class GeometryPool;

// Targets are the images the GPU writes; Upload is staging and readback.
enum class MemoryKind : uint8_t { Textures, Targets, Geometry, RayTracing, Upload, Other, Count };
constexpr size_t k_memoryKinds = static_cast<size_t>(MemoryKind::Count);
const char* ToString(MemoryKind kind); // "textures", "ray_tracing", ...

struct MemoryUse
{
    MemoryKind  kind = MemoryKind::Other;
    std::string name;
    uint64_t    bytes = 0;
    uint32_t    count = 0;
};

struct MemoryStats // bytes
{
    std::array<uint64_t, k_memoryKinds> kinds = {}; // live resources
    uint64_t unused = 0;  // in blocks the allocator holds, without a resource
    // Zero where the driver does not report them:
    uint64_t foreign = 0; // graphics memory from elsewhere: FSR, frame generation, the swap chain, the driver
    uint64_t used = 0;    // graphics memory of this process
    uint64_t budget = 0;  // what it may use before the system moves memory out
    uint64_t system = 0;  // system memory the GPU can reach
};

// What a frame generator needs to know of the frame being drawn.
struct GenerateFrameDesc
{
    Texture* depth = nullptr;         // State::ShaderRead, like the next one
    Texture* motionVectors = nullptr; // current - previous position, in UV
    float    jitter[2] = {};          // of the camera, in pixels of `depth`
    float    frameTimeSeconds = 0.0f;
    float    cameraNear = 0.0f, cameraFar = 0.0f, cameraFovY = 0.0f; // radians
    float    cameraPosition[3] = {}, cameraRight[3] = {}, cameraUp[3] = {}, cameraForward[3] = {};
    bool     reset = false;           // nothing in common with the frame before
};

// --- Device ----------------------------------------------------------------------

class Device
{
public:
    virtual ~Device() = default;

    // Starts in State::Storage with that usage, else ShaderRead, else VertexIndex.
    virtual BufferPtr   CreateBuffer(const BufferDesc& desc, const void* data = nullptr) = 0;
    // `data` holds every mip of layer 0, then of layer 1, ..., or only mip 0 of each layer (follow
    // with GenerateMips). The texture starts in State::ShaderRead, or in Undefined without data.
    virtual TexturePtr  CreateTexture(const TextureDesc& desc, const std::vector<TextureData>& data = {}) = 0;
    virtual SamplerPtr  CreateSampler(const SamplerDesc& desc) = 0; // cached by desc
    // Where shaders find this view in `[[vk::binding(0, 1)]] Texture2D g_textures[] : register(t0, space1)`, for as long as
    // the texture lives; 0, which reads as zero, for no texture. It must be in State::ShaderRead when used.
    virtual uint32_t    TextureIndex(const TextureView& view) = 0;
    // Null when a shader does not compile (logged). Shaders are compiled once per file, entry
    // point and defines.
    virtual PipelinePtr CreatePipeline(const GraphicsPipelineDesc& desc) = 0;
    virtual PipelinePtr CreatePipeline(const ComputePipelineDesc& desc) = 0;

    // Rebuilds pipelines whose shader files changed, in place; call once per frame. A shader that
    // does not compile is logged and the old one stays.
    virtual void PollShaderReload(float deltaTime) = 0;

    // Copies `data` into this frame's ring for one of Constant, ShaderRead, Vertex, Index, Indirect or CopySource.
    virtual BufferSlice Upload(const void* data, uint64_t size, Usage usage) = 0;
    template <class T>
    BufferSlice Constants(const T& value)
    {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T) % 16 == 0, "constant buffers are 16-byte multiples");
        return Upload(&value, sizeof(T), Usage::Constant);
    }

    // Writes part of a buffer that nothing submitted or recorded so far uses, before this frame's commands run.
    // False when there is no memory left for the copy.
    virtual bool FillBuffer(Buffer& buffer, uint64_t offset, const void* data, uint64_t size) = 0;
    // Runs `action` once the GPU has finished everything recorded so far; never when the device goes first.
    virtual void WhenGpuIsDone(std::function<void()> action) = 0;
    virtual GeometryPool& Geometries() = 0;

    // Whether shaders can trace rays (RayQuery). Without it the next two return null.
    virtual bool RayTracing() const = 0;
    // One geometry index per element. Ready for this frame's commands; the buffers are read before
    // those run, after any FillBuffer.
    virtual AccelerationStructurePtr CreateRayMesh(const std::vector<RayTriangles>& parts, const std::string& name) = 0;
    virtual AccelerationStructurePtr CreateRayScene(const std::string& name) = 0;
    // Where shaders find the data (vk::RawBufferLoad), for as long as the buffer lives. Needs
    // Usage::RayTracing and ray tracing.
    virtual uint64_t Address(const BufferSlice& slice) = 0;

    // The command list being recorded this frame.
    virtual CommandList& Commands() = 0;
    // Hands what is recorded so far to the GPU without presenting; outside render passes.
    // Recording continues with no pipeline or bindings set.
    virtual void Submit() = 0;

    // A frame that cannot be shown (minimized window) is drawn all the same, at the last size. False when there is
    // nothing to draw to: skip the frame, or stop when the device IsLost.
    virtual bool BeginFrame() = 0;
    virtual void EndFrame(bool vsync = true) = 0; // submits and presents
    // Valid from BeginFrame to EndFrame: State::Undefined at first, State::Present at the end.
    // Null without a window, unless DeviceDesc::offscreen.
    virtual Texture* BackBuffer() = 0;
    // RGBA8_UNorm or BGRA8_UNorm, fixed for the life of the device.
    virtual Format BackBufferFormat() const = 0;
    // From the next frame on. A window's own size decides; only an offscreen device takes this one.
    virtual void Resize(uint32_t width, uint32_t height) = 0;
    // The GPU hung, was removed or got a new driver: nothing can be drawn with this device any more.
    virtual bool IsLost() const = 0;
    // Shows a generated frame between every two rendered ones, from the next frame on; needs a window. True while it runs.
    virtual bool SetFrameGeneration(bool enabled) = 0;
    // Each frame while it runs, outside render passes: the back buffer (State::RenderTarget) holds the scene, still
    // without the user interface. A frame without this call is shown alone. The pipeline and bindings must then be set again.
    virtual void GenerateFrame(const GenerateFrameDesc& desc) = 0;
    virtual void WaitIdle() = 0;
    // Errors and warnings the validation layer has reported so far (logged); -1 without the layer.
    virtual int ValidationMessages() = 0;

    // Smoothed milliseconds of each scope, in the order first seen, and from the start of the first to the end of the last.
    struct ScopeTiming { std::string name; float ms = 0.0f; };
    virtual const std::vector<ScopeTiming>& GpuTimings() const = 0;
    virtual float GpuFrameMs() const = 0;
    virtual MemoryStats Memory() = 0;
    // What the live resources take, largest first; resources of one kind and name count together.
    virtual std::vector<MemoryUse> MemoryUses() const = 0;
    virtual std::string AdapterName() const = 0;

    // Windows' id of the adapter (a LUID), for the system's own GPU counters; 0 when unknown.
    virtual uint64_t AdapterLuid() const = 0;

    // Dear ImGui's renderer. DrawImGui draws ImGui::GetDrawData inside a render pass on a
    // target of BackBufferFormat; the pipeline and bindings must then be set again.
    // Draws the caller's context: a shared library has its own copy of Dear ImGui, with its own current one.
    virtual bool InitImGui(ImGuiContext* context) = 0;
    virtual void ShutdownImGui() = 0;
    virtual void BeginImGuiFrame() = 0;
    virtual void DrawImGui() = 0;
    // ImTextureID for ImGui::Image: a VkDescriptorSet.
    virtual uint64_t ImGuiTexture(const TextureView& view) = 0;
    // VulkanNative* (RHI/Vulkan/VulkanNative.h): for FSR.
    virtual void* Native() = 0;
};

// Copies mip 0 of layer 0 out and submits, so Data(true) can wait for it: for screenshots.
// Outside render passes; that part of the texture is in `state` before and after.
ReadbackPtr ReadNow(Device& device, Texture& texture, State state);
// Copies RGBA8 or BGRA8 pixels as opaque RGBA8: for images on disk.
void CopyOpaqueRgba(uint8_t* dst, const uint8_t* src, size_t pixels, Format format);

struct DeviceDesc
{
    SDL_Window* window = nullptr; // null = no swap chain (tests)
    uint32_t    width  = 0;
    uint32_t    height = 0;
    bool        offscreen = false; // the back buffer is an image of this size, not the window's
    bool        debug  = false; // Vulkan's validation layer
    bool        rayTracing = true; // false: as on a GPU without it
    uint64_t    memoryLimit = 0; // bytes of each memory heap to use at most, to run as on a smaller card; 0 = all
    // Where to keep compiled shaders and pipelines for the next run; empty = nowhere.
    std::filesystem::path cacheDirectory;
};

// Null (and a log entry) when the machine cannot run it. The window needs SDL_WINDOW_VULKAN.
std::unique_ptr<Device> CreateDevice(const DeviceDesc& desc);

} // namespace SE::Rhi
