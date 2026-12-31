#include "Engine/RHI/RenderGraph.h"

#include <algorithm>
#include "Engine/Core/Logger.h"

namespace SE::Rhi {

namespace {

bool IsWrite(State state)
{
    return state == State::Storage || state == State::RenderTarget || state == State::DepthWrite || state == State::CopyDest;
}

} // namespace

RenderGraph::Handle RenderGraph::Import(Texture& texture, State initial, State final)
{
    const TextureDesc& desc = texture.Desc();
    Resource resource;
    resource.texture = &texture;
    resource.final = final;
    resource.states.assign(static_cast<size_t>(desc.layers) * desc.mipLevels, initial);
    resource.name = desc.name;
    return Add(std::move(resource));
}

RenderGraph::Handle RenderGraph::Import(Buffer& buffer, State initial, State final)
{
    Resource resource;
    resource.buffer = &buffer;
    resource.final = final;
    resource.states.assign(1, initial);
    resource.name = buffer.Desc().name;
    return Add(std::move(resource));
}

RenderGraph::Handle RenderGraph::Add(Resource resource)
{
    for (const Resource& other : m_resources)
        if (other.texture == resource.texture && other.buffer == resource.buffer)
        {
            // Two handles would each miss the other's writes.
            SE_LOG_ERROR("RenderGraph: '%s' is imported twice", resource.name.c_str());
            m_duplicateImport = true;
        }
    m_resources.push_back(std::move(resource));
    return { static_cast<uint32_t>(m_resources.size() - 1) };
}

RenderGraph::Pass& RenderGraph::Pass::Use(Handle resource, State state) { return Use(resource, state, 0, k_all); }

RenderGraph::Pass& RenderGraph::Pass::Use(Handle texture, State state, uint32_t firstMip, uint32_t mipCount,
                                          uint32_t firstLayer, uint32_t layerCount)
{
    accesses.push_back({ texture, state, firstMip, mipCount, firstLayer, layerCount });
    return *this;
}

RenderGraph::Pass& RenderGraph::AddPass(std::string name, std::function<void(CommandList&)> record)
{
    Pass pass;
    pass.name = std::move(name);
    pass.record = std::move(record);
    m_passes.push_back(std::move(pass));
    return m_passes.back();
}

void RenderGraph::AddGenerateMips(std::string name, Handle texture)
{
    // Mip 0 is the source; the command itself moves every mip on to ShaderRead.
    Pass& pass = AddPass(std::move(name), [this, texture](CommandList& commands) {
        commands.GenerateMips(*m_resources[texture.index].texture, State::ShaderRead);
    });
    pass.Use(texture, State::ShaderRead, 0, 1);
    pass.generatesMips = true;
}

void RenderGraph::Clear()
{
    m_duplicateImport = false;
    m_resources.clear();
    m_passes.clear();
}

// Merges neighbouring subresources that make the same change into one barrier.
void RenderGraph::Append(const Resource& resource, const std::vector<State>& next, const std::vector<bool>& needed,
                         std::vector<Barrier>& barriers)
{
    const uint32_t mips = resource.texture ? resource.texture->Desc().mipLevels : 1;
    const uint32_t layers = static_cast<uint32_t>(next.size()) / mips;
    const size_t first = barriers.size();
    for (uint32_t layer = 0; layer < layers; ++layer)
        for (uint32_t mip = 0; mip < mips;)
        {
            const size_t i = static_cast<size_t>(layer) * mips + mip;
            uint32_t count = 1;
            while (mip + count < mips && needed[i + count] == needed[i] && resource.states[i + count] == resource.states[i] &&
                   next[i + count] == next[i])
                ++count;
            if (needed[i])
            {
                Barrier* previous = barriers.size() > first ? &barriers.back() : nullptr;
                if (previous && previous->before == resource.states[i] && previous->after == next[i] &&
                    previous->firstMip == mip && previous->mipCount == count &&
                    previous->firstLayer + previous->layerCount == layer)
                    ++previous->layerCount;
                else
                    barriers.push_back({ resource.texture, resource.buffer, resource.states[i], next[i], mip, count, layer, 1 });
            }
            mip += count;
        }
}

bool RenderGraph::Transition(const Pass& pass, std::vector<Barrier>& barriers)
{
    // Every access of one resource goes into the same comparison, so its parts merge.
    for (size_t a = 0; a < pass.accesses.size(); ++a)
    {
        const uint32_t index = pass.accesses[a].resource.index;
        if (index >= m_resources.size())
        {
            SE_LOG_ERROR("RenderGraph: pass '%s' uses a resource that is not in the graph", pass.name.c_str());
            return false;
        }
        if (std::any_of(pass.accesses.begin(), pass.accesses.begin() + static_cast<std::ptrdiff_t>(a),
                        [&](const Pass::Access& earlier) { return earlier.resource.index == index; }))
            continue;

        Resource& resource = m_resources[index];
        if (pass.generatesMips && !resource.texture)
        {
            SE_LOG_ERROR("RenderGraph: pass '%s' generates mips of '%s', a buffer", pass.name.c_str(), resource.name.c_str());
            return false;
        }
        std::vector<State> next = resource.states;
        std::vector<bool> used(next.size()), needed(next.size());
        const uint32_t mips = resource.texture ? resource.texture->Desc().mipLevels : 1;
        const uint32_t layers = static_cast<uint32_t>(next.size()) / mips;
        for (const Pass::Access& access : pass.accesses)
        {
            if (access.resource.index != index)
                continue;
            const uint32_t mipEnd = access.mipCount == k_all ? mips : access.firstMip + access.mipCount;
            const uint32_t layerEnd = access.layerCount == k_all ? layers : access.firstLayer + access.layerCount;
            if (access.state == State::Undefined || access.firstMip >= mipEnd || mipEnd > mips ||
                access.firstLayer >= layerEnd || layerEnd > layers)
            {
                SE_LOG_ERROR("RenderGraph: pass '%s' names a part of '%s' that does not exist, or no state",
                             pass.name.c_str(), resource.name.c_str());
                return false;
            }
            for (uint32_t layer = access.firstLayer; layer < layerEnd; ++layer)
                for (uint32_t mip = access.firstMip; mip < mipEnd; ++mip)
                {
                    const size_t i = static_cast<size_t>(layer) * mips + mip;
                    if (used[i] && next[i] != access.state)
                    {
                        SE_LOG_ERROR("RenderGraph: pass '%s' uses '%s' in two states at once", pass.name.c_str(),
                                     resource.name.c_str());
                        return false;
                    }
                    if (resource.states[i] == State::Undefined && !IsWrite(access.state))
                    {
                        SE_LOG_ERROR("RenderGraph: pass '%s' reads '%s', which nothing has written", pass.name.c_str(),
                                     resource.name.c_str());
                        return false;
                    }
                    used[i] = true;
                    next[i] = access.state;
                    // Two writes need ordering even without a change of state.
                    needed[i] = resource.states[i] != access.state || IsWrite(access.state);
                }
        }
        Append(resource, next, needed, barriers);
        resource.states = std::move(next);
        if (pass.generatesMips)
            std::fill(resource.states.begin(), resource.states.end(), State::ShaderRead);
    }
    return true;
}

bool RenderGraph::Execute(CommandList& commands)
{
    std::vector<std::vector<State>> initial;
    initial.reserve(m_resources.size());
    for (const Resource& resource : m_resources)
        initial.push_back(resource.states);

    // All barriers first: a faulty graph must not record half a frame.
    std::vector<std::vector<Barrier>> barriers(m_passes.size() + 1);
    bool valid = !m_duplicateImport;
    for (size_t i = 0; valid && i < m_passes.size(); ++i)
        valid = Transition(m_passes[i], barriers[i]);
    for (Resource& resource : m_resources)
    {
        if (resource.final == State::Undefined)
            continue;
        std::vector<State> next = resource.states;
        std::vector<bool> needed(next.size());
        for (size_t i = 0; i < next.size(); ++i)
        {
            if (resource.states[i] == State::Undefined && !IsWrite(resource.final))
            {
                SE_LOG_ERROR("RenderGraph: no pass wrote all of '%s', so it cannot be handed on", resource.name.c_str());
                valid = false;
                break;
            }
            next[i] = resource.final;
            needed[i] = resource.states[i] != resource.final;
        }
        Append(resource, next, needed, barriers.back());
    }
    for (size_t i = 0; i < m_resources.size(); ++i)
        m_resources[i].states = std::move(initial[i]);
    if (!valid)
        return false;

    const auto record = [&](const std::vector<Barrier>& list) {
        if (!list.empty())
            commands.Barriers(list.data(), static_cast<uint32_t>(list.size()));
    };
    for (size_t i = 0; i < m_passes.size(); ++i)
    {
        record(barriers[i]); // outside the scope: waiting for the previous pass is not this one's time
        commands.BeginScope(m_passes[i].name.c_str());
        m_passes[i].record(commands);
        commands.EndScope();
    }
    record(barriers.back());
    return true;
}

} // namespace SE::Rhi
