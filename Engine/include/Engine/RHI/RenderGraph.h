#pragma once
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include "Engine/RHI/Rhi.h"

namespace SE::Rhi {

// One frame's passes. They run in the order they were added; each names the resources it
// uses and in which state, and the graph records the barriers in between.
class RenderGraph
{
public:
    // Index of a resource in this graph.
    struct Handle { uint32_t index = ~0u; };

    // A resource owned elsewhere. It is in `initial` when the graph runs (Undefined: its
    // contents are not needed) and is left in `final` (Undefined: wherever the last pass put it).
    // Import each resource once.
    Handle Import(Texture& texture, State initial = State::ShaderRead, State final = State::ShaderRead);
    Handle Import(Buffer& buffer, State initial = State::ShaderRead, State final = State::ShaderRead);

    class Pass
    {
    public:
        Pass& Use(Handle resource, State state); // all of it
        // One part of a texture; k_all counts to the end.
        Pass& Use(Handle texture, State state, uint32_t firstMip, uint32_t mipCount, uint32_t firstLayer = 0,
                  uint32_t layerCount = k_all);

    private:
        friend class RenderGraph;
        struct Access
        {
            Handle   resource;
            State    state;
            uint32_t firstMip, mipCount, firstLayer, layerCount;
        };
        std::string                       name;
        std::vector<Access>               accesses;
        std::function<void(CommandList&)> record;
        bool                              generatesMips = false;
    };

    // `record` runs inside Execute, between barriers and in a GPU timing scope called `name`.
    // The reference stays valid until the next AddPass.
    Pass& AddPass(std::string name, std::function<void(CommandList&)> record);

    // A pass that fills every mip from mip 0; afterwards the whole texture is in ShaderRead.
    void AddGenerateMips(std::string name, Handle texture);

    // Records everything. False, with nothing recorded, if a pass reads contents nobody wrote,
    // uses one part of a resource in two states, or a resource cannot reach its final state (logged).
    bool Execute(CommandList& commands);
    void Clear();

private:
    struct Resource
    {
        Texture*           texture = nullptr;
        Buffer*            buffer = nullptr;
        State              final = State::Undefined;
        std::vector<State> states; // per subresource, mips of layer 0 first; one for a buffer
        std::string        name;
    };

    bool Transition(const Pass& pass, std::vector<Barrier>& barriers);
    Handle Add(Resource resource);
    static void Append(const Resource& resource, const std::vector<State>& next, const std::vector<bool>& needed,
                       std::vector<Barrier>& barriers);

    std::vector<Resource> m_resources;
    std::vector<Pass>     m_passes;
    bool                  m_duplicateImport = false;
};

} // namespace SE::Rhi
