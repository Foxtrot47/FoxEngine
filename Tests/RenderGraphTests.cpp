#include "Engine/RHI/RenderGraph.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

using namespace SE::Rhi;

namespace {

void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

class FakeTexture final : public Texture
{
public:
    FakeTexture(const char* name, uint32_t mips = 1, uint32_t layers = 1) : Texture(Describe(name, mips, layers)) {}
    void* Native() const override { return nullptr; }

private:
    static TextureDesc Describe(const char* name, uint32_t mips, uint32_t layers)
    {
        TextureDesc desc;
        desc.name = name;
        desc.mipLevels = mips;
        desc.layers = layers;
        return desc;
    }
};

class FakeBuffer final : public Buffer
{
public:
    FakeBuffer() : Buffer(BufferDesc{ 16, 0, Usage::Storage, "buffer" }) {}
    void* Native() const override { return nullptr; }
};

// Keeps barriers and pass names in the order they were recorded.
class Recorder final : public CommandList
{
public:
    struct Event
    {
        std::string          pass; // empty: barriers
        std::vector<Barrier> barriers;
    };
    std::vector<Event> events;

    void Barriers(const Barrier* b, uint32_t count) override { events.push_back({ "", { b, b + count } }); }
    void Mark(const char* name) { events.push_back({ name, {} }); }

    void BeginRenderPass(const RenderPassDesc&) override {}
    void EndRenderPass() override {}
    void SetViewport(const Viewport&) override {}
    void SetScissor(const Rect&) override {}
    void SetPipeline(const PipelinePtr&) override {}
    void SetPassBindings(const Bindings&) override {}
    void SetBindings(const Bindings&) override {}
    void SetVertexBuffer(uint32_t, const BufferSlice&) override {}
    void SetIndexBuffer(const BufferSlice&, Format) override {}
    void Draw(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void DrawIndexed(uint32_t, uint32_t, uint32_t, int32_t, uint32_t) override {}
    void DrawIndexedIndirect(const BufferSlice&) override {}
    void Dispatch(uint32_t, uint32_t, uint32_t) override {}
    void BuildRayScene(AccelerationStructure&, const RayInstance*, uint32_t) override {}
    void ClearStorageBuffer(Buffer&, uint32_t) override {}
    void CopyBuffer(Buffer&, uint64_t, const BufferSlice&) override {}
    void CopyTexture(Texture&, Texture&) override {}
    void CopyTextureRegion(Texture&, uint32_t, uint32_t, uint32_t, uint32_t, Texture&, uint32_t, uint32_t, const Rect&) override {}
    void GenerateMips(Texture&, State before) override { events.push_back({ before == State::ShaderRead ? "mips" : "wrong mips", {} }); }
    ReadbackPtr ReadTexture(Texture&, uint32_t, uint32_t) override { return nullptr; }
    ReadbackPtr ReadBuffer(const BufferSlice&) override { return nullptr; }
    void BeginScope(const char*) override { ++depth; }
    void EndScope() override { --depth; }
    void* Native() override { return nullptr; }
    void InvalidateState() override {}
    int depth = 0;
};

auto Mark(const char* name)
{
    return [name](CommandList& commands) { static_cast<Recorder&>(commands).Mark(name); };
}

bool Is(const Barrier& b, State before, State after, uint32_t mip = 0, uint32_t mips = 1, uint32_t layer = 0, uint32_t layers = 1)
{
    return b.before == before && b.after == after && b.firstMip == mip && b.mipCount == mips && b.firstLayer == layer &&
           b.layerCount == layers;
}

// The post-process chain in small: draw, darken in place, sample twice, present.
void TestFrame()
{
    FakeTexture color("color"), depth("depth"), back("back");
    RenderGraph graph;
    const auto c = graph.Import(color, State::Undefined);
    const auto d = graph.Import(depth, State::Undefined, State::Undefined);
    const auto b = graph.Import(back, State::Undefined, State::Present);
    graph.AddPass("forward", Mark("forward")).Use(c, State::RenderTarget).Use(d, State::DepthWrite);
    graph.AddPass("ao", Mark("ao")).Use(c, State::RenderTarget).Use(d, State::DepthRead);
    graph.AddPass("bloom", Mark("bloom")).Use(c, State::ShaderRead);
    graph.AddPass("tonemap", Mark("tonemap")).Use(c, State::ShaderRead).Use(b, State::RenderTarget);

    for (int run = 0; run < 2; ++run) // the same graph can run again
    {
        Recorder recorder;
        Require(graph.Execute(recorder), "a valid frame records");
        const auto& e = recorder.events;
        Require(e.size() == 9 && recorder.depth == 0, "one barrier batch per change, scopes closed");
        Require(e[0].barriers.size() == 2 && Is(e[0].barriers[0], State::Undefined, State::RenderTarget) &&
                    Is(e[0].barriers[1], State::Undefined, State::DepthWrite) && e[1].pass == "forward",
                "barriers come before their pass");
        Require(e[2].barriers.size() == 2 && Is(e[2].barriers[0], State::RenderTarget, State::RenderTarget) &&
                    Is(e[2].barriers[1], State::DepthWrite, State::DepthRead) && e[3].pass == "ao",
                "a second write to the same target is ordered after the first");
        Require(Is(e[4].barriers[0], State::RenderTarget, State::ShaderRead) && e[5].pass == "bloom", "write to read");
        Require(e[6].barriers.size() == 1 && e[6].barriers[0].texture == &back && e[7].pass == "tonemap",
                "read after read needs no barrier");
        Require(e[8].barriers.size() == 1 && Is(e[8].barriers[0], State::RenderTarget, State::Present),
                "only resources with a final state change after the last pass");
    }
}

void TestSubresources()
{
    FakeTexture chain("chain", 4, 2);
    RenderGraph graph;
    const auto t = graph.Import(chain, State::ShaderRead);
    // Bloom-like: read one mip while writing the next.
    graph.AddPass("down", Mark("down")).Use(t, State::ShaderRead, 0, 1).Use(t, State::RenderTarget, 1, 1);
    graph.AddPass("all", Mark("all")).Use(t, State::CopySource);
    Recorder recorder;
    Require(graph.Execute(recorder), "two mips in two states");
    const auto& e = recorder.events;
    Require(e[0].barriers.size() == 1 && Is(e[0].barriers[0], State::ShaderRead, State::RenderTarget, 1, 1, 0, 2),
            "only the written mip changes, both layers in one barrier");
    // Per layer: mip 0, mip 1, mips 2-3.
    Require(e[2].barriers.size() == 6 && Is(e[2].barriers[0], State::ShaderRead, State::CopySource, 0, 1) &&
                Is(e[2].barriers[1], State::RenderTarget, State::CopySource, 1, 1) &&
                Is(e[2].barriers[2], State::ShaderRead, State::CopySource, 2, 2),
            "mixed states leave separately");
    Require(e[4].barriers.size() == 1 && Is(e[4].barriers[0], State::CopySource, State::ShaderRead, 0, 4, 0, 2),
            "a uniform texture moves in one barrier");
}

void TestBuffers()
{
    FakeBuffer buffer;
    RenderGraph graph;
    const auto h = graph.Import(buffer, State::Storage, State::Undefined);
    graph.AddPass("emit", Mark("emit")).Use(h, State::Storage);
    graph.AddPass("update", Mark("update")).Use(h, State::Storage);
    graph.AddPass("draw", Mark("draw")).Use(h, State::Indirect);
    Recorder recorder;
    Require(graph.Execute(recorder), "buffer passes");
    const auto& e = recorder.events;
    Require(e.size() == 6 && Is(e[2].barriers[0], State::Storage, State::Storage) && e[2].barriers[0].buffer == &buffer &&
                Is(e[4].barriers[0], State::Storage, State::Indirect),
            "compute passes over one buffer are ordered");
}

void TestMips()
{
    FakeTexture chain("mirror", 3, 2);
    RenderGraph graph;
    const auto t = graph.Import(chain, State::Undefined);
    graph.AddPass("render", Mark("render")).Use(t, State::RenderTarget, 0, 1);
    graph.AddGenerateMips("mips", t);
    graph.AddPass("read", Mark("read")).Use(t, State::ShaderRead);
    Recorder recorder;
    Require(graph.Execute(recorder), "mips nobody rendered are filled");
    const auto& e = recorder.events;
    Require(e.size() == 5 && Is(e[2].barriers[0], State::RenderTarget, State::ShaderRead, 0, 1, 0, 2) && e[3].pass == "mips" &&
                e[4].pass == "read",
            "after generating mips the whole texture is readable without a barrier");
}

void TestErrors()
{
    FakeTexture texture("texture", 2);
    const auto fails = [&](State initial, const char* message, auto build) {
        RenderGraph graph;
        const auto h = graph.Import(texture, initial);
        graph.AddPass("good", Mark("good")).Use(h, State::RenderTarget, 0, 1);
        build(graph, h);
        Recorder recorder;
        Require(!graph.Execute(recorder) && recorder.events.empty(), message);
    };
    fails(State::Undefined, "reading a mip nobody wrote", [](RenderGraph& g, RenderGraph::Handle h) {
        g.AddPass("bad", Mark("bad")).Use(h, State::ShaderRead);
    });
    fails(State::ShaderRead, "one mip in two states", [](RenderGraph& g, RenderGraph::Handle h) {
        g.AddPass("bad", Mark("bad")).Use(h, State::ShaderRead).Use(h, State::RenderTarget, 1, 1);
    });
    fails(State::ShaderRead, "a mip past the end", [](RenderGraph& g, RenderGraph::Handle h) {
        g.AddPass("bad", Mark("bad")).Use(h, State::ShaderRead, 1, 2);
    });
    fails(State::ShaderRead, "an unknown handle", [](RenderGraph& g, RenderGraph::Handle) {
        g.AddPass("bad", Mark("bad")).Use({}, State::ShaderRead);
    });
    FakeBuffer buffer;
    fails(State::ShaderRead, "mips of a buffer", [&](RenderGraph& g, RenderGraph::Handle) {
        g.AddGenerateMips("bad", g.Import(buffer, State::ShaderRead));
    });
    fails(State::ShaderRead, "one texture under two handles", [&](RenderGraph& g, RenderGraph::Handle) {
        g.Import(texture);
    });
    fails(State::Undefined, "a final state for a mip nobody wrote", [](RenderGraph&, RenderGraph::Handle) {});

    // An untouched back buffer can still be handed to ImGui to draw on.
    RenderGraph empty;
    empty.Import(texture, State::Undefined, State::RenderTarget);
    Recorder recorder;
    Require(empty.Execute(recorder) && Is(recorder.events[0].barriers[0], State::Undefined, State::RenderTarget, 0, 2),
            "an unwritten resource can end in a write state");
}

} // namespace

int main()
{
    TestFrame();
    TestSubresources();
    TestBuffers();
    TestMips();
    TestErrors();
    std::puts("RenderGraphTests passed");
    return 0;
}
