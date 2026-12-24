#include "Engine/RHI/Rhi.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <numeric>
#include <optional>
#include <thread>
#include <tuple>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_video.h>
#include <d3d11_1.h>
#include <d3d11sdklayers.h>
#include <dxgi1_2.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <wrl/client.h>
#include "Engine/Core/Logger.h"
#include "RHI/D3D11/DxbcCompiler.h"

namespace SE::Rhi {

using Microsoft::WRL::ComPtr;

namespace {

constexpr uint64_t k_uploadPageSize = 1u << 20;
constexpr size_t   k_maxPageViews = 256; // per upload page, before its views are dropped at a frame start
constexpr float    k_reloadPollSeconds = 0.5f;
constexpr float    k_timingSmoothing = 0.1f;

DXGI_FORMAT ToDxgi(Format format)
{
    switch (format)
    {
    case Format::Unknown: return DXGI_FORMAT_UNKNOWN;
    case Format::R8_UNorm: return DXGI_FORMAT_R8_UNORM;
    case Format::RG8_UNorm: return DXGI_FORMAT_R8G8_UNORM;
    case Format::RGBA8_UNorm: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case Format::RGBA8_UNorm_sRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case Format::BGRA8_UNorm: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case Format::BGRA8_UNorm_sRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case Format::R16_UInt: return DXGI_FORMAT_R16_UINT;
    case Format::R16_UNorm: return DXGI_FORMAT_R16_UNORM;
    case Format::R16_Float: return DXGI_FORMAT_R16_FLOAT;
    case Format::RG16_Float: return DXGI_FORMAT_R16G16_FLOAT;
    case Format::RGBA16_Float: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case Format::R32_UInt: return DXGI_FORMAT_R32_UINT;
    case Format::R32_Float: return DXGI_FORMAT_R32_FLOAT;
    case Format::RG32_Float: return DXGI_FORMAT_R32G32_FLOAT;
    case Format::RGB32_Float: return DXGI_FORMAT_R32G32B32_FLOAT;
    case Format::RGBA32_Float: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case Format::BC1_UNorm: return DXGI_FORMAT_BC1_UNORM;
    case Format::BC1_UNorm_sRGB: return DXGI_FORMAT_BC1_UNORM_SRGB;
    case Format::BC2_UNorm: return DXGI_FORMAT_BC2_UNORM;
    case Format::BC2_UNorm_sRGB: return DXGI_FORMAT_BC2_UNORM_SRGB;
    case Format::BC3_UNorm: return DXGI_FORMAT_BC3_UNORM;
    case Format::BC3_UNorm_sRGB: return DXGI_FORMAT_BC3_UNORM_SRGB;
    case Format::BC4_UNorm: return DXGI_FORMAT_BC4_UNORM;
    case Format::BC5_UNorm: return DXGI_FORMAT_BC5_UNORM;
    case Format::BC6H_UFloat: return DXGI_FORMAT_BC6H_UF16;
    case Format::BC7_UNorm: return DXGI_FORMAT_BC7_UNORM;
    case Format::BC7_UNorm_sRGB: return DXGI_FORMAT_BC7_UNORM_SRGB;
    case Format::D16_UNorm: return DXGI_FORMAT_D16_UNORM;
    case Format::D32_Float: return DXGI_FORMAT_D32_FLOAT;
    }
    return DXGI_FORMAT_UNKNOWN;
}

// Resources with an sRGB pair or a sampled depth buffer need a typeless format for their views.
DXGI_FORMAT ResourceFormat(Format format)
{
    switch (ToLinear(format))
    {
    case Format::RGBA8_UNorm: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case Format::BGRA8_UNorm: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case Format::BC1_UNorm: return DXGI_FORMAT_BC1_TYPELESS;
    case Format::BC2_UNorm: return DXGI_FORMAT_BC2_TYPELESS;
    case Format::BC3_UNorm: return DXGI_FORMAT_BC3_TYPELESS;
    case Format::BC7_UNorm: return DXGI_FORMAT_BC7_TYPELESS;
    case Format::D16_UNorm: return DXGI_FORMAT_R16_TYPELESS;
    case Format::D32_Float: return DXGI_FORMAT_R32_TYPELESS;
    default: return ToDxgi(format);
    }
}

DXGI_FORMAT SampledFormat(Format format)
{
    if (format == Format::D16_UNorm) return DXGI_FORMAT_R16_UNORM;
    if (format == Format::D32_Float) return DXGI_FORMAT_R32_FLOAT;
    return ToDxgi(format);
}

bool Check(HRESULT hr, const char* what, const std::string& name)
{
    if (SUCCEEDED(hr))
        return true;
    SE_LOG_ERROR("RHI D3D11: %s '%s' failed (0x%08X)", what, name.c_str(), static_cast<unsigned>(hr));
    return false;
}

void SetName(ID3D11DeviceChild* object, const char* name)
{
    if (object && name && *name)
        object->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(std::strlen(name)), name);
}

// --- Resources -------------------------------------------------------------------

using RangeKey = std::pair<uint64_t, uint64_t>; // offset, size

class D3D11Buffer final : public Buffer
{
public:
    explicit D3D11Buffer(const BufferDesc& desc) : Buffer(desc) {}
    void* Native() const override { return buffer.Get(); }

    ComPtr<ID3D11Buffer> buffer;
    std::optional<State> state; // as declared by barriers; none for upload pages, which need no barriers
    std::map<RangeKey, ComPtr<ID3D11ShaderResourceView>>  srvs;
    std::map<RangeKey, ComPtr<ID3D11UnorderedAccessView>> uavs;
};

using ViewKey = std::tuple<Format, ViewType, uint32_t, uint32_t, uint32_t, uint32_t, bool>;

class D3D11Texture final : public Texture
{
public:
    explicit D3D11Texture(const TextureDesc& desc) : Texture(desc), states(size_t(desc.layers) * desc.mipLevels) {}
    void* Native() const override { return texture.Get(); }

    ComPtr<ID3D11Texture2D> texture;
    std::vector<State> states; // as declared by barriers, mips of layer 0 first
    ComPtr<ID3D11ShaderResourceView> whole[2]; // the common views: everything, linear and sRGB
    std::map<ViewKey, ComPtr<ID3D11ShaderResourceView>>  srvs;
    std::map<ViewKey, ComPtr<ID3D11UnorderedAccessView>> uavs;
    std::map<ViewKey, ComPtr<ID3D11RenderTargetView>>    rtvs;
    std::map<ViewKey, ComPtr<ID3D11DepthStencilView>>    dsvs;
};

class D3D11Sampler final : public Sampler
{
public:
    ComPtr<ID3D11SamplerState> state;
};

class D3D11Pipeline final : public Pipeline
{
public:
    std::optional<GraphicsPipelineDesc> graphics; // kept to rebuild after a shader reload
    std::optional<ComputePipelineDesc>  compute;
    ComPtr<ID3D11VertexShader>      vs;
    ComPtr<ID3D11PixelShader>       ps;
    ComPtr<ID3D11ComputeShader>     cs;
    ComPtr<ID3D11InputLayout>       layout;
    ComPtr<ID3D11RasterizerState>   raster;
    ComPtr<ID3D11DepthStencilState> depth;
    ComPtr<ID3D11BlendState>        blend;
    D3D11_PRIMITIVE_TOPOLOGY        topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    UINT                            strides[k_maxVertexStreams] = {};
};

Format FormatOf(const TextureView& view)
{
    return view.format == Format::Unknown ? view.texture->Desc().format : view.format;
}

uint32_t LayersOf(const TextureView& view)
{
    return view.layerCount == k_all ? view.texture->Desc().layers - view.firstLayer : view.layerCount;
}

uint32_t MipsOf(const TextureView& view)
{
    return view.mipCount == k_all ? view.texture->Desc().mipLevels - view.firstMip : view.mipCount;
}

ViewKey KeyOf(const TextureView& view, bool readOnly = false)
{
    return { FormatOf(view), view.type, view.firstMip, MipsOf(view), view.firstLayer, LayersOf(view), readOnly };
}

ID3D11ShaderResourceView* GetSrv(ID3D11Device* device, const TextureView& view)
{
    if (!view.texture)
        return nullptr;
    auto& texture = static_cast<D3D11Texture&>(*view.texture);
    const TextureDesc& td = texture.Desc();
    const Format format = FormatOf(view);
    const bool whole = view.type == ViewType::Texture2D && view.firstMip == 0 && MipsOf(view) == td.mipLevels;
    ComPtr<ID3D11ShaderResourceView>& srv =
        whole ? texture.whole[format != ToLinear(format) ? 1 : 0] : texture.srvs[KeyOf(view)];
    if (srv)
        return srv.Get();
    if (view.type == ViewType::Texture2D && td.layers != 1)
    {
        SE_LOG_ERROR("RHI: '%s' has %u layers; read it as Texture2DArray or Cube", td.name.c_str(), td.layers);
        return nullptr;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC desc = {};
    desc.Format = SampledFormat(format);
    if (view.type == ViewType::Cube)
    {
        if (LayersOf(view) != 6)
        {
            SE_LOG_ERROR("RHI: a cube view of '%s' needs 6 layers", td.name.c_str());
            return nullptr;
        }
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        desc.TextureCube.MostDetailedMip = view.firstMip;
        desc.TextureCube.MipLevels = MipsOf(view);
    }
    else if (view.type == ViewType::Texture2DArray)
    {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MostDetailedMip = view.firstMip;
        desc.Texture2DArray.MipLevels = MipsOf(view);
        desc.Texture2DArray.FirstArraySlice = view.firstLayer;
        desc.Texture2DArray.ArraySize = LayersOf(view);
    }
    else
    {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MostDetailedMip = view.firstMip;
        desc.Texture2D.MipLevels = MipsOf(view);
    }
    Check(device->CreateShaderResourceView(texture.texture.Get(), &desc, &srv), "shader view of", td.name);
    return srv.Get();
}

ID3D11UnorderedAccessView* GetUav(ID3D11Device* device, const TextureView& view)
{
    auto& texture = static_cast<D3D11Texture&>(*view.texture);
    auto& uav = texture.uavs[KeyOf(view)];
    if (uav)
        return uav.Get();
    D3D11_UNORDERED_ACCESS_VIEW_DESC desc = {};
    desc.Format = ToDxgi(FormatOf(view));
    if (view.type == ViewType::Texture2D && texture.Desc().layers == 1)
    {
        desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipSlice = view.firstMip;
    }
    else
    {
        desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = view.firstMip;
        desc.Texture2DArray.FirstArraySlice = view.firstLayer;
        desc.Texture2DArray.ArraySize = LayersOf(view);
    }
    Check(device->CreateUnorderedAccessView(texture.texture.Get(), &desc, &uav), "storage view of", texture.Desc().name);
    return uav.Get();
}

ID3D11RenderTargetView* GetRtv(ID3D11Device* device, const TextureView& view)
{
    auto& texture = static_cast<D3D11Texture&>(*view.texture);
    auto& rtv = texture.rtvs[KeyOf(view)];
    if (rtv)
        return rtv.Get();
    D3D11_RENDER_TARGET_VIEW_DESC desc = {};
    desc.Format = ToDxgi(FormatOf(view));
    if (texture.Desc().layers == 1)
    {
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipSlice = view.firstMip;
    }
    else
    {
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = view.firstMip;
        desc.Texture2DArray.FirstArraySlice = view.firstLayer;
        desc.Texture2DArray.ArraySize = LayersOf(view);
    }
    Check(device->CreateRenderTargetView(texture.texture.Get(), &desc, &rtv), "colour view of", texture.Desc().name);
    return rtv.Get();
}

ID3D11DepthStencilView* GetDsv(ID3D11Device* device, const TextureView& view, bool readOnly)
{
    auto& texture = static_cast<D3D11Texture&>(*view.texture);
    auto& dsv = texture.dsvs[KeyOf(view, readOnly)];
    if (dsv)
        return dsv.Get();
    D3D11_DEPTH_STENCIL_VIEW_DESC desc = {};
    desc.Format = ToDxgi(FormatOf(view));
    desc.Flags = readOnly ? D3D11_DSV_READ_ONLY_DEPTH : 0;
    if (texture.Desc().layers == 1)
    {
        desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipSlice = view.firstMip;
    }
    else
    {
        desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = view.firstMip;
        desc.Texture2DArray.FirstArraySlice = view.firstLayer;
        desc.Texture2DArray.ArraySize = LayersOf(view);
    }
    Check(device->CreateDepthStencilView(texture.texture.Get(), &desc, &dsv), "depth view of", texture.Desc().name);
    return dsv.Get();
}

// Structured views address whole elements, raw views (stride 0) 32-bit words.
ID3D11ShaderResourceView* GetSrv(ID3D11Device* device, const BufferSlice& slice)
{
    if (!slice.buffer)
        return nullptr;
    auto& buffer = static_cast<D3D11Buffer&>(*slice.buffer);
    auto& srv = buffer.srvs[{ slice.offset, slice.size }];
    if (srv)
        return srv.Get();
    const uint32_t stride = buffer.Desc().stride;
    const uint32_t element = stride ? stride : 4;
    D3D11_SHADER_RESOURCE_VIEW_DESC desc = {};
    desc.Format = stride ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
    desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    desc.BufferEx.FirstElement = static_cast<UINT>(slice.offset / element);
    desc.BufferEx.NumElements = static_cast<UINT>(slice.size / element);
    desc.BufferEx.Flags = stride ? 0 : D3D11_BUFFEREX_SRV_FLAG_RAW;
    Check(device->CreateShaderResourceView(buffer.buffer.Get(), &desc, &srv), "shader view of", buffer.Desc().name);
    return srv.Get();
}

ID3D11UnorderedAccessView* GetUav(ID3D11Device* device, const BufferSlice& slice)
{
    auto& buffer = static_cast<D3D11Buffer&>(*slice.buffer);
    auto& uav = buffer.uavs[{ slice.offset, slice.size }];
    if (uav)
        return uav.Get();
    const uint32_t stride = buffer.Desc().stride;
    const uint32_t element = stride ? stride : 4;
    D3D11_UNORDERED_ACCESS_VIEW_DESC desc = {};
    desc.Format = stride ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
    desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    desc.Buffer.FirstElement = static_cast<UINT>(slice.offset / element);
    desc.Buffer.NumElements = static_cast<UINT>(slice.size / element);
    desc.Buffer.Flags = stride ? 0 : D3D11_BUFFER_UAV_FLAG_RAW;
    Check(device->CreateUnorderedAccessView(buffer.buffer.Get(), &desc, &uav), "storage view of", buffer.Desc().name);
    return uav.Get();
}

ID3D11Buffer* Raw(const BufferSlice& slice)
{
    return slice.buffer ? static_cast<D3D11Buffer&>(*slice.buffer).buffer.Get() : nullptr;
}

ID3D11Texture2D* Raw(const Texture& texture)
{
    return static_cast<const D3D11Texture&>(texture).texture.Get();
}

// --- Commands --------------------------------------------------------------------

// Compares the states barriers declare with how resources are used. D3D11 itself needs no
// barriers, so without this a wrong one would only show on Vulkan.
class StateChecker
{
public:
    bool enabled = false;
    int  violations = 0;

    void Expect(const TextureView& view, State a, State b, const char* use)
    {
        if (!enabled || !view.texture)
            return;
        auto& texture = static_cast<D3D11Texture&>(*view.texture);
        const TextureDesc& desc = texture.Desc();
        for (uint32_t layer = view.firstLayer; layer < view.firstLayer + LayersOf(view); ++layer)
            for (uint32_t mip = view.firstMip; mip < view.firstMip + MipsOf(view); ++mip)
            {
                const State state = texture.states[size_t(layer) * desc.mipLevels + mip];
                if (state != a && state != b)
                    return Report(desc.name, use, state, a);
            }
    }
    void Expect(const TextureView& view, State a, const char* use) { Expect(view, a, a, use); }

    void Expect(const BufferSlice& slice, State a, const char* use)
    {
        if (!enabled || !slice.buffer)
            return;
        const auto& buffer = static_cast<const D3D11Buffer&>(*slice.buffer);
        if (buffer.state && *buffer.state != a)
            Report(buffer.Desc().name, use, *buffer.state, a);
    }

    void Report(const std::string& name, const char* use, State is, State needs)
    {
        ++violations;
        SE_LOG_WARN("RHI: '%s' %s in state %s, needs %s", name.c_str(), use, Name(is), Name(needs));
        std::fprintf(stderr, "RHI: '%s' %s in state %s, needs %s\n", name.c_str(), use, Name(is), Name(needs));
    }

private:
    static const char* Name(State state)
    {
        constexpr const char* k_names[] = { "Undefined", "ShaderRead", "Storage", "RenderTarget", "DepthWrite", "DepthRead",
                                            "VertexIndex", "Indirect", "CopySource", "CopyDest", "Present" };
        return k_names[static_cast<size_t>(state)];
    }
};

// GPU time of named scopes: a ring of frames whose queries are read without waiting.
class ScopeTimer
{
public:
    void Init(ID3D11Device* device, ID3D11DeviceContext* context)
    {
        m_device = device;
        m_context = context;
    }

    void BeginFrame()
    {
        Collect();
        Frame& frame = m_frames[m_write];
        m_active = !frame.pending && Create(frame);
        if (!m_active)
            return;
        frame.used = 0;
        frame.scopes.clear();
        m_context->Begin(frame.disjoint.Get());
    }

    void EndFrame()
    {
        if (!m_active)
            return;
        Frame& frame = m_frames[m_write];
        m_context->End(frame.disjoint.Get());
        frame.pending = true;
        m_write = (m_write + 1) % k_frames;
        m_active = false;
        m_open.clear();
    }

    void Begin(const char* name)
    {
        if (!m_active)
            return;
        size_t index = 0;
        while (index < timings.size() && timings[index].name != name)
            ++index;
        if (index == timings.size())
        {
            timings.push_back({ name, 0.0f });
            m_sampled.push_back(false);
        }
        Frame& frame = m_frames[m_write];
        m_open.push_back(frame.scopes.size());
        const size_t stamp = Stamp(frame);
        frame.scopes.push_back({ index, stamp, stamp });
    }

    void End()
    {
        if (!m_active || m_open.empty())
            return;
        Frame& frame = m_frames[m_write];
        frame.scopes[m_open.back()].end = Stamp(frame);
        m_open.pop_back();
    }

    std::vector<Device::ScopeTiming> timings;
    float                            frameMs = 0.0f;

private:
    static constexpr size_t k_frames = 4;
    struct Scope { size_t timing, begin, end; };
    struct Frame
    {
        ComPtr<ID3D11Query>              disjoint;
        std::vector<ComPtr<ID3D11Query>> stamps;
        size_t                           used = 0;
        std::vector<Scope>               scopes;
        bool                             pending = false;
    };

    bool Create(Frame& frame)
    {
        const D3D11_QUERY_DESC desc = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        return frame.disjoint || SUCCEEDED(m_device->CreateQuery(&desc, &frame.disjoint));
    }

    size_t Stamp(Frame& frame)
    {
        if (frame.used == frame.stamps.size())
        {
            const D3D11_QUERY_DESC desc = { D3D11_QUERY_TIMESTAMP, 0 };
            Check(m_device->CreateQuery(&desc, &frame.stamps.emplace_back()), "timestamp query", "");
        }
        if (frame.stamps[frame.used])
            m_context->End(frame.stamps[frame.used].Get());
        return frame.used++;
    }

    void Collect()
    {
        for (; m_frames[m_read].pending; m_read = (m_read + 1) % k_frames)
        {
            Frame& frame = m_frames[m_read];
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
            HRESULT hr = m_context->GetData(frame.disjoint.Get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH);
            m_ticks.assign(frame.used, 0);
            for (size_t i = 0; hr == S_OK && i < frame.used; ++i)
                hr = frame.stamps[i] ? m_context->GetData(frame.stamps[i].Get(), &m_ticks[i], sizeof(uint64_t),
                                                          D3D11_ASYNC_GETDATA_DONOTFLUSH)
                                     : E_FAIL;
            if (hr == S_FALSE) // the disjoint query can finish before the stamps inside it
                return;
            frame.pending = false;
            if (FAILED(hr) || disjoint.Disjoint || disjoint.Frequency == 0 || frame.scopes.empty())
                continue;

            const auto ms = [&](uint64_t begin, uint64_t end) {
                return static_cast<float>(1000.0 * static_cast<double>(end - begin) / static_cast<double>(disjoint.Frequency));
            };
            const auto smooth = [](float& average, float value, bool first) {
                average = first ? value : average + k_timingSmoothing * (value - average);
            };
            m_sums.assign(timings.size(), -1.0f); // a scope opened twice counts both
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
                smooth(timings[i].ms, (std::max)(m_sums[i], 0.0f), !m_sampled[i]);
                m_sampled[i] = true;
            }
            smooth(frameMs, ms(m_ticks[frame.scopes.front().begin], last), !m_haveSample);
            m_haveSample = true;
        }
    }

    ID3D11Device*        m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    Frame                m_frames[k_frames];
    size_t               m_write = 0, m_read = 0;
    std::vector<uint64_t> m_ticks;
    std::vector<float>   m_sums;
    std::vector<bool>    m_sampled; // per timing
    std::vector<size_t>  m_open;
    bool                 m_active = false;
    bool                 m_haveSample = false;
};

class D3D11Readback final : public Readback
{
public:
    const void* Data(bool wait) override
    {
        if (m_data.empty())
        {
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            const HRESULT hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING || !Check(hr, "mapping a readback", ""))
                return nullptr;
            m_rowPitch = mapped.RowPitch;
            m_data.resize(rows ? static_cast<size_t>(mapped.RowPitch) * rows : static_cast<size_t>(size));
            std::memcpy(m_data.data(), mapped.pData, m_data.size());
            context->Unmap(staging.Get(), 0);
            staging.Reset();
        }
        return m_data.data();
    }
    uint32_t RowPitch() const override { return m_rowPitch; }

    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Resource>      staging;
    uint32_t                    rows = 0; // texel or block rows; 0 for buffers
    uint64_t                    size = 0;

private:
    std::vector<uint8_t> m_data;
    uint32_t             m_rowPitch = 0;
};

// Everything a stage can read, resolved to D3D11 objects.
struct BoundSlots
{
    struct Constant
    {
        ID3D11Buffer* buffer = nullptr;
        UINT          first = 0, count = 0; // in 16-byte constants
        bool operator!=(const Constant& o) const { return buffer != o.buffer || first != o.first || count != o.count; }
    };
    Constant                  constants[k_maxConstantSlots];
    ID3D11ShaderResourceView* views[k_maxTextureSlots] = {};
    ID3D11SamplerState*       samplers[k_maxSamplerSlots] = {};
    ID3D11UnorderedAccessView* storage[k_maxStorageSlots] = {};
};

// The range of slots that differ, so a draw only touches what changed.
template <class T, size_t N>
bool Changed(const T (&now)[N], const T (&next)[N], UINT& first, UINT& count)
{
    size_t begin = 0, end = N;
    while (begin < N && !(now[begin] != next[begin]))
        ++begin;
    while (end > begin && !(now[end - 1] != next[end - 1]))
        --end;
    first = static_cast<UINT>(begin);
    count = static_cast<UINT>(end - begin);
    return count != 0;
}

class D3D11CommandList final : public CommandList
{
public:
    void Init(ID3D11Device* device, ID3D11DeviceContext1* context, bool checkStates)
    {
        m_device = device;
        m_context = context;
        checker.enabled = checkStates;
        timer.Init(device, context);
        context->QueryInterface(IID_PPV_ARGS(&m_annotation));
    }

    void Barriers(const Barrier* barriers, uint32_t count) override
    {
        // D3D11 drops a view whose resource is still bound for the opposite access, so unbind first.
        Unbind();
        for (uint32_t i = 0; i < count; ++i)
        {
            const Barrier& b = barriers[i];
            if (b.texture)
            {
                auto& texture = static_cast<D3D11Texture&>(*b.texture);
                TextureView range(b.texture);
                range.firstMip = b.firstMip;
                range.mipCount = b.mipCount;
                range.firstLayer = b.firstLayer;
                range.layerCount = b.layerCount;
                if (b.before != State::Undefined)
                    checker.Expect(range, b.before, "leaves a state it is not in:");
                for (uint32_t layer = b.firstLayer; layer < b.firstLayer + LayersOf(range); ++layer)
                    for (uint32_t mip = b.firstMip; mip < b.firstMip + MipsOf(range); ++mip)
                        texture.states[size_t(layer) * texture.Desc().mipLevels + mip] = b.after;
            }
            else if (b.buffer)
            {
                if (b.before != State::Undefined)
                    checker.Expect(BufferSlice{ b.buffer }, b.before, "leaves a state it is not in:");
                static_cast<D3D11Buffer&>(*b.buffer).state = b.after;
            }
        }
    }

    void BeginRenderPass(const RenderPassDesc& desc) override
    {
        Unbind();
        ID3D11RenderTargetView* rtvs[k_maxColorTargets] = {};
        const TextureView* sized = desc.depth.view.texture ? &desc.depth.view : nullptr;
        for (uint32_t i = 0; i < desc.colors.Count(); ++i)
        {
            const ColorAttachment& color = desc.colors[i];
            TextureView mip = color.view;
            mip.mipCount = 1;
            checker.Expect(mip, State::RenderTarget, "is a colour attachment");
            rtvs[i] = GetRtv(m_device, mip);
            if (color.load == LoadOp::Clear)
                m_context->ClearRenderTargetView(rtvs[i], color.clear);
            else if (color.load == LoadOp::Discard)
                m_context->DiscardView(rtvs[i]);
            sized = &color.view;
        }
        ID3D11DepthStencilView* dsv = nullptr;
        if (desc.depth.view.texture)
        {
            TextureView mip = desc.depth.view;
            mip.mipCount = 1;
            checker.Expect(mip, desc.depth.readOnly ? State::DepthRead : State::DepthWrite, "is the depth attachment");
            dsv = GetDsv(m_device, mip, desc.depth.readOnly);
            if (desc.depth.load == LoadOp::Clear)
                m_context->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, desc.depth.clear, 0);
            else if (desc.depth.load == LoadOp::Discard)
                m_context->DiscardView(dsv);
        }
        m_context->OMSetRenderTargets(desc.colors.Count(), rtvs, dsv);
        m_discardDepth = desc.depth.store == StoreOp::Discard ? dsv : nullptr;
        if (sized)
        {
            const TextureDesc& target = sized->texture->Desc();
            const uint32_t width  = (std::max)(target.width >> sized->firstMip, 1u);
            const uint32_t height = (std::max)(target.height >> sized->firstMip, 1u);
            SetViewport({ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f });
            SetScissor({ 0, 0, width, height });
        }
    }

    void EndRenderPass() override
    {
        m_context->OMSetRenderTargets(0, nullptr, nullptr);
        if (m_discardDepth)
            m_context->DiscardView(m_discardDepth);
        m_discardDepth = nullptr;
        Unbind();
    }

    void SetViewport(const Viewport& v) override
    {
        const D3D11_VIEWPORT viewport = { v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth };
        m_context->RSSetViewports(1, &viewport);
    }

    void SetScissor(const Rect& r) override
    {
        const D3D11_RECT rect = { r.x, r.y, r.x + static_cast<LONG>(r.width), r.y + static_cast<LONG>(r.height) };
        m_context->RSSetScissorRects(1, &rect);
    }

    void SetPipeline(const PipelinePtr& pipeline) override
    {
        auto next = std::static_pointer_cast<D3D11Pipeline>(pipeline);
        if (!m_pipeline || !m_pipeline->cs != !next->cs)
            m_dirty = true; // compute and graphics bind separately
        m_pipeline = std::move(next);
        if (m_pipeline->cs)
        {
            m_context->CSSetShader(m_pipeline->cs.Get(), nullptr, 0);
            return;
        }
        const float factor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        m_context->VSSetShader(m_pipeline->vs.Get(), nullptr, 0);
        m_context->PSSetShader(m_pipeline->ps.Get(), nullptr, 0);
        m_context->IASetInputLayout(m_pipeline->layout.Get());
        m_context->IASetPrimitiveTopology(m_pipeline->topology);
        m_context->RSSetState(m_pipeline->raster.Get());
        m_context->OMSetDepthStencilState(m_pipeline->depth.Get(), 0);
        m_context->OMSetBlendState(m_pipeline->blend.Get(), factor, 0xFFFFFFFF);
    }

    void SetPassBindings(const Bindings& bindings) override
    {
        BoundSlots pass;
        Resolve(bindings, pass);
        m_pass = pass;
        // Later draws bind these again, possibly after their owner is gone.
        m_passReferences.clear();
        const auto hold = [this](ID3D11DeviceChild* object) {
            if (object)
                m_passReferences.emplace_back(object);
        };
        for (const auto& constant : pass.constants) hold(constant.buffer);
        for (auto* view : pass.views) hold(view);
        for (auto* sampler : pass.samplers) hold(sampler);
        for (auto* storage : pass.storage) hold(storage);
        m_dirty = true;
    }

    void SetBindings(const Bindings& bindings) override
    {
        BoundSlots next = m_pass;
        Resolve(bindings, next);
        Bind(next);
    }

    // Binds now, not at the draw: from here on the context keeps the objects alive.
    void Bind(const BoundSlots& next)
    {
        m_dirty = false;
        const bool compute = m_pipeline && m_pipeline->cs;
        BoundSlots& now = compute ? m_compute : m_graphics;
        UINT first = 0, count = 0;

        if (compute && Changed(now.storage, next.storage, first, count))
            m_context->CSSetUnorderedAccessViews(first, count, next.storage + first, nullptr);
        if (Changed(now.constants, next.constants, first, count))
        {
            ID3D11Buffer* buffers[k_maxConstantSlots];
            UINT offsets[k_maxConstantSlots], sizes[k_maxConstantSlots];
            for (UINT i = 0; i < count; ++i)
            {
                buffers[i] = next.constants[first + i].buffer;
                offsets[i] = next.constants[first + i].first;
                sizes[i] = next.constants[first + i].count;
            }
            if (compute)
                m_context->CSSetConstantBuffers1(first, count, buffers, offsets, sizes);
            else
            {
                m_context->VSSetConstantBuffers1(first, count, buffers, offsets, sizes);
                m_context->PSSetConstantBuffers1(first, count, buffers, offsets, sizes);
            }
        }
        if (Changed(now.views, next.views, first, count))
        {
            if (compute)
                m_context->CSSetShaderResources(first, count, next.views + first);
            else
            {
                m_context->VSSetShaderResources(first, count, next.views + first);
                m_context->PSSetShaderResources(first, count, next.views + first);
            }
        }
        if (Changed(now.samplers, next.samplers, first, count))
        {
            if (compute)
                m_context->CSSetSamplers(first, count, next.samplers + first);
            else
            {
                m_context->VSSetSamplers(first, count, next.samplers + first);
                m_context->PSSetSamplers(first, count, next.samplers + first);
            }
        }
        now = next;
    }

    void SetVertexBuffer(uint32_t stream, const BufferSlice& slice) override
    {
        checker.Expect(slice, State::VertexIndex, "is a vertex buffer");
        ID3D11Buffer* buffer = Raw(slice);
        const UINT stride = m_pipeline ? m_pipeline->strides[stream] : 0;
        const UINT offset = static_cast<UINT>(slice.offset);
        m_context->IASetVertexBuffers(stream, 1, &buffer, &stride, &offset);
    }

    void SetIndexBuffer(const BufferSlice& slice, Format format) override
    {
        checker.Expect(slice, State::VertexIndex, "is an index buffer");
        m_context->IASetIndexBuffer(Raw(slice), ToDxgi(format), static_cast<UINT>(slice.offset));
    }

    void Draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance) override
    {
        BindLeftovers();
        m_context->DrawInstanced(vertices, instances, firstVertex, firstInstance);
    }

    void DrawIndexed(uint32_t indices, uint32_t instances, uint32_t firstIndex, int32_t vertexOffset,
                     uint32_t firstInstance) override
    {
        BindLeftovers();
        m_context->DrawIndexedInstanced(indices, instances, firstIndex, vertexOffset, firstInstance);
    }

    void DrawIndexedIndirect(Buffer& arguments, uint64_t offset) override
    {
        BindLeftovers();
        checker.Expect(BufferSlice{ &arguments }, State::Indirect, "holds draw arguments");
        m_context->DrawIndexedInstancedIndirect(static_cast<D3D11Buffer&>(arguments).buffer.Get(),
                                                static_cast<UINT>(offset));
    }

    void Dispatch(uint32_t x, uint32_t y, uint32_t z) override
    {
        BindLeftovers();
        m_context->Dispatch(x, y, z);
    }

    void ClearStorageBuffer(Buffer& buffer, uint32_t value) override
    {
        const BufferSlice whole = { &buffer, 0, buffer.Desc().size };
        checker.Expect(whole, State::Storage, "is cleared");
        const UINT values[4] = { value, value, value, value };
        m_context->ClearUnorderedAccessViewUint(GetUav(m_device, whole), values);
    }

    void CopyBuffer(Buffer& dst, uint64_t dstOffset, const BufferSlice& src) override
    {
        checker.Expect(BufferSlice{ &dst }, State::CopyDest, "is copied to");
        checker.Expect(src, State::CopySource, "is copied from");
        const D3D11_BOX box = { static_cast<UINT>(src.offset), 0, 0, static_cast<UINT>(src.offset + src.size), 1, 1 };
        m_context->CopySubresourceRegion(static_cast<D3D11Buffer&>(dst).buffer.Get(), 0, static_cast<UINT>(dstOffset),
                                         0, 0, Raw(src), 0, &box);
    }

    void CopyTexture(Texture& dst, Texture& src) override
    {
        checker.Expect(Whole(dst), State::CopyDest, "is copied to");
        checker.Expect(Whole(src), State::CopySource, "is copied from");
        m_context->CopyResource(Raw(dst), Raw(src));
    }

    void CopyTextureRegion(Texture& dst, uint32_t dstMip, uint32_t dstLayer, uint32_t dstX, uint32_t dstY,
                           Texture& src, uint32_t srcMip, uint32_t srcLayer, const Rect& r) override
    {
        checker.Expect(Subresource(dst, dstMip, dstLayer), State::CopyDest, "is copied to");
        checker.Expect(Subresource(src, srcMip, srcLayer), State::CopySource, "is copied from");
        const D3D11_BOX box = { static_cast<UINT>(r.x), static_cast<UINT>(r.y), 0,
                                static_cast<UINT>(r.x) + r.width, static_cast<UINT>(r.y) + r.height, 1 };
        m_context->CopySubresourceRegion(Raw(dst), D3D11CalcSubresource(dstMip, dstLayer, dst.Desc().mipLevels), dstX,
                                         dstY, 0, Raw(src), D3D11CalcSubresource(srcMip, srcLayer, src.Desc().mipLevels),
                                         &box);
    }

    void GenerateMips(Texture& texture, State before) override
    {
        const TextureDesc& desc = texture.Desc();
        for (uint32_t layer = 0; layer < desc.layers; ++layer)
            checker.Expect(Subresource(texture, 0, layer), before, "is the source of its mips");
        Unbind();
        TextureView view = Whole(texture);
        view.type = desc.cube ? ViewType::Cube : desc.layers > 1 ? ViewType::Texture2DArray : ViewType::Texture2D;
        m_context->GenerateMips(GetSrv(m_device, view));
        auto& states = static_cast<D3D11Texture&>(texture).states;
        std::fill(states.begin(), states.end(), State::ShaderRead);
    }

    ReadbackPtr ReadTexture(Texture& texture, uint32_t mip, uint32_t layer) override
    {
        checker.Expect(Subresource(texture, mip, layer), State::CopySource, "is read back");
        const TextureDesc& desc = texture.Desc();
        const uint32_t block = GetFormatInfo(desc.format).blockSize;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = (std::max)(desc.width >> mip, 1u);
        td.Height = (std::max)(desc.height >> mip, 1u);
        td.MipLevels = td.ArraySize = 1;
        td.Format = ResourceFormat(desc.format);
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        if (!Check(m_device->CreateTexture2D(&td, nullptr, &staging), "readback of", desc.name))
            return nullptr;
        m_context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, Raw(texture),
                                         D3D11CalcSubresource(mip, layer, desc.mipLevels), nullptr);
        auto readback = std::make_shared<D3D11Readback>();
        readback->context = m_context;
        readback->staging = staging;
        readback->rows = (td.Height + block - 1) / block;
        return readback;
    }

    ReadbackPtr ReadBuffer(const BufferSlice& slice) override
    {
        checker.Expect(slice, State::CopySource, "is read back");
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = static_cast<UINT>(slice.size);
        bd.Usage = D3D11_USAGE_STAGING;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> staging;
        if (!Check(m_device->CreateBuffer(&bd, nullptr, &staging), "readback of", slice.buffer->Desc().name))
            return nullptr;
        const D3D11_BOX box = { static_cast<UINT>(slice.offset), 0, 0, static_cast<UINT>(slice.offset + slice.size), 1, 1 };
        m_context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, Raw(slice), 0, &box);
        auto readback = std::make_shared<D3D11Readback>();
        readback->context = m_context;
        readback->staging = staging;
        readback->size = slice.size;
        return readback;
    }

    void BeginScope(const char* name) override
    {
        timer.Begin(name);
        if (!m_annotation)
            return;
        wchar_t wide[64];
        size_t length = 0;
        for (; name[length] && length + 1 < std::size(wide); ++length)
            wide[length] = static_cast<wchar_t>(name[length]);
        wide[length] = 0;
        m_annotation->BeginEvent(wide);
    }

    void EndScope() override
    {
        timer.End();
        if (m_annotation)
            m_annotation->EndEvent();
    }

    void* Native() override { return static_cast<ID3D11DeviceContext*>(m_context); }

    // Clears every slot, whatever we believe is bound; the render targets stay.
    void InvalidateState() override
    {
        const BoundSlots none;
        ID3D11Buffer* buffers[k_maxConstantSlots] = {};
        m_context->VSSetConstantBuffers(0, k_maxConstantSlots, buffers);
        m_context->PSSetConstantBuffers(0, k_maxConstantSlots, buffers);
        m_context->CSSetConstantBuffers(0, k_maxConstantSlots, buffers);
        m_context->VSSetShaderResources(0, k_maxTextureSlots, none.views);
        m_context->PSSetShaderResources(0, k_maxTextureSlots, none.views);
        m_context->CSSetShaderResources(0, k_maxTextureSlots, none.views);
        m_context->VSSetSamplers(0, k_maxSamplerSlots, none.samplers);
        m_context->PSSetSamplers(0, k_maxSamplerSlots, none.samplers);
        m_context->CSSetSamplers(0, k_maxSamplerSlots, none.samplers);
        m_context->CSSetUnorderedAccessViews(0, k_maxStorageSlots, none.storage, nullptr);
        m_context->VSSetShader(nullptr, nullptr, 0);
        m_context->PSSetShader(nullptr, nullptr, 0);
        m_context->CSSetShader(nullptr, nullptr, 0);
        m_context->IASetInputLayout(nullptr);
        m_context->RSSetState(nullptr); // the default has no scissor test, unlike our pipelines
        m_context->OMSetDepthStencilState(nullptr, 0);
        m_context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        Forget();
    }

    // Drops all bindings, so no resource stays bound for its old access.
    void Unbind()
    {
        const BoundSlots none;
        UINT first = 0, count = 0;
        if (Changed(m_graphics.views, none.views, first, count))
        {
            m_context->VSSetShaderResources(first, count, none.views);
            m_context->PSSetShaderResources(first, count, none.views);
        }
        if (Changed(m_compute.views, none.views, first, count))
            m_context->CSSetShaderResources(first, count, none.views);
        if (Changed(m_compute.storage, none.storage, first, count))
            m_context->CSSetUnorderedAccessViews(first, count, none.storage, nullptr);
        std::fill(std::begin(m_graphics.views), std::end(m_graphics.views), nullptr);
        std::fill(std::begin(m_compute.views), std::end(m_compute.views), nullptr);
        std::fill(std::begin(m_compute.storage), std::end(m_compute.storage), nullptr);
        m_pass = {};
        m_passReferences.clear();
        m_dirty = true; // a draw without bindings must drop leftover constants and samplers
    }

    void Reset()
    {
        m_context->ClearState();
        Forget();
    }

    StateChecker checker;
    ScopeTimer   timer;

private:
    static TextureView Whole(Texture& texture)
    {
        TextureView view(&texture);
        view.layerCount = k_all;
        return view;
    }

    static TextureView Subresource(Texture& texture, uint32_t mip, uint32_t layer)
    {
        TextureView view(&texture);
        view.firstMip = mip;
        view.mipCount = 1;
        view.firstLayer = layer;
        return view;
    }

    // For a draw that set no bindings since the last barrier, pass or switch to compute.
    void BindLeftovers()
    {
        if (m_dirty)
            Bind(m_pass);
    }

    void Forget()
    {
        m_pass = m_graphics = m_compute = {};
        m_passReferences.clear();
        m_dirty = true;
        m_pipeline.reset();
    }

    void Resolve(const Bindings& bindings, BoundSlots& slots)
    {
        for (const auto& b : bindings.storageTextures)
        {
            TextureView mip = b.view;
            mip.mipCount = 1;
            checker.Expect(mip, State::Storage, "is written by a shader");
            slots.storage[b.slot] = GetUav(m_device, mip);
        }
        for (const auto& b : bindings.storageBuffers)
        {
            checker.Expect(b.slice, State::Storage, "is written by a shader");
            slots.storage[b.slot] = GetUav(m_device, b.slice);
        }
        for (const auto& b : bindings.constants)
            slots.constants[b.slot] = { Raw(b.slice), static_cast<UINT>(b.slice.offset / 16),
                                        static_cast<UINT>((b.slice.size + 255) / 256 * 16) }; // whole 256-byte blocks
        for (const auto& b : bindings.textures)
        {
            checker.Expect(b.view, State::ShaderRead, State::DepthRead, "is read by a shader");
            slots.views[b.slot] = GetSrv(m_device, b.view);
        }
        for (const auto& b : bindings.buffers)
        {
            checker.Expect(b.slice, State::ShaderRead, "is read by a shader");
            slots.views[b.slot] = GetSrv(m_device, b.slice);
        }
        for (const auto& b : bindings.samplers)
            slots.samplers[b.slot] = b.sampler ? static_cast<D3D11Sampler&>(*b.sampler).state.Get() : nullptr;
    }

    ID3D11Device*                     m_device = nullptr;
    ID3D11DeviceContext1*             m_context = nullptr;
    ComPtr<ID3DUserDefinedAnnotation> m_annotation;
    std::shared_ptr<D3D11Pipeline>    m_pipeline;
    ID3D11DepthStencilView*           m_discardDepth = nullptr;
    BoundSlots                        m_pass, m_graphics, m_compute; // wanted by the pass; bound now
    std::vector<ComPtr<ID3D11DeviceChild>> m_passReferences;
    bool                              m_dirty = false;
};

// --- Device ----------------------------------------------------------------------

D3D11_BLEND ToD3D(BlendFactor factor)
{
    constexpr D3D11_BLEND k_factors[] = {
        D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_DEST_COLOR,
        D3D11_BLEND_INV_DEST_COLOR, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
        D3D11_BLEND_INV_DEST_ALPHA,
    };
    return k_factors[static_cast<size_t>(factor)];
}

D3D11_BLEND_OP ToD3D(BlendOp op) { return static_cast<D3D11_BLEND_OP>(D3D11_BLEND_OP_ADD + static_cast<int>(op)); }
D3D11_COMPARISON_FUNC ToD3D(Compare compare)
{
    return static_cast<D3D11_COMPARISON_FUNC>(D3D11_COMPARISON_NEVER + static_cast<int>(compare));
}

D3D11_TEXTURE_ADDRESS_MODE ToD3D(AddressMode mode)
{
    switch (mode)
    {
    case AddressMode::Clamp: return D3D11_TEXTURE_ADDRESS_CLAMP;
    case AddressMode::Border: return D3D11_TEXTURE_ADDRESS_BORDER;
    case AddressMode::Mirror: return D3D11_TEXTURE_ADDRESS_MIRROR;
    case AddressMode::Wrap: break;
    }
    return D3D11_TEXTURE_ADDRESS_WRAP;
}

class D3D11Device final : public Device
{
public:
    Api GetApi() const override { return Api::D3D11; }

    bool Init(const DeviceDesc& desc)
    {
        const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        const auto create = [&](UINT flags) {
            return D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                     static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &m_device, nullptr,
                                     &m_baseContext);
        };
        HRESULT hr = create(desc.debug ? D3D11_CREATE_DEVICE_DEBUG : 0);
        if (FAILED(hr) && desc.debug)
        {
            SE_LOG_WARN("RHI D3D11: debug layer unavailable");
            hr = create(0);
        }
        if (!Check(hr, "creating the device", "") || !Check(m_baseContext.As(&m_context), "D3D11.1 context", ""))
            return false;

        // The upload rings append while the GPU reads, for constants and shader views too.
        D3D11_FEATURE_DATA_D3D11_OPTIONS options = {};
        if (FAILED(m_device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))) ||
            !options.ConstantBufferOffsetting || !options.MapNoOverwriteOnDynamicConstantBuffer ||
            !options.MapNoOverwriteOnDynamicBufferSRV)
        {
            SE_LOG_ERROR("RHI D3D11: the driver lacks D3D11.1 buffer offsets");
            return false;
        }
        m_device.As(&m_messages); // only with the debug layer
        m_commands.Init(m_device.Get(), m_context.Get(), desc.debug);
        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC ad = {};
        if (SUCCEEDED(m_device.As(&dxgiDevice)) && SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->GetDesc(&ad)))
        {
            char name[sizeof(ad.Description) / sizeof(wchar_t) * 3 + 1] = {};
            WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof(name), nullptr, nullptr);
            m_adapterName = name;
            static_assert(sizeof(ad.AdapterLuid) == sizeof(m_adapterLuid));
            std::memcpy(&m_adapterLuid, &ad.AdapterLuid, sizeof(m_adapterLuid));
        }
        return !desc.window || CreateSwapChain(desc.window, desc.width, desc.height);
    }

    ~D3D11Device() override
    {
        m_rings.clear();
        m_backBuffer.reset();
        if (Counted::Live() > 0)
            SE_LOG_ERROR("RHI: %d resource(s) outlive the device", Counted::Live());
        if (m_context)
            m_context->ClearState();
    }

    BufferPtr CreateBuffer(const BufferDesc& desc, const void* data) override
    {
        auto buffer = std::make_shared<D3D11Buffer>(desc);
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = static_cast<UINT>(Has(desc.usage, Usage::Constant) ? (desc.size + 255) / 256 * 256 : desc.size);
        bd.Usage = D3D11_USAGE_DEFAULT;
        FillBinding(desc, bd);
        std::vector<uint8_t> padded; // D3D reads ByteWidth bytes, the caller only has desc.size
        if (data && bd.ByteWidth != desc.size)
        {
            padded.resize(bd.ByteWidth);
            std::memcpy(padded.data(), data, static_cast<size_t>(desc.size));
            data = padded.data();
        }
        const D3D11_SUBRESOURCE_DATA initial = { data, 0, 0 };
        if (!Check(m_device->CreateBuffer(&bd, data ? &initial : nullptr, &buffer->buffer), "buffer", desc.name))
            return nullptr;
        SetName(buffer->buffer.Get(), desc.name.c_str());
        // Read-only buffers start where they are used; the rest waits for a first barrier.
        buffer->state = Has(desc.usage, Usage::Storage) ? State::Storage
                      : Has(desc.usage, Usage::ShaderRead) ? State::ShaderRead : State::VertexIndex;
        return buffer;
    }

    TexturePtr CreateTexture(const TextureDesc& desc, const std::vector<TextureData>& data) override
    {
        const bool everyMip = data.size() == static_cast<size_t>(desc.layers) * desc.mipLevels;
        const bool firstMips = !everyMip && data.size() == desc.layers;
        if (!data.empty() && !everyMip && !firstMips)
        {
            SE_LOG_ERROR("RHI: texture '%s' has %u layers of %u mips, got data for %zu", desc.name.c_str(), desc.layers,
                         desc.mipLevels, data.size());
            return nullptr;
        }
        auto texture = std::make_shared<D3D11Texture>(desc);
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = desc.width;
        td.Height = desc.height;
        td.MipLevels = desc.mipLevels;
        td.ArraySize = desc.layers;
        td.Format = ResourceFormat(desc.format);
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        if (Has(desc.usage, Usage::ShaderRead)) td.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
        if (Has(desc.usage, Usage::Storage)) td.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        if (Has(desc.usage, Usage::RenderTarget)) td.BindFlags |= D3D11_BIND_RENDER_TARGET;
        if (Has(desc.usage, Usage::DepthStencil)) td.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
        if (desc.cube) td.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;
        if (desc.mipLevels > 1 && Has(desc.usage, Usage::ShaderRead) && Has(desc.usage, Usage::RenderTarget))
            td.MiscFlags |= D3D11_RESOURCE_MISC_GENERATE_MIPS;
        std::vector<D3D11_SUBRESOURCE_DATA> initial;
        initial.reserve(data.size());
        for (const TextureData& d : data)
            initial.push_back({ d.pixels, d.rowPitch, d.slicePitch });
        if (!Check(m_device->CreateTexture2D(&td, everyMip ? initial.data() : nullptr, &texture->texture), "texture",
                   desc.name))
            return nullptr;
        for (uint32_t layer = 0; firstMips && layer < desc.layers; ++layer)
            m_context->UpdateSubresource(texture->texture.Get(), D3D11CalcSubresource(0, layer, desc.mipLevels), nullptr,
                                         initial[layer].pSysMem, initial[layer].SysMemPitch,
                                         initial[layer].SysMemSlicePitch);
        if (!data.empty())
            std::fill(texture->states.begin(), texture->states.end(), State::ShaderRead);
        SetName(texture->texture.Get(), desc.name.c_str());
        return texture;
    }

    SamplerPtr CreateSampler(const SamplerDesc& desc) override
    {
        D3D11_SAMPLER_DESC sd = {};
        const bool linear = desc.filter == Filter::Linear;
        const bool mipLinear = desc.mipFilter != Filter::Point;
        const auto reduction = desc.comparison ? D3D11_FILTER_REDUCTION_TYPE_COMPARISON : D3D11_FILTER_REDUCTION_TYPE_STANDARD;
        if (desc.filter == Filter::Anisotropic)
            sd.Filter = D3D11_ENCODE_ANISOTROPIC_FILTER(reduction);
        else
            sd.Filter = D3D11_ENCODE_BASIC_FILTER(linear ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                                                  linear ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                                                  mipLinear ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                                                  reduction);
        sd.AddressU = ToD3D(desc.addressU);
        sd.AddressV = ToD3D(desc.addressV);
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; // no 3D textures
        sd.MipLODBias = desc.mipBias;
        sd.MaxAnisotropy = desc.maxAnisotropy;
        sd.ComparisonFunc = ToD3D(desc.compare);
        for (float& channel : sd.BorderColor)
            channel = desc.borderWhite ? 1.0f : 0.0f;
        sd.MaxLOD = desc.maxLod;
        auto sampler = std::make_shared<D3D11Sampler>();
        // The runtime returns the same object for the same description.
        if (!Check(m_device->CreateSamplerState(&sd, &sampler->state), "sampler", ""))
            return nullptr;
        return sampler;
    }

    PipelinePtr CreatePipeline(const GraphicsPipelineDesc& desc) override { return Create(desc); }
    PipelinePtr CreatePipeline(const ComputePipelineDesc& desc) override { return Create(desc); }

    void PollShaderReload(float deltaTime) override
    {
        m_reloadTimer += deltaTime;
        if (m_reloadTimer < k_reloadPollSeconds)
            return;
        m_reloadTimer = 0.0f;
        bool changed = false;
        for (auto& [key, shader] : m_shaders)
            if (shader.Changed())
            {
                ComPtr<ID3DBlob> blob;
                std::vector<std::filesystem::path> files;
                shader.reloaded = CompileDxbc(shader.desc.path, shader.desc.entry.c_str(), shader.target.c_str(),
                                              Defines(shader.desc), blob, &files);
                shader.failed = !shader.reloaded;
                if (shader.reloaded)
                {
                    SE_LOG_INFO("RHI: reloaded %s", key.c_str());
                    shader.blob = blob;
                    shader.Watch(files);
                    changed = true;
                }
            }
        if (!changed)
            return;
        m_pipelines.erase(std::remove_if(m_pipelines.begin(), m_pipelines.end(),
                                         [](const std::weak_ptr<D3D11Pipeline>& p) { return p.expired(); }),
                          m_pipelines.end());
        for (const auto& weak : m_pipelines)
        {
            const auto pipeline = weak.lock();
            // Both stages must match: with one broken, the old pair stays until it is fixed.
            if (pipeline->graphics && (HasFailed(pipeline->graphics->vertex) || HasFailed(pipeline->graphics->pixel)))
                continue;
            if (pipeline->graphics && (IsReloaded(pipeline->graphics->vertex) || IsReloaded(pipeline->graphics->pixel)))
                Build(GraphicsPipelineDesc(*pipeline->graphics), *pipeline);
            else if (pipeline->compute && IsReloaded(pipeline->compute->compute))
                Build(ComputePipelineDesc(*pipeline->compute), *pipeline);
        }
        for (auto& [key, shader] : m_shaders)
            shader.reloaded = false;
    }

    BufferSlice Upload(const void* data, uint64_t size, Usage usage, uint32_t stride) override
    {
        // Constants bind in 256-byte blocks, structured slices at whole elements; Vulkan wants up to 256 for both.
        const uint64_t alignment = usage == Usage::Constant ? k_sliceAlignment
                                 : usage == Usage::ShaderRead ? std::lcm(k_sliceAlignment, uint64_t(stride ? stride : 4))
                                 : 16;
        const uint64_t reserved = (size + alignment - 1) / alignment * alignment;
        Ring& ring = m_rings[{ static_cast<uint32_t>(usage), usage == Usage::ShaderRead ? stride : 0 }];
        uint64_t offset = 0;
        for (;; ++ring.current)
        {
            if (ring.current == ring.pages.size())
            {
                Page page;
                if (!CreatePage(page, usage, stride, (std::max)(reserved, k_uploadPageSize / alignment * alignment)))
                    return {};
                ring.pages.push_back(std::move(page));
            }
            const Page& page = ring.pages[ring.current];
            offset = (page.used + alignment - 1) / alignment * alignment;
            if (offset + reserved <= page.buffer->Desc().size)
                break;
        }
        Page& page = ring.pages[ring.current];
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        // Discarding once per frame gives the page fresh memory while the GPU reads last frame's.
        if (!Check(m_context->Map(page.buffer->buffer.Get(), 0,
                                  page.used == 0 ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped),
                   "mapping an upload page", ""))
            return {};
        std::memcpy(static_cast<uint8_t*>(mapped.pData) + offset, data, static_cast<size_t>(size));
        m_context->Unmap(page.buffer->buffer.Get(), 0);
        page.used = offset + reserved;
        return { page.buffer.get(), offset, size };
    }

    CommandList& Commands() override { return m_commands; }

    void Submit() override
    {
        m_commands.Reset();
        m_context->Flush();
    }

    bool BeginFrame() override
    {
        if (m_window && !m_backBuffer) // a failed resize; a minimized D3D11 window can still be drawn to
            return false;
        for (auto& [key, ring] : m_rings)
        {
            ring.current = 0;
            // One huge upload must not cost its memory forever.
            ring.pages.erase(std::remove_if(ring.pages.begin(), ring.pages.end(),
                                            [](const Page& page) { return page.buffer->Desc().size > k_uploadPageSize; }),
                             ring.pages.end());
            for (Page& page : ring.pages)
            {
                page.used = 0;
                if (page.buffer->srvs.size() > k_maxPageViews)
                    page.buffer->srvs.clear();
            }
        }
        if (m_backBuffer)
            m_backBuffer->states[0] = State::Undefined;
        m_commands.timer.BeginFrame();
        return true;
    }

    void EndFrame(bool vsync) override
    {
        m_commands.timer.EndFrame();
        m_commands.Reset();
        if (!m_swapChain)
        {
            m_context->Flush();
            return;
        }
        m_commands.checker.Expect(TextureView(m_backBuffer.get()), State::Present, "is presented");
        Check(m_swapChain->Present(vsync ? 1 : 0, 0), "presenting", "");
    }

    Texture* BackBuffer() override { return m_backBuffer.get(); }
    Format BackBufferFormat() const override { return Format::RGBA8_UNorm; }

    void Resize(uint32_t width, uint32_t height) override
    {
        if (!m_swapChain || width == 0 || height == 0)
            return;
        m_commands.Reset();
        m_backBuffer.reset(); // the swap chain cannot resize while anyone holds its buffers
        if (Check(m_swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0), "resizing the swap chain", ""))
            WrapBackBuffer();
    }

    void WaitIdle() override
    {
        const D3D11_QUERY_DESC desc = { D3D11_QUERY_EVENT, 0 };
        ComPtr<ID3D11Query> query;
        if (!Check(m_device->CreateQuery(&desc, &query), "event query", ""))
            return;
        m_context->End(query.Get());
        m_context->Flush();
        BOOL done = FALSE;
        while (m_context->GetData(query.Get(), &done, sizeof(done), 0) == S_FALSE)
            std::this_thread::yield();
    }

    int ValidationMessages() override
    {
        if (!m_messages)
            return m_commands.checker.enabled && m_commands.checker.violations ? m_commands.checker.violations : -1;
        for (UINT64 i = 0, count = m_messages->GetNumStoredMessages(); i < count; ++i)
        {
            SIZE_T size = 0;
            m_messages->GetMessage(i, nullptr, &size);
            std::vector<uint8_t> storage(size);
            auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
            if (FAILED(m_messages->GetMessage(i, message, &size)) || message->Severity > D3D11_MESSAGE_SEVERITY_WARNING)
                continue;
            SE_LOG_WARN("D3D11: %s", message->pDescription);
            std::fprintf(stderr, "D3D11: %s\n", message->pDescription);
            ++m_messageCount;
        }
        m_messages->ClearStoredMessages();
        return m_messageCount + m_commands.checker.violations;
    }

    const std::vector<ScopeTiming>& GpuTimings() const override { return m_commands.timer.timings; }
    float GpuFrameMs() const override { return m_commands.timer.frameMs; }
    std::string AdapterName() const override { return m_adapterName; }
    uint64_t ImGuiTexture(const TextureView& view) override
    {
        return reinterpret_cast<uint64_t>(GetSrv(m_device.Get(), view));
    }
    uint64_t AdapterLuid() const override { return m_adapterLuid; }

    bool InitImGui() override { return ImGui_ImplDX11_Init(m_device.Get(), m_context.Get()); }
    void ShutdownImGui() override { ImGui_ImplDX11_Shutdown(); }
    void BeginImGuiFrame() override { ImGui_ImplDX11_NewFrame(); }
    void DrawImGui() override
    {
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        m_commands.InvalidateState();
    }
    void* Native() override { return m_device.Get(); }

private:
    template <class Desc>
    PipelinePtr Create(const Desc& desc)
    {
        auto pipeline = std::make_shared<D3D11Pipeline>();
        if (!Build(desc, *pipeline))
            return nullptr;
        m_pipelines.push_back(pipeline);
        return pipeline;
    }

    // Fills `pipeline` only when everything succeeds, so a failed reload keeps the old objects.
    bool Build(const GraphicsPipelineDesc& desc, D3D11Pipeline& target)
    {
        D3D11Pipeline built;
        D3D11Pipeline* const pipeline = &built;
        ComPtr<ID3DBlob> vs, ps;
        if (!Compile(desc.vertex, "vs_5_0", vs) ||
            !Check(m_device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &pipeline->vs),
                   "vertex shader", desc.name))
            return false;
        if (!desc.pixel.entry.empty() &&
            (!Compile(desc.pixel, "ps_5_0", ps) ||
             !Check(m_device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pipeline->ps),
                    "pixel shader", desc.name)))
            return false;

        std::vector<D3D11_INPUT_ELEMENT_DESC> elements;
        for (const VertexAttribute& a : desc.attributes)
        {
            const bool perInstance = desc.streams[a.stream].perInstance;
            elements.push_back({ a.semantic, a.semanticIndex, ToDxgi(a.format), a.stream, a.offset,
                                 perInstance ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA,
                                 perInstance ? 1u : 0u });
        }
        if (!elements.empty() &&
            !Check(m_device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()),
                                               vs->GetBufferPointer(), vs->GetBufferSize(), &pipeline->layout),
                   "input layout", desc.name))
            return false;
        for (size_t i = 0; i < desc.streams.size() && i < k_maxVertexStreams; ++i)
            pipeline->strides[i] = desc.streams[i].stride;
        pipeline->topology = desc.topology == Topology::LineList ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST
                           : desc.topology == Topology::TriangleStrip ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
                                                                      : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;

        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = desc.raster.wireframe ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
        rd.CullMode = static_cast<D3D11_CULL_MODE>(D3D11_CULL_NONE + static_cast<int>(desc.raster.cull));
        rd.FrontCounterClockwise = desc.raster.frontCounterClockwise;
        rd.DepthBias = desc.raster.depthBias;
        rd.DepthBiasClamp = desc.raster.depthBiasClamp;
        rd.SlopeScaledDepthBias = desc.raster.slopeScaledDepthBias;
        rd.DepthClipEnable = desc.raster.depthClip;
        rd.ScissorEnable = TRUE; // a render pass starts with the scissor at the whole target

        D3D11_DEPTH_STENCIL_DESC dd = {};
        dd.DepthEnable = desc.depth.test || desc.depth.write;
        dd.DepthWriteMask = desc.depth.write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        dd.DepthFunc = desc.depth.test ? ToD3D(desc.depth.compare) : D3D11_COMPARISON_ALWAYS;

        D3D11_BLEND_DESC bd = {};
        bd.IndependentBlendEnable = TRUE;
        for (uint32_t i = 0; i < k_maxColorTargets; ++i)
        {
            const BlendState& b = desc.blend[i];
            bd.RenderTarget[i] = { b.enable, ToD3D(b.srcColor), ToD3D(b.dstColor), ToD3D(b.colorOp),
                                   ToD3D(b.srcAlpha), ToD3D(b.dstAlpha), ToD3D(b.alphaOp), b.writeMask };
        }
        if (!Check(m_device->CreateRasterizerState(&rd, &pipeline->raster), "raster state", desc.name) ||
            !Check(m_device->CreateDepthStencilState(&dd, &pipeline->depth), "depth state", desc.name) ||
            !Check(m_device->CreateBlendState(&bd, &pipeline->blend), "blend state", desc.name))
            return false;
        built.graphics = desc;
        target = std::move(built);
        return true;
    }

    bool Build(const ComputePipelineDesc& desc, D3D11Pipeline& target)
    {
        D3D11Pipeline built;
        ComPtr<ID3DBlob> cs;
        if (!Compile(desc.compute, "cs_5_0", cs) ||
            !Check(m_device->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &built.cs),
                   "compute shader", desc.name))
            return false;
        built.compute = desc;
        target = std::move(built);
        return true;
    }

    // A compiled shader and the files it came from.
    struct CachedShader
    {
        ComPtr<ID3DBlob> blob;
        std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> sources;
        ShaderDesc  desc;
        std::string target;
        bool        reloaded = false; // during a poll: its pipelines need rebuilding
        bool        failed = false;   // the last edit did not compile

        void Watch(const std::vector<std::filesystem::path>& files)
        {
            sources.clear();
            for (const auto& file : files)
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

    static std::string KeyOf(const ShaderDesc& shader)
    {
        std::vector<std::pair<std::string, std::string>> defines = shader.defines;
        std::sort(defines.begin(), defines.end());
        std::string key = shader.path + "@" + shader.entry;
        for (const auto& [name, value] : defines)
            key += "|" + name + "=" + value;
        return key;
    }

    bool HasFailed(const ShaderDesc& shader) const
    {
        const auto cached = m_shaders.find(KeyOf(shader));
        return cached != m_shaders.end() && cached->second.failed;
    }

    bool IsReloaded(const ShaderDesc& shader) const
    {
        const auto cached = m_shaders.find(KeyOf(shader));
        return cached != m_shaders.end() && cached->second.reloaded;
    }

    struct Page
    {
        std::shared_ptr<D3D11Buffer> buffer;
        uint64_t                     used = 0;
    };
    // Grows by whole pages: a page's earlier slices stay valid until the frame ends.
    struct Ring
    {
        std::vector<Page> pages;
        size_t            current = 0;
    };

    static void FillBinding(const BufferDesc& desc, D3D11_BUFFER_DESC& bd)
    {
        const bool views = Has(desc.usage, Usage::ShaderRead) || Has(desc.usage, Usage::Storage);
        if (Has(desc.usage, Usage::ShaderRead)) bd.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
        if (Has(desc.usage, Usage::Storage)) bd.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        if (Has(desc.usage, Usage::Constant)) bd.BindFlags |= D3D11_BIND_CONSTANT_BUFFER;
        if (Has(desc.usage, Usage::Vertex)) bd.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
        if (Has(desc.usage, Usage::Index)) bd.BindFlags |= D3D11_BIND_INDEX_BUFFER;
        if (Has(desc.usage, Usage::Indirect)) bd.MiscFlags |= D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
        if (Has(desc.usage, Usage::CopySource) && bd.Usage == D3D11_USAGE_DYNAMIC)
            bd.BindFlags |= D3D11_BIND_VERTEX_BUFFER; // dynamic buffers need some binding
        if (views && desc.stride)
        {
            bd.MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            bd.StructureByteStride = desc.stride;
        }
        else if (views)
            bd.MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    }

    bool CreatePage(Page& page, Usage usage, uint32_t stride, uint64_t size)
    {
        BufferDesc desc;
        desc.size = size;
        desc.stride = usage == Usage::ShaderRead ? stride : 0;
        desc.usage = usage;
        desc.name = "upload ring";
        page.buffer = std::make_shared<D3D11Buffer>(desc);
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = static_cast<UINT>(size);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        FillBinding(desc, bd);
        return Check(m_device->CreateBuffer(&bd, nullptr, &page.buffer->buffer), "buffer", desc.name);
    }

    static std::vector<ShaderDefine> Defines(const ShaderDesc& shader)
    {
        std::vector<ShaderDefine> defines;
        for (const auto& [name, value] : shader.defines)
            defines.push_back({ name, value });
        return defines;
    }

    bool Compile(const ShaderDesc& shader, const char* target, ComPtr<ID3DBlob>& blob)
    {
        const std::string key = KeyOf(shader);
        auto cached = m_shaders.find(key);
        if (cached != m_shaders.end())
        {
            blob = cached->second.blob;
            return true;
        }
        std::vector<std::filesystem::path> files;
        ComPtr<ID3DBlob> compiled;
        if (!CompileDxbc(shader.path, shader.entry.c_str(), target, Defines(shader), compiled, &files))
            return false;
        CachedShader entry;
        entry.blob = blob = compiled;
        entry.desc = shader;
        entry.target = target;
        entry.Watch(files);
        m_shaders[key] = std::move(entry);
        return true;
    }

    bool CreateSwapChain(SDL_Window* sdlWindow, uint32_t width, uint32_t height)
    {
        m_window = sdlWindow;
        const auto window = static_cast<HWND>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(sdlWindow), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        DXGI_SWAP_CHAIN_DESC1 sd = {};
        sd.Width = width;
        sd.Height = height;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 3; // decouples the CPU from composition
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        HRESULT hr = m_device.As(&dxgiDevice);
        if (SUCCEEDED(hr)) hr = dxgiDevice->GetAdapter(&adapter);
        if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr))
            hr = factory->CreateSwapChainForHwnd(m_device.Get(), window, &sd, nullptr, nullptr, &m_swapChain);
        if (!Check(hr, "creating the swap chain", ""))
            return false;
        factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
        return WrapBackBuffer();
    }

    bool WrapBackBuffer()
    {
        ComPtr<ID3D11Texture2D> buffer;
        if (!Check(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&buffer)), "getting the back buffer", ""))
            return false;
        D3D11_TEXTURE2D_DESC td = {};
        buffer->GetDesc(&td);
        TextureDesc desc;
        desc.width = td.Width;
        desc.height = td.Height;
        desc.format = Format::RGBA8_UNorm;
        desc.usage = Usage::RenderTarget | Usage::CopySource;
        desc.name = "back buffer";
        auto texture = std::make_shared<D3D11Texture>(desc);
        texture->texture = std::move(buffer);
        m_backBuffer = std::move(texture);
        return true;
    }

    ComPtr<ID3D11Device>                         m_device;
    ComPtr<ID3D11DeviceContext>                  m_baseContext;
    ComPtr<ID3D11DeviceContext1>                 m_context;
    ComPtr<IDXGISwapChain1>                      m_swapChain;
    ComPtr<ID3D11InfoQueue>                      m_messages;
    int                                          m_messageCount = 0;
    SDL_Window*                                  m_window = nullptr;
    std::shared_ptr<D3D11Texture>                m_backBuffer;
    std::string                                  m_adapterName;
    uint64_t                                     m_adapterLuid = 0;
    std::map<std::string, CachedShader>          m_shaders;
    std::vector<std::weak_ptr<D3D11Pipeline>>    m_pipelines;
    float                                        m_reloadTimer = 0.0f;
    D3D11CommandList                             m_commands;
    std::map<std::pair<uint32_t, uint32_t>, Ring> m_rings; // by usage and stride
};

} // namespace

std::unique_ptr<Device> CreateD3D11Device(const DeviceDesc& desc)
{
    auto device = std::make_unique<D3D11Device>();
    if (!device->Init(desc))
        return nullptr;
    return device;
}

} // namespace SE::Rhi
