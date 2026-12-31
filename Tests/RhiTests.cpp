#include "Engine/RHI/GeometryPool.h"
#include "Engine/RHI/RenderGraph.h"
#include "Engine/Renderer/Denoiser.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <algorithm>
#include <array>
#include <vector>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>

using namespace SE::Rhi;

namespace {

constexpr uint32_t k_size = 8;

void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

struct Float4 { float r, g, b, a; };
struct Pixel { uint8_t r, g, b, a; };

bool Near(Pixel p, int r, int g, int b, int a, int tolerance = 1)
{
    return std::abs(p.r - r) <= tolerance && std::abs(p.g - g) <= tolerance && std::abs(p.b - b) <= tolerance &&
           std::abs(p.a - a) <= tolerance;
}

ShaderDesc Shader(const char* entry) { return { "Tests/Shaders/RhiTest.hlsl", entry, {} }; }

class Fixture
{
public:
    explicit Fixture(Device& d) : device(d), commands(d.Commands())
    {
        TextureDesc desc;
        desc.width = desc.height = k_size;
        desc.format = Format::RGBA8_UNorm;
        desc.usage = Usage::RenderTarget | Usage::ShaderRead | Usage::CopySource;
        desc.name = "target";
        target = device.CreateTexture(desc);
        Require(target != nullptr, "render target");
    }

    PipelinePtr Fullscreen(const char* pixel, const BlendState& blend = {}, Format format = Format::RGBA8_UNorm)
    {
        GraphicsPipelineDesc desc;
        desc.vertex = Shader("VS_Main");
        desc.pixel = Shader(pixel);
        desc.raster.cull = Cull::None;
        desc.blend[0] = blend;
        desc.colorFormats[0] = format;
        desc.name = pixel;
        PipelinePtr pipeline = device.CreatePipeline(desc);
        Require(pipeline != nullptr, pixel);
        return pipeline;
    }

    void Move(Texture& texture, State before, State after)
    {
        const Barrier barrier = { &texture, nullptr, before, after };
        commands.Barriers(&barrier, 1);
    }

    void Move(Buffer& buffer, State before, State after)
    {
        const Barrier barrier = { nullptr, &buffer, before, after };
        commands.Barriers(&barrier, 1);
    }

    void Begin(LoadOp load = LoadOp::Clear)
    {
        Move(*target, State::Undefined, State::RenderTarget);
        RenderPassDesc pass;
        pass.colors.Add({ target, load, { 0, 0, 0, 0 } });
        commands.BeginRenderPass(pass);
    }

    void End()
    {
        commands.EndRenderPass();
        Move(*target, State::RenderTarget, State::CopySource);
    }

    // Reads one texel of a texture in State::CopySource.
    template <class T>
    T ReadTexel(Texture& texture, uint32_t x = 0, uint32_t y = 0, uint32_t mip = 0, uint32_t layer = 0)
    {
        const ReadbackPtr readback = commands.ReadTexture(texture, mip, layer);
        device.Submit();
        const auto* bytes = static_cast<const uint8_t*>(readback->Data(true));
        Require(bytes != nullptr, "readback");
        T value;
        std::memcpy(&value, bytes + y * readback->RowPitch() + x * sizeof(T), sizeof(T));
        return value;
    }

    Pixel Read(uint32_t x, uint32_t y) { return ReadTexel<Pixel>(*target, x, y); }

    Device&      device;
    CommandList& commands;
    TexturePtr   target;
};

void TestConstantsAndRing(Fixture& f)
{
    const PipelinePtr pipeline = f.Fullscreen("PS_Constant");
    f.Begin();
    f.commands.SetPipeline(pipeline);
    // 20,000 slices of 256 bytes overflow several pages; the first must keep its contents.
    const BufferSlice first = f.device.Constants(Float4{ 1, 0.5f, 0, 1 });
    for (int i = 0; i < 20000; ++i)
        f.device.Constants(Float4{ 0, 0, 1, 1 });
    f.commands.SetScissor({ 0, 0, k_size / 2, k_size });
    f.commands.SetBindings(Bindings().Constants(1, first));
    f.commands.Draw(3);
    f.commands.SetScissor({ k_size / 2, 0, k_size / 2, k_size });
    f.commands.SetBindings(Bindings().Constants(1, f.device.Constants(Float4{ 0, 1, 0, 1 })));
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(1, 1), 255, 128, 0, 255), "the first slice survives a full ring");
    Require(Near(f.Read(6, 6), 0, 255, 0, 255), "a later slice and the scissor apply");
}

void TestNullSlots(Fixture& f)
{
    // Fill slot 5 in one draw; the next draw does not list it, so it must read zero.
    const Pixel white[1] = { { 255, 255, 255, 255 } };
    TextureDesc desc;
    desc.format = Format::RGBA8_UNorm;
    const TexturePtr image = f.device.CreateTexture(desc, { { white, 4, 4 } });
    const Float4 colors[2] = { { 0, 0, 0, 0 }, { 1, 0, 0, 0 } };
    const BufferSlice slice = f.device.Upload(colors, sizeof(colors), Usage::ShaderRead);
    const PipelinePtr pipeline = f.Fullscreen("PS_Null");
    f.Begin();
    f.commands.SetPipeline(pipeline);
    f.commands.SetBindings(Bindings().Buffer(3, slice).Texture(5, image));
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(3, 3), 255, 255, 0, 255), "structured slice and texture are read");
    f.Begin();
    f.commands.SetPipeline(pipeline);
    f.commands.SetBindings(Bindings().Buffer(3, slice));
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(3, 3), 255, 0, 0, 255), "a slot missing from the bindings reads zero");
}

void TestBindless(Fixture& f)
{
    const PipelinePtr pipeline = f.Fullscreen("PS_Bindless");
    const auto create = [&](Pixel color) {
        TextureDesc desc;
        desc.format = Format::RGBA8_UNorm;
        return f.device.CreateTexture(desc, { { &color, 4, 4 } });
    };
    const auto draw = [&](uint32_t index) {
        f.Begin();
        f.commands.SetPipeline(pipeline);
        f.commands.SetBindings(Bindings().Constants(1, f.device.Constants(Float4{ float(index), 0, 0, 0 })));
        f.commands.Draw(3);
        f.End();
    };
    const TexturePtr red = create({ 255, 0, 0, 255 });
    TexturePtr green = create({ 0, 255, 0, 255 });
    const uint32_t redIndex = f.device.TextureIndex(red), greenIndex = f.device.TextureIndex(green);
    Require(redIndex && greenIndex && redIndex != greenIndex && f.device.TextureIndex(red) == redIndex, "each view keeps one index");
    TextureView srgb = red;
    srgb.format = Format::RGBA8_UNorm_sRGB;
    Require(f.device.TextureIndex(srgb) != redIndex, "another view has another index");
    Require(f.device.TextureIndex({}) == 0, "no texture is index 0");

    draw(greenIndex);
    // Destroyed while the draw is still to run: its index stays taken, so blue gets another.
    green.reset();
    const TexturePtr blue = create({ 0, 0, 255, 255 });
    const uint32_t blueIndex = f.device.TextureIndex(blue);
    Require(blueIndex != greenIndex, "an index in use is not given away");
    Require(Near(f.Read(3, 3), 0, 255, 0, 255), "a destroyed texture stays readable until the GPU is done");
    draw(redIndex);
    Require(Near(f.Read(3, 3), 255, 0, 0, 255), "red by index");
    draw(blueIndex);
    Require(Near(f.Read(3, 3), 0, 0, 255, 255), "blue by index");
    draw(0);
    Require(Near(f.Read(3, 3), 0, 0, 0, 0), "index 0 reads zero");
}

// Indices of destroyed textures come back in a later frame.
void TestBindlessReuse(Fixture& f)
{
    const PipelinePtr pipeline = f.Fullscreen("PS_Bindless");
    const auto create = [&](Pixel color) {
        TextureDesc desc;
        desc.format = Format::RGBA8_UNorm;
        return f.device.CreateTexture(desc, { { &color, 4, 4 } });
    };
    Require(f.device.BeginFrame(), "a frame");
    const uint32_t old = f.device.TextureIndex(create({ 255, 0, 0, 255 })); // destroyed at once
    for (int frame = 0; frame < 2; ++frame) // the frame that ends after the GPU is done gives it back
    {
        f.device.EndFrame();
        f.device.WaitIdle();
        Require(f.device.BeginFrame(), "the next frame");
    }
    std::vector<TexturePtr> textures;
    uint32_t index = 0;
    for (int i = 0; i < 64 && index != old; ++i)
        index = f.device.TextureIndex(textures.emplace_back(create({ 0, 0, 255, 255 })));
    Require(index == old, "a free index is used again");
    f.Begin();
    f.commands.SetPipeline(pipeline);
    f.commands.SetBindings(Bindings().Constants(1, f.device.Constants(Float4{ float(index), 0, 0, 0 })));
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(3, 3), 0, 0, 255, 255), "and shows the new texture");
    f.device.EndFrame();
    f.device.WaitIdle();
}

void TestPassBindings(Fixture& f)
{
    const PipelinePtr pipeline = f.Fullscreen("PS_Constant");
    f.Begin();
    f.commands.SetPipeline(pipeline);
    f.commands.SetPassBindings(Bindings().Constants(1, f.device.Constants(Float4{ 1, 0, 0, 1 })));
    f.commands.SetScissor({ 0, 0, 2, k_size }); // no SetBindings: the pass bindings are enough
    f.commands.Draw(3);
    f.commands.SetScissor({ 2, 0, 2, k_size });
    f.commands.SetBindings(Bindings().Constants(1, f.device.Constants(Float4{ 0, 1, 0, 1 })));
    f.commands.Draw(3);
    f.commands.SetScissor({ 4, 0, 4, k_size });
    f.commands.SetBindings({});
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(1, 0), 255, 0, 0, 255), "pass bindings reach a draw");
    Require(Near(f.Read(3, 0), 0, 255, 0, 255), "a draw's own bindings override them");
    Require(Near(f.Read(5, 0), 255, 0, 0, 255), "and only for that draw");
    f.Begin();
    f.commands.SetPipeline(pipeline);
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(0, 0), 0, 0, 0, 0), "a new pass starts without the old bindings");
}

SamplerPtr PointClamp(Fixture& f)
{
    SamplerDesc sampler;
    sampler.filter = sampler.mipFilter = Filter::Point;
    sampler.addressU = sampler.addressV = AddressMode::Clamp;
    return f.device.CreateSampler(sampler);
}

void TestTextureViews(Fixture& f)
{
    // One layer, two mips; the view picks mip 1 and decodes it as sRGB.
    const Pixel zero[4] = {};
    const Pixel grey[1] = { { 188, 188, 188, 255 } };
    TextureDesc desc;
    desc.width = desc.height = 2;
    desc.mipLevels = 2;
    desc.format = Format::RGBA8_UNorm;
    const TexturePtr image = f.device.CreateTexture(desc, { { zero, 8, 16 }, { grey, 4, 4 } });
    TextureView view = image;
    view.firstMip = view.mipCount = 1;
    view.format = Format::RGBA8_UNorm_sRGB;
    f.Begin();
    f.commands.SetPipeline(f.Fullscreen("PS_Image"));
    f.commands.SetBindings(Bindings().Texture(0, view).Sampler(2, PointClamp(f)));
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(0, 0), 128, 128, 128, 255, 2), "sRGB view of one mip decodes to linear");

    // Six layers: render into one, then read it as an array slice and as a cube face.
    desc = {};
    desc.width = desc.height = 4;
    desc.layers = 6;
    desc.mipLevels = 2;
    desc.cube = true;
    desc.format = Format::RGBA16_Float;
    desc.usage = Usage::RenderTarget | Usage::ShaderRead | Usage::CopySource;
    const TexturePtr cube = f.device.CreateTexture(desc);
    f.Move(*cube, State::Undefined, State::RenderTarget);
    const PipelinePtr constant = f.Fullscreen("PS_Constant", {}, Format::RGBA16_Float);
    for (uint32_t face = 0; face < 6; ++face)
    {
        TextureView target = cube;
        target.type = ViewType::Cube; // attachments ignore it
        target.firstLayer = face;
        target.firstMip = 1;
        RenderPassDesc pass;
        pass.colors.Add({ target, LoadOp::Discard, {} });
        f.commands.BeginRenderPass(pass);
        f.commands.SetPipeline(constant);
        f.commands.SetBindings(Bindings().Constants(1, f.device.Constants(Float4{ face * 0.1f, 0, 0, 1 })));
        f.commands.Draw(3);
        f.commands.EndRenderPass();
    }
    f.Move(*cube, State::RenderTarget, State::ShaderRead);
    TextureView array = cube, face = cube;
    array.type = ViewType::Texture2DArray;
    face.type = ViewType::Cube;
    array.firstMip = face.firstMip = 1;
    array.layerCount = face.layerCount = k_all;
    f.Begin();
    f.commands.SetPipeline(f.Fullscreen("PS_ArrayAndCube"));
    f.commands.SetBindings(Bindings().Texture(6, array).Texture(7, face).Sampler(2, PointClamp(f)));
    f.commands.Draw(3);
    f.End();
    // Layer 3 of the array; +Z is cube face 4.
    Require(Near(f.Read(0, 0), 77, 102, 0, 255), "rendered layers read back as an array and as a cube");
}

void TestDepth(Fixture& f)
{
    TextureDesc desc;
    desc.width = desc.height = k_size;
    desc.format = Format::D32_Float;
    desc.usage = Usage::DepthStencil | Usage::ShaderRead | Usage::CopySource;
    desc.name = "depth";
    const TexturePtr depth = f.device.CreateTexture(desc);
    GraphicsPipelineDesc pipeline;
    pipeline.vertex = Shader("VS_Main");
    pipeline.raster.cull = Cull::None;
    pipeline.depth = { true, true, Compare::Greater }; // reversed Z
    pipeline.depthFormat = Format::D32_Float;
    const PipelinePtr depthOnly = f.device.CreatePipeline(pipeline);
    Require(depthOnly != nullptr, "a pipeline without a pixel shader");
    f.Move(*depth, State::Undefined, State::DepthWrite);
    RenderPassDesc pass;
    pass.depth.view = depth;
    pass.depth.load = LoadOp::Clear;
    pass.depth.clear = 0.0f;
    f.commands.BeginRenderPass(pass);
    f.commands.SetPipeline(depthOnly);
    f.commands.SetBindings({});
    f.commands.Draw(3);
    f.commands.EndRenderPass();
    f.Move(*depth, State::DepthWrite, State::CopySource);
    Require(f.ReadTexel<float>(*depth) == 0.25f, "depth-only pass writes depth");
    f.Move(*depth, State::CopySource, State::DepthRead);

    // The same depth buffer tested, sampled and compared in one pass.
    SamplerDesc shadow;
    shadow.comparison = true;
    shadow.compare = Compare::GreaterEqual;
    shadow.addressU = shadow.addressV = AddressMode::Border;
    GraphicsPipelineDesc sampled;
    sampled.vertex = Shader("VS_Main");
    sampled.pixel = Shader("PS_Depth");
    sampled.raster.cull = Cull::None;
    sampled.depth = { true, false, Compare::Equal };
    sampled.colorFormats[0] = Format::RGBA8_UNorm;
    sampled.depthFormat = Format::D32_Float;
    f.Move(*f.target, State::Undefined, State::RenderTarget);
    RenderPassDesc both;
    both.colors.Add({ f.target, LoadOp::Clear, {} });
    both.depth.view = depth;
    both.depth.readOnly = true;
    f.commands.BeginRenderPass(both);
    f.commands.SetPipeline(f.device.CreatePipeline(sampled));
    f.commands.SetBindings(Bindings().Texture(0, depth).Sampler(2, PointClamp(f)).Sampler(3, f.device.CreateSampler(shadow)));
    f.commands.Draw(3);
    f.End();
    // Red: the depth; green: 0.5 >= 0.25 passes; blue: outside, the black border passes too.
    Require(Near(f.Read(4, 4), 64, 255, 255, 255), "read-only depth is tested, sampled and compared together");
}

void TestTargetsAndStorageTexture(Fixture& f)
{
    // Two targets with their own blending, then a compute pass over the first.
    TextureDesc desc;
    desc.width = desc.height = 2;
    desc.format = Format::RGBA16_Float;
    desc.usage = Usage::RenderTarget | Usage::ShaderRead | Usage::CopySource;
    const TexturePtr a = f.device.CreateTexture(desc), b = f.device.CreateTexture(desc);
    desc.format = Format::R32_Float;
    desc.usage = Usage::Storage | Usage::CopySource;
    const TexturePtr sum = f.device.CreateTexture(desc);
    GraphicsPipelineDesc pipeline;
    pipeline.vertex = Shader("VS_Main");
    pipeline.pixel = Shader("PS_Two");
    pipeline.raster.cull = Cull::None;
    pipeline.blend[1].enable = true;
    pipeline.blend[1].dstColor = BlendFactor::One;
    pipeline.colorFormats[0] = pipeline.colorFormats[1] = Format::RGBA16_Float;
    f.Move(*a, State::Undefined, State::RenderTarget);
    f.Move(*b, State::Undefined, State::RenderTarget);
    RenderPassDesc pass;
    pass.colors.Add({ a, LoadOp::Clear, { 9, 9, 9, 9 } });
    pass.colors.Add({ b, LoadOp::Clear, { 0.5f, 0, 0, 0 } });
    f.commands.BeginRenderPass(pass);
    f.commands.SetPipeline(f.device.CreatePipeline(pipeline));
    f.commands.SetBindings({});
    f.commands.Draw(3);
    f.commands.EndRenderPass();
    f.Move(*a, State::RenderTarget, State::ShaderRead);
    f.Move(*b, State::RenderTarget, State::ShaderRead);
    f.Move(*sum, State::Undefined, State::Storage);
    f.commands.SetPipeline(f.device.CreatePipeline(ComputePipelineDesc{ Shader("CS_Sum"), "sum" }));
    f.commands.SetBindings(Bindings().Texture(0, a).Texture(5, b).StorageTexture(2, sum));
    f.commands.Dispatch(2, 2, 1);
    f.Move(*sum, State::Storage, State::CopySource);
    // Target 0 is replaced (1), target 1 adds 2 to its clear colour (2.5).
    Require(f.ReadTexel<float>(*sum, 1, 1) == 3.5f, "two targets blend separately and compute writes a texture");
}

void TestComputeAndIndirect(Fixture& f)
{
    const uint32_t input[4] = { 1, 2, 3, 4 };
    const BufferPtr raw = f.device.CreateBuffer({ sizeof(input), 0, Usage::ShaderRead, "input" }, input);
    const BufferPtr output = f.device.CreateBuffer({ 16, 4, Usage::Storage | Usage::CopySource, "output" });
    const BufferPtr args = f.device.CreateBuffer({ 20, 0, Usage::Storage | Usage::Indirect, "args" });
    f.commands.ClearStorageBuffer(*args, 0);
    f.commands.ClearStorageBuffer(*output, 77);
    f.Move(*args, State::Storage, State::Storage);
    f.Move(*output, State::Storage, State::Storage);
    const PipelinePtr compute = f.device.CreatePipeline(ComputePipelineDesc{ Shader("CS_Main"), "compute" });
    Require(compute != nullptr, "compute pipeline");
    f.commands.SetPipeline(compute);
    f.commands.SetBindings(Bindings()
                               .Constants(1, f.device.Constants(Float4{ 5, 0, 0, 0 }))
                               .Buffer(4, { raw.get(), 0, 16 })
                               .StorageBuffer(0, { output.get(), 0, 16 })
                               .StorageBuffer(1, { args.get(), 0, 20 }));
    f.commands.Dispatch(3, 1, 1);
    const Barrier barriers[] = { { nullptr, output.get(), State::Storage, State::CopySource },
                                 { nullptr, args.get(), State::Storage, State::Indirect } };
    f.commands.Barriers(barriers, 2);
    const ReadbackPtr readback = f.commands.ReadBuffer({ output.get(), 4, 12 });
    f.device.Submit();
    uint32_t values[3] = {};
    std::memcpy(values, readback->Data(true), sizeof(values));
    Require(values[0] == 9 && values[1] == 11 && values[2] == 77, "compute writes, untouched elements keep the clear");

    // Per-vertex corners and a per-instance colour, drawn with the arguments the shader wrote.
    const float corners[] = { -1, -1, -1, 1, 1, 1, 1, -1 };
    const uint16_t indices[] = { 9, 0, 1, 2, 0, 2, 3 }; // the slice skips the first
    const Float4 tint = { 0, 0, 1, 1 };
    GraphicsPipelineDesc desc;
    desc.vertex = Shader("VS_Mesh");
    desc.pixel = Shader("PS_Tint");
    desc.attributes = { { "POSITION", 0, Format::RG32_Float, 0, 0 }, { "COLOR", 0, Format::RGBA32_Float, 0, 1 } };
    desc.streams = { { 8, false }, { sizeof(Float4), true } };
    desc.colorFormats[0] = Format::RGBA8_UNorm;
    const PipelinePtr mesh = f.device.CreatePipeline(desc);
    Require(mesh != nullptr, "mesh pipeline");
    f.Begin();
    f.commands.SetPipeline(mesh);
    f.commands.SetBindings({});
    f.commands.SetVertexBuffer(0, f.device.Upload(corners, sizeof(corners), Usage::Vertex));
    f.commands.SetVertexBuffer(1, f.device.Upload(&tint, sizeof(tint), Usage::Vertex));
    BufferSlice indexSlice = f.device.Upload(indices, sizeof(indices), Usage::Index);
    indexSlice.offset += 2;
    indexSlice.size -= 2;
    f.commands.SetIndexBuffer(indexSlice, Format::R16_UInt);
    f.commands.DrawIndexedIndirect({ args.get(), 0, sizeof(DrawArguments) });
    f.End();
    Require(Near(f.Read(0, 0), 0, 0, 255, 255) && Near(f.Read(7, 7), 0, 0, 255, 255), "indirect instanced draw");
}

void TestRangeAllocator()
{
    RangeAllocator ranges(100);
    const uint32_t a = ranges.Allocate(40), b = ranges.Allocate(40), c = ranges.Allocate(20);
    Require(a == 0 && b == 40 && c == 80, "ranges follow each other");
    Require(ranges.Allocate(1) == RangeAllocator::k_none, "a full allocator refuses");
    ranges.Free(b, 40);
    Require(ranges.Allocate(41) == RangeAllocator::k_none && ranges.Allocate(10) == 40, "only a large enough gap is used");
    ranges.Free(40, 10);
    ranges.Free(c, 20);
    ranges.Free(a, 40);
    Require(ranges.IsEmpty() && ranges.Allocate(100) == 0, "freed neighbours join again");
}

// Two quads in the shared buffers, drawn with one call; one is then replaced and one updated.
void TestGeometryPool(Fixture& f)
{
    struct Position { float x, y, z; };
    struct Attributes { float color[4]; float rest[12]; };
    static_assert(sizeof(Position) == GeometryPool::k_positionStride && sizeof(Attributes) == GeometryPool::k_attributeStride);
    const uint32_t indices[6] = { 0, 1, 2, 2, 1, 3 };
    const auto quad = [&](float left, Float4 color) {
        const Position positions[4] = { { left, 1, 0 }, { left + 1, 1, 0 }, { left, -1, 0 }, { left + 1, -1, 0 } };
        Attributes attributes[4] = {};
        for (Attributes& a : attributes)
            std::memcpy(a.color, &color, sizeof(color));
        return f.device.Geometries().Create(positions, attributes, 4, indices, 6);
    };
    GraphicsPipelineDesc desc;
    desc.vertex = Shader("VS_Mesh");
    desc.pixel = Shader("PS_Tint");
    desc.attributes = { { "POSITION", 0, Format::RG32_Float, 0, 0 }, { "COLOR", 0, Format::RGBA32_Float, 0, 1 } };
    desc.streams = { { GeometryPool::k_positionStride }, { GeometryPool::k_attributeStride } };
    desc.raster.cull = Cull::None;
    desc.colorFormats[0] = Format::RGBA8_UNorm;
    const PipelinePtr pipeline = f.device.CreatePipeline(desc);

    Require(f.device.BeginFrame(), "a frame");
    GeometryPtr left = quad(-1, { 1, 0, 0, 1 });
    const GeometryPtr right = quad(0, { 0, 1, 0, 1 });
    Require(left && right && left->Chunk() == right->Chunk(), "small meshes share a chunk");
    Require(!f.device.Geometries().Create(nullptr, nullptr, 0, indices, 6), "an empty mesh is refused");
    const auto draw = [&] {
        const DrawArguments arguments[] = { left->Arguments(6), right->Arguments(6) };
        f.Begin();
        f.commands.SetPipeline(pipeline);
        f.commands.SetBindings({});
        left->Chunk()->Bind(f.commands, false);
        f.commands.DrawIndexedIndirect(f.device.Upload(arguments, sizeof(arguments), Usage::Indirect));
        f.End();
    };
    draw();
    Require(Near(f.Read(1, 3), 255, 0, 0, 255) && Near(f.Read(6, 3), 0, 255, 0, 255), "one call draws both meshes");

    const int32_t place = left->Arguments(6).vertexOffset;
    left.reset();
    left = quad(-1, { 0, 0, 1, 1 });
    Require(left->Arguments(6).vertexOffset != place, "a place the GPU may still read is not given away");
    Attributes white[4] = {};
    for (Attributes& a : white)
        std::fill(a.color, a.color + 4, 1.0f);
    const Position positions[4] = { { 0, 1, 0 }, { 1, 1, 0 }, { 0, -1, 0 }, { 1, -1, 0 } };
    right->Update(f.device, 0, positions, white, 4);
    draw();
    Require(Near(f.Read(1, 3), 0, 0, 255, 255) && Near(f.Read(6, 3), 255, 255, 255, 255), "new and updated meshes draw");
    for (int frame = 0; frame < 3; ++frame)
    {
        f.device.EndFrame();
        f.device.WaitIdle();
        Require(f.device.BeginFrame(), "the next frame");
    }
    left = quad(-1, { 0, 0, 1, 1 });
    Require(left->Arguments(6).vertexOffset == place, "later it is");
    f.device.EndFrame();
    f.device.WaitIdle();
}

// Two quads, the upper one not opaque, placed three times.
void TestRayTracing(Fixture& f)
{
    if (!f.device.RayTracing())
    {
        Require(!f.device.CreateRayScene("scene"), "no ray scene without ray tracing");
        std::puts("RhiTests: no ray tracing");
        return;
    }
    const uint32_t indices[6] = { 0, 1, 2, 2, 1, 3 };
    const auto quad = [&](float bottom) {
        const float positions[4][3] = { { 0, bottom, 0 }, { 1, bottom, 0 }, { 0, bottom + 1, 0 }, { 1, bottom + 1, 0 } };
        const float attributes[4][16] = {};
        return f.device.Geometries().Create(positions, attributes, 4, indices, 6);
    };
    const PipelinePtr trace = f.device.CreatePipeline(ComputePipelineDesc{ Shader("CS_Trace"), "trace" });
    Require(trace != nullptr, "ray query pipeline");
    const Float4 origins[] = { { 0.25f, 0.25f }, { 2.25f, 0.25f }, { 0.25f, 1.25f }, { 0.75f, 1.75f }, { 4.25f, 0.25f }, { 9, 9 } };
    constexpr uint32_t k_rays = 6;
    const BufferPtr output = f.device.CreateBuffer({ k_rays * 4, 4, Usage::Storage | Usage::CopySource, "hits" });
    f.Move(*output, State::Storage, State::CopySource);
    const auto shoot = [&](const AccelerationStructurePtr& scene, std::array<uint32_t, k_rays> expected, const char* what) {
        f.Move(*output, State::CopySource, State::Storage);
        f.commands.SetPipeline(trace);
        f.commands.SetBindings(Bindings()
                                   .Buffer(3, f.device.Upload(origins, sizeof(origins), Usage::ShaderRead))
                                   .StorageBuffer(0, { output.get(), 0, k_rays * 4 })
                                   .RayScene(scene));
        f.commands.Dispatch(k_rays, 1, 1);
        f.Move(*output, State::Storage, State::CopySource);
        const ReadbackPtr readback = f.commands.ReadBuffer({ output.get(), 0, k_rays * 4 });
        f.device.Submit();
        Require(std::memcmp(readback->Data(true), expected.data(), sizeof(expected)) == 0, what);
    };

    Require(f.device.BeginFrame(), "a frame");
    const AccelerationStructurePtr scene = f.device.CreateRayScene("scene");
    shoot(nullptr, {}, "without a scene every ray misses");
    GeometryPtr lower = quad(0), upper = quad(1);
    const auto quads = [&] { return f.device.CreateRayMesh({ lower->Triangles(true), upper->Triangles(false) }, "quads"); };
    AccelerationStructurePtr mesh = quads();
    Require(scene && mesh && mesh->Size() > 0, "ray tracing structures");
    Require(!f.device.CreateRayMesh({}, "empty"), "a mesh without parts is refused");
    {
        const AccelerationStructurePtr brief = quads();
        const RayInstance instance = { brief.get(), { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 1 } }, 5, 1 };
        f.commands.BuildRayScene(*scene, &instance, 1);
    }
    shoot(scene, { 2501, 0, 0, 2512, 0, 0 }, "a mesh dropped before it is built still gets traced");
    const uint64_t size = mesh->Size();
    const auto place = [&](float x, float z, uint32_t id, uint8_t mask) {
        return RayInstance{ mesh.get(), { { 1, 0, 0, x }, { 0, 1, 0, 0 }, { 0, 0, 1, z } }, id, mask };
    };
    std::vector<RayInstance> instances = { place(0, 0, 7, 1), place(2, 0, 9, 2), place(4, 2, 3, 0xFF), RayInstance{} };
    const std::array<uint32_t, k_rays> expected = { 1701, 0, 0, 1712, 3301, 0 };
    for (int frame = 0; frame < 5; ++frame) // the mesh is compacted on the way
    {
        f.commands.BuildRayScene(*scene, instances.data(), static_cast<uint32_t>(instances.size()));
        shoot(scene, expected, "rays hit what they should");
        shoot(scene, expected, "and again after a submission");
        if (frame == 0) // building was the only use of the vertices
            lower = upper = nullptr;
        f.device.EndFrame();
        Require(f.device.BeginFrame(), "the next frame");
    }
    Require(mesh->Size() > 0 && mesh->Size() <= size, "a mesh does not grow");
    std::printf("RhiTests: ray mesh of 4 triangles: %llu bytes, %llu compacted\n", static_cast<unsigned long long>(size),
                static_cast<unsigned long long>(mesh->Size()));

    for (int i = 0; i < 500; ++i)
        instances.push_back(place(100.0f + 2.0f * i, 0, 11, 1));
    f.commands.BuildRayScene(*scene, instances.data(), static_cast<uint32_t>(instances.size()));
    shoot(scene, expected, "a scene grows");
    f.commands.BuildRayScene(*scene, nullptr, 0);
    shoot(scene, {}, "an empty scene");
    f.commands.BuildRayScene(*scene, instances.data(), 1);
    mesh.reset(); // recorded commands still use it
    shoot(scene, { 1701, 0, 0, 1712, 0, 0 }, "a mesh lives until the GPU is done");
    f.device.EndFrame();
    f.device.WaitIdle();
}

void TestBlendAndMips(Fixture& f)
{
    BlendState additive;
    additive.enable = true;
    additive.srcColor = additive.dstColor = BlendFactor::One;
    additive.writeMask = 0x3; // red and green
    const PipelinePtr pipeline = f.Fullscreen("PS_Constant", additive);
    f.Begin();
    f.commands.SetPipeline(pipeline);
    f.commands.SetBindings(Bindings().Constants(1, f.device.Constants(Float4{ 0.25f, 0, 1, 1 })));
    f.commands.Draw(3);
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(2, 2), 128, 0, 0, 0), "blending adds and the write mask holds back blue and alpha");

    TextureDesc desc;
    desc.width = desc.height = 2;
    desc.mipLevels = 2;
    desc.format = Format::RGBA8_UNorm;
    desc.usage = Usage::RenderTarget | Usage::ShaderRead | Usage::CopySource;
    const Pixel checker[4] = { { 255, 0, 0, 255 }, { 0, 0, 0, 255 }, { 0, 0, 0, 255 }, { 255, 0, 0, 255 } };
    const TexturePtr mipped = f.device.CreateTexture(desc, { { checker, 8, 16 } }); // mip 0 only
    f.commands.GenerateMips(*mipped, State::ShaderRead);
    f.Move(*mipped, State::ShaderRead, State::CopySource);
    Require(Near(f.ReadTexel<Pixel>(*mipped, 0, 0, 1), 128, 0, 0, 255), "mips average the level above");
}

void TestCopies(Fixture& f)
{
    const uint32_t values[4] = { 10, 20, 30, 40 };
    const BufferPtr buffer = f.device.CreateBuffer({ 16, 0, Usage::CopySource | Usage::CopyDest | Usage::Vertex, "copied" }, values);
    const uint32_t changed = 99;
    f.Move(*buffer, State::VertexIndex, State::CopyDest);
    f.commands.CopyBuffer(*buffer, 8, f.device.Upload(&changed, 4, Usage::CopySource));
    f.Move(*buffer, State::CopyDest, State::CopySource);
    const ReadbackPtr readback = f.commands.ReadBuffer({ buffer.get(), 0, 16 });
    f.device.Submit();
    uint32_t result[4] = {};
    const void* data = nullptr;
    for (int i = 0; i < 100000 && !data; ++i)
        data = readback->Data(); // without waiting
    Require(data != nullptr, "a readback becomes ready on its own");
    std::memcpy(result, data, sizeof(result));
    Require(result[1] == 20 && result[2] == 99 && result[3] == 40, "a copy changes only its range");

    // Structured slices start at aligned offsets.
    struct Float3 { float x, y, z; };
    const Float3 three = {};
    f.device.Upload(&three, sizeof(three), Usage::ShaderRead);
    const BufferSlice slice = f.device.Upload(&three, sizeof(three), Usage::ShaderRead);
    Require(slice.offset % k_sliceAlignment == 0, "slice alignment");
}

void TestLifetime(Fixture& f)
{
    // The texture goes away while the draw that reads it is still being recorded.
    const Pixel green[1] = { { 0, 255, 0, 255 } };
    TextureDesc desc;
    desc.format = Format::RGBA8_UNorm;
    f.Begin();
    {
        const TexturePtr temporary = f.device.CreateTexture(desc, { { green, 4, 4 } });
        const PipelinePtr pipeline = f.Fullscreen("PS_Image");
        f.commands.SetPipeline(pipeline);
        f.commands.SetBindings(Bindings().Texture(0, temporary).Sampler(2, PointClamp(f)));
        f.commands.Draw(3);
    }
    f.End();
    Require(Near(f.Read(2, 2), 0, 255, 0, 255), "a draw outlives the resources it used");

    // Pass bindings stay usable after their owners are gone and a draw overrode them.
    const PipelinePtr image = f.Fullscreen("PS_Image");
    const Pixel blue[1] = { { 0, 0, 255, 255 } };
    const TexturePtr other = f.device.CreateTexture(desc, { { blue, 4, 4 } });
    f.Begin();
    f.commands.SetPipeline(image);
    {
        const TexturePtr temporary = f.device.CreateTexture(desc, { { green, 4, 4 } });
        f.commands.SetPassBindings(Bindings().Texture(0, temporary).Sampler(2, PointClamp(f)));
    }
    f.commands.SetBindings(Bindings().Texture(0, other));
    f.commands.Draw(3);
    f.commands.SetBindings({});
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(2, 2), 0, 255, 0, 255), "pass bindings outlive the resources they name");
}

void TestNativeInterop(Fixture& f)
{
    Require(f.device.Native() && f.target->Native(), "native handles");
    const PipelinePtr pipeline = f.Fullscreen("PS_Constant");
    const BufferSlice blue = f.device.Constants(Float4{ 0, 0, 1, 1 });
    f.Begin();
    f.commands.SetPipeline(pipeline);
    f.commands.SetBindings(Bindings().Constants(1, blue));
    Require(f.commands.Native() != nullptr, "native command list");
    f.commands.InvalidateState(); // as after ImGui draws into the open pass
    f.commands.SetPipeline(pipeline);
    f.commands.SetBindings(Bindings().Constants(1, blue));
    f.commands.Draw(3);
    f.End();
    Require(Near(f.Read(3, 3), 0, 0, 255, 255), "the render pass survives outside code");
}

void TestShaderReload(Fixture& f)
{
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "fox_rhi_reload.hlsl";
    const auto write = [&](const char* color) {
        std::ofstream(file) << "float4 VS_Main(uint id : SV_VertexID) : SV_Position { float2 uv = float2((id << 1) & 2, id & 2);"
                               " return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
                               "float4 PS_Main() : SV_Target { return " << color << "; }\n";
        static int seconds = 0; // file systems may not tell two quick writes apart
        fs::last_write_time(file, fs::file_time_type::clock::now() + std::chrono::seconds(++seconds));
    };
    write("float4(1, 0, 0, 1)");
    GraphicsPipelineDesc desc;
    desc.vertex = { file.string(), "VS_Main", {} };
    desc.pixel = { file.string(), "PS_Main", {} };
    desc.raster.cull = Cull::None;
    desc.colorFormats[0] = Format::RGBA8_UNorm;
    const PipelinePtr pipeline = f.device.CreatePipeline(desc);
    Require(pipeline != nullptr, "pipeline from an absolute path");
    GraphicsPipelineDesc sibling = desc; // shares both shaders
    sibling.blend[0].writeMask = 0x7;
    const PipelinePtr other = f.device.CreatePipeline(sibling);
    const auto draw = [&](const PipelinePtr& pipeline) {
        f.Begin();
        f.commands.SetPipeline(pipeline);
        f.commands.SetBindings({});
        f.commands.Draw(3);
        f.End();
        return f.Read(0, 0);
    };
    Require(Near(draw(pipeline), 255, 0, 0, 255), "before the reload");
    write("float4(0, 0, 1, 1)");
    f.device.PollShaderReload(1.0f);
    Require(Near(draw(pipeline), 0, 0, 255, 255), "an edited shader reloads in place");
    Require(Near(draw(other), 0, 0, 255, 0), "in every pipeline that uses it");
    write("not hlsl");
    f.device.PollShaderReload(1.0f);
    Require(Near(draw(pipeline), 0, 0, 255, 255), "a broken edit keeps the last good shader");
    write("float4(0, 1, 0, 1)");
    f.device.PollShaderReload(1.0f);
    Require(Near(draw(pipeline), 0, 255, 0, 255), "and the fixed one loads");

    // An include added by an edit is watched too.
    const fs::path include = fs::temp_directory_path() / "fox_rhi_reload.hlsli";
    const auto writeInclude = [&](const char* text, int seconds) {
        std::ofstream(include) << text;
        fs::last_write_time(include, fs::file_time_type::clock::now() + std::chrono::seconds(seconds));
    };
    writeInclude("#define COLOR float4(1, 0, 0, 1)\n", 100);
    write("\n#include \"fox_rhi_reload.hlsli\"\nCOLOR");
    f.device.PollShaderReload(1.0f);
    Require(Near(draw(pipeline), 255, 0, 0, 255), "an edit may add an include");
    writeInclude("#define COLOR float4(0, 0, 1, 1)\n", 200);
    f.device.PollShaderReload(1.0f);
    Require(Near(draw(pipeline), 0, 0, 255, 255), "and later edits to it reload");
    fs::remove(include);
    fs::remove(file);
}

void TestGraph(Fixture& f)
{
    TextureDesc desc = f.target->Desc();
    desc.name = "graph colour";
    const TexturePtr color = f.device.CreateTexture(desc);
    const PipelinePtr constant = f.Fullscreen("PS_Constant"), image = f.Fullscreen("PS_Image");
    const BufferSlice blue = f.device.Constants(Float4{ 0, 0, 1, 1 });
    const SamplerPtr sampler = PointClamp(f);
    const auto draw = [&](const TexturePtr& target, const PipelinePtr& pipeline, Bindings bindings) {
        return [=](CommandList& commands) {
            RenderPassDesc pass;
            pass.colors.Add({ target, LoadOp::Clear, {} });
            commands.BeginRenderPass(pass);
            commands.SetPipeline(pipeline);
            commands.SetBindings(bindings);
            commands.Draw(3);
            commands.EndRenderPass();
        };
    };
    RenderGraph graph;
    const auto source = graph.Import(*color, State::Undefined);
    const auto target = graph.Import(*f.target, State::Undefined, State::CopySource);
    graph.AddPass("fill", draw(color, constant, Bindings().Constants(1, blue))).Use(source, State::RenderTarget);
    graph.AddPass("copy", draw(f.target, image, Bindings().Texture(0, color).Sampler(2, sampler)))
        .Use(source, State::ShaderRead)
        .Use(target, State::RenderTarget);
    Require(graph.Execute(f.commands), "graph records");
    Require(Near(f.Read(4, 4), 0, 0, 255, 255), "a graph's passes and barriers run on the GPU");
}

// Two walls facing the camera, the right one farther away and more open, seen through white noise.
void TestDenoiser(Fixture& f)
{
    constexpr uint32_t k_side = 128;
    constexpr uint32_t k_frames = 40;
    constexpr float k_means[2] = { 0.3f, 0.8f }; // left, right
    SE::Denoiser denoiser;
    if (!denoiser.Init(f.device, SE::Denoiser::Signal::Occlusion, k_side, k_side))
    {
        std::puts("RhiTests: built without a denoiser");
        return;
    }
    const auto image = [&](Format format, const void* pixels, uint32_t texel) {
        TextureDesc desc;
        desc.width = desc.height = k_side;
        desc.format = format;
        desc.name = "denoiser input";
        return f.device.CreateTexture(desc, { { pixels, k_side * texel, k_side * k_side * texel } });
    };
    std::vector<float> depth(k_side * k_side), noise(k_side * k_side), velocity(k_side * k_side * 2, 0.0f);
    for (uint32_t i = 0; i < k_side * k_side; ++i)
        depth[i] = i % k_side < k_side / 2 ? 4.0f : 20.0f;
    // Normal (0, 0, -1) and roughness 1 in the packing Denoiser::Inputs asks for.
    const std::vector<uint32_t> normals(k_side * k_side, 512u | 512u << 10);
    SE::Denoiser::Inputs inputs;
    inputs.velocity = image(Format::RG32_Float, velocity.data(), 8);
    inputs.normalRoughness = image(Format::RGB10A2_UNorm, normals.data(), 4);
    inputs.viewZ = image(Format::R32_Float, depth.data(), 4);

    std::mt19937 random(7);
    std::uniform_real_distribution<float> spread(-0.3f, 0.3f);
    const DirectX::XMMATRIX proj = DirectX::XMMatrixPerspectiveFovLH(1.0f, 1.0f, 0.1f, 1000.0f);
    const PipelinePtr show = f.Fullscreen("PS_Image", {}, Format::R32_Float);
    TextureDesc desc;
    desc.width = desc.height = k_side;
    desc.format = Format::R32_Float;
    desc.usage = Usage::RenderTarget | Usage::CopySource;
    const TexturePtr result = f.device.CreateTexture(desc);
    ReadbackPtr readback;
    for (uint32_t frame = 0; frame < k_frames; ++frame)
    {
        Require(f.device.BeginFrame(), "frame");
        for (uint32_t i = 0; i < k_side * k_side; ++i)
            noise[i] = k_means[i % k_side < k_side / 2 ? 0 : 1] + spread(random);
        inputs.signal = image(Format::R32_Float, noise.data(), 4);
        const TexturePtr output = denoiser.Denoise(f.device, inputs, DirectX::XMMatrixIdentity(), proj, { 0, 0 }, frame, 2.0f, 1.0f / 60.0f, false);
        Require(output != nullptr, "the denoiser runs");
        if (frame + 1 == k_frames)
        {
            f.Move(*result, State::Undefined, State::RenderTarget);
            RenderPassDesc pass;
            pass.colors.Add({ result, LoadOp::Clear, { 0, 0, 0, 0 } });
            f.commands.BeginRenderPass(pass);
            f.commands.SetPipeline(show);
            f.commands.SetBindings(Bindings().Texture(0, output));
            f.commands.Draw(3);
            f.commands.EndRenderPass();
            f.Move(*result, State::RenderTarget, State::CopySource);
            readback = f.commands.ReadTexture(*result);
        }
        f.device.EndFrame();
        f.device.WaitIdle();
    }
    const auto* bytes = static_cast<const uint8_t*>(readback->Data(true));
    Require(bytes != nullptr, "denoiser readback");
    for (uint32_t side = 0; side < 2; ++side)
    {
        // Up to one pixel from the edge between the walls.
        const uint32_t first = side == 0 ? 0 : k_side / 2 + 1, last = side == 0 ? k_side / 2 - 1 : k_side;
        double sum = 0, squares = 0, count = 0, edge = 0;
        for (uint32_t y = 0; y < k_side; ++y)
            for (uint32_t x = first; x < last; ++x)
            {
                float value;
                std::memcpy(&value, bytes + y * readback->RowPitch() + x * sizeof(float), sizeof(float));
                sum += value;
                squares += double(value) * value;
                ++count;
                if (x == (side == 0 ? last - 1 : first))
                    edge += value / k_side;
            }
        const double mean = sum / count, deviation = std::sqrt((std::max)(0.0, squares / count - mean * mean));
        std::printf("RhiTests: denoised wall %u: mean %.3f (%.3f), deviation %.4f (0.1732), at the edge %.3f\n", side, mean,
                    k_means[side], deviation, edge);
        Require(std::abs(mean - k_means[side]) < 0.02, "denoising keeps the mean");
        Require(deviation < 0.02, "denoising removes the noise");
        Require(std::abs(edge - k_means[side]) < 0.05, "surfaces at different depths do not mix");
    }
}

// The camera slides along a wall whose left part is dark and whose right part is open. History that follows the
// wall keeps the step between them sharp; looked up in the wrong place it smears or lags behind.
void TestDenoiserMotion(Fixture& f)
{
    using namespace DirectX;
    constexpr uint32_t k_side = 128;
    constexpr uint32_t k_frames = 16;
    constexpr float k_depth = 4.0f, k_pixelsPerFrame = 4.0f, k_dark = 0.2f, k_open = 0.9f;
    SE::Denoiser denoiser;
    if (!denoiser.Init(f.device, SE::Denoiser::Signal::Occlusion, k_side, k_side))
        return;
    const auto image = [&](Format format, const void* pixels, uint32_t texel) {
        TextureDesc desc;
        desc.width = desc.height = k_side;
        desc.format = format;
        desc.name = "denoiser input";
        return f.device.CreateTexture(desc, { { pixels, k_side * texel, k_side * k_side * texel } });
    };
    // 90 degrees: the wall is 2 * k_depth wide across the image.
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1.0f, 0.1f, 1000.0f);
    const float metresPerPixel = 2.0f * k_depth / k_side;
    std::vector<float> noise(k_side * k_side), velocity(k_side * k_side * 2, 0.0f);
    for (size_t i = 0; i < velocity.size(); i += 2)
        velocity[i] = -k_pixelsPerFrame / k_side; // the camera moves right, the image left
    const std::vector<float> depth(k_side * k_side, k_depth);
    const std::vector<uint32_t> normals(k_side * k_side, 512u | 512u << 10);
    SE::Denoiser::Inputs inputs;
    inputs.velocity = image(Format::RG32_Float, velocity.data(), 8);
    inputs.normalRoughness = image(Format::RGB10A2_UNorm, normals.data(), 4);
    inputs.viewZ = image(Format::R32_Float, depth.data(), 4);

    std::mt19937 random(11);
    std::uniform_real_distribution<float> spread(-0.2f, 0.2f);
    const PipelinePtr show = f.Fullscreen("PS_Image", {}, Format::R32_Float);
    TextureDesc desc;
    desc.width = desc.height = k_side;
    desc.format = Format::R32_Float;
    desc.usage = Usage::RenderTarget | Usage::CopySource;
    const TexturePtr result = f.device.CreateTexture(desc);
    ReadbackPtr readback;
    float step = 0.0f; // the pixel column of the step
    for (uint32_t frame = 0; frame < k_frames; ++frame)
    {
        Require(f.device.BeginFrame(), "frame");
        const float moved = k_pixelsPerFrame * frame;
        step = 104.0f - moved;
        for (uint32_t i = 0; i < k_side * k_side; ++i)
            noise[i] = (i % k_side + 0.5f < step ? k_dark : k_open) + spread(random) * 0.5f;
        inputs.signal = image(Format::R32_Float, noise.data(), 4);
        const TexturePtr output = denoiser.Denoise(f.device, inputs, XMMatrixTranslation(-moved * metresPerPixel, 0, 0), proj,
                                                   { 0, 0 }, frame, 2.0f, 1.0f / 60.0f, false);
        Require(output != nullptr, "the denoiser runs");
        if (frame + 1 == k_frames)
        {
            f.Move(*result, State::Undefined, State::RenderTarget);
            RenderPassDesc pass;
            pass.colors.Add({ result, LoadOp::Clear, { 0, 0, 0, 0 } });
            f.commands.BeginRenderPass(pass);
            f.commands.SetPipeline(show);
            f.commands.SetBindings(Bindings().Texture(0, output));
            f.commands.Draw(3);
            f.commands.EndRenderPass();
            f.Move(*result, State::RenderTarget, State::CopySource);
            readback = f.commands.ReadTexture(*result);
        }
        f.device.EndFrame();
        f.device.WaitIdle();
    }
    const auto* bytes = static_cast<const uint8_t*>(readback->Data(true));
    Require(bytes != nullptr, "denoiser readback");
    const auto column = [&](int x) {
        double sum = 0;
        for (uint32_t y = 0; y < k_side; ++y)
        {
            float value;
            std::memcpy(&value, bytes + y * readback->RowPitch() + x * sizeof(float), sizeof(float));
            sum += value;
        }
        return sum / k_side;
    };
    const int edge = static_cast<int>(step);
    std::printf("RhiTests: denoised step at column %d while moving:", edge);
    for (const int offset : { -24, -12, -6, -3, 3, 6, 12, 24 })
        std::printf(" %+d: %.3f", offset, column(edge + offset));
    std::printf("\n");
    Require(std::abs(column(edge - 6) - k_dark) < 0.07 && std::abs(column(edge + 6) - k_open) < 0.07,
            "history follows the surface while the camera moves");
}

void TestErrors(Fixture& f)
{
    Require(!f.device.CreatePipeline(ComputePipelineDesc{ Shader("CS_DoesNotExist"), "missing" }), "a missing entry point is reported");
    TextureDesc desc;
    desc.mipLevels = 2;
    desc.width = desc.height = 2;
    desc.format = Format::RGBA8_UNorm;
    const Pixel one[4] = {};
    Require(!f.device.CreateTexture(desc, { { one, 8, 16 }, { one, 8, 16 }, { one, 8, 16 } }), "a wrong amount of data is rejected");
    Require(ToSrgb(Format::BC7_UNorm) == Format::BC7_UNorm_sRGB && ToLinear(Format::BC7_UNorm_sRGB) == Format::BC7_UNorm &&
                ToSrgb(Format::R32_Float) == Format::R32_Float,
            "sRGB pairs");
}

void TestOffscreen()
{
    DeviceDesc desc;
    desc.debug = true;
    desc.offscreen = true;
    desc.width = 16;
    desc.height = 8;
    const std::unique_ptr<Device> device = CreateDevice(desc);
    Require(device != nullptr, "an offscreen device");
    const auto frameHasSize = [&](uint32_t width, uint32_t height) {
        const bool begun = device->BeginFrame();
        const bool right = begun && device->BackBuffer()->Desc().width == width && device->BackBuffer()->Desc().height == height;
        device->EndFrame();
        return right;
    };
    Require(frameHasSize(16, 8), "the back buffer has the size asked for");
    device->Resize(32, 4);
    Require(frameHasSize(32, 4) && frameHasSize(32, 4), "a resize takes effect with the next frame");
    device->WaitIdle();
    Require(device->ValidationMessages() == 0, "no complaints about the offscreen device");
}

} // namespace

int main()
{
    TestRangeAllocator();
    DeviceDesc desc;
    desc.debug = true;
    const std::unique_ptr<Device> device = CreateDevice(desc);
    if (!device)
    {
        std::puts("RhiTests skipped: no device");
        return 0;
    }
    Fixture fixture(*device);
    for (int frame = 0; frame < 6; ++frame) // later frames reuse the upload pages and collect timings
    {
        Require(device->BeginFrame(), "a device without a window always has a frame");
        fixture.commands.BeginScope("draws");
        TestConstantsAndRing(fixture);
        TestPassBindings(fixture);
        TestNullSlots(fixture);
        TestBindless(fixture);
        TestTextureViews(fixture);
        TestDepth(fixture);
        TestTargetsAndStorageTexture(fixture);
        fixture.commands.BeginScope("compute");
        TestComputeAndIndirect(fixture);
        fixture.commands.EndScope();
        TestBlendAndMips(fixture);
        TestCopies(fixture);
        TestLifetime(fixture);
        TestNativeInterop(fixture);
        fixture.commands.EndScope();
        device->EndFrame();
        device->WaitIdle();
    }
    const auto& timings = device->GpuTimings();
    Require(timings.size() == 2 && timings[0].name == "draws" && timings[1].name == "compute", "scopes are named in order");
    Require(timings[1].ms > 0.0f && timings[0].ms > timings[1].ms && device->GpuFrameMs() >= timings[0].ms * 0.99f,
            "nested scopes are timed");
    Require(!device->AdapterName().empty() && !device->BackBuffer(), "adapter name; no back buffer without a window");
    TestBindlessReuse(fixture);
    TestGeometryPool(fixture);
    TestRayTracing(fixture);
    TestDenoiser(fixture);
    TestDenoiserMotion(fixture);
    TestGraph(fixture);
    TestShaderReload(fixture);
    TestErrors(fixture);
    device->WaitIdle();
    // Most mistakes with barriers show nowhere else.
    Require(device->ValidationMessages() >= 0, "the validation layer from vcpkg is loaded");
    Require(device->ValidationMessages() == 0, "the validation layer has no complaints");

    // A missing barrier must be noticed: by the layer.
    fixture.commands.ReadTexture(*device->CreateTexture(fixture.target->Desc()));
    device->WaitIdle(); // the layer checks layouts when the submission finishes
    Require(device->ValidationMessages() > 0, "a use in the wrong state is reported");
    std::puts("(the message above is expected)");
    TestErrors(fixture);
    device->WaitIdle();
    TestOffscreen();
    std::puts("RhiTests passed");
    return 0;
}
