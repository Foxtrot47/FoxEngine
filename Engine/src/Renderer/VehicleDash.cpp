#include "Engine/Renderer/VehicleDash.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/RenderStateCache.h"
#include "Engine/Renderer/ShaderLibrary.h"

using namespace DirectX;

namespace SE {

namespace {

constexpr uint32_t k_readoutSize = 1024;
constexpr size_t   k_maxVertices = 6 * 1024;

XMFLOAT2 ReadFloat2(const nlohmann::json& j)
{
    return { j.at(0).get<float>(), j.at(1).get<float>() };
}

XMFLOAT4 ReadColor(const nlohmann::json& j)
{
    XMFLOAT4 color = { j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>(), 1.0f };
    // The gauge files write alpha 0 for "untinted, opaque".
    if (j.size() > 3 && j.at(3).get<float>() > 0.0f)
        color.w = j.at(3).get<float>();
    return color;
}

std::string LapText(float seconds)
{
    if (seconds < 0.0f)
        return "-:--.---";
    const int ms = static_cast<int>(seconds * 1000.0f);
    char text[32];
    std::snprintf(text, sizeof(text), "%d:%02d.%03d", ms / 60000, ms / 1000 % 60, ms % 1000);
    return text;
}

bool StartsWith(const std::string& text, const char* prefix)
{
    return text.compare(0, std::strlen(prefix), prefix) == 0;
}

} // namespace

// ---------------------------------------------------------------- lap clock

void LapClock::Update(float s, float length, float dt)
{
    const float previous = m_previous;
    m_previous = s;
    m_s = s;
    if (m_running)
        m_time += dt;
    if (previous < 0.0f || length <= 0.0f)
        return;
    if (previous > 0.75f * length && s < 0.25f * length)
    {
        if (m_running)
        {
            ++m_laps;
            m_last = m_time;
            if (m_best < 0.0f || m_time < m_best)
            {
                m_best = m_time;
                m_reference = m_current;
            }
        }
        m_running = true;
        m_time = 0.0f;
        m_current.clear();
    }
    else if (previous < 0.25f * length && s > 0.75f * length)
    {
        m_running = false; // back over the line: this lap does not count
        m_current.clear();
    }
    if (m_running)
        while (static_cast<float>(m_current.size()) * k_station <= s)
            m_current.push_back(m_time);
}

bool LapClock::Delta(float& seconds) const
{
    const float at = m_s / k_station;
    const size_t i = static_cast<size_t>((std::max)(at, 0.0f));
    if (!m_running || i + 1 >= m_reference.size())
        return false;
    const float fraction = at - static_cast<float>(i);
    seconds = m_time - (m_reference[i] + (m_reference[i + 1] - m_reference[i]) * fraction);
    return true;
}

// ---------------------------------------------------------------- definition

bool VehicleDash::LoadDefinition(const std::string& path, Definition& out, std::string& error)
{
    std::ifstream file(path);
    const nlohmann::json j = nlohmann::json::parse(file, nullptr, false);
    if (!file || j.is_discarded())
    {
        error = "Cannot read " + path;
        return false;
    }
    const std::filesystem::path directory = std::filesystem::path(path).parent_path();
    const auto resolve = [&directory](const nlohmann::json& relative) {
        return (directory / relative.get<std::string>()).generic_string();
    };
    try
    {
        if (j.value("format", std::string()) != "FoxDash" || j.value("version", 0) != 1)
        {
            error = path + ": not a FoxDash version 1 file";
            return false;
        }
        const XMFLOAT2 rpm = ReadFloat2(j.at("rpm"));
        out.rpmMin = rpm.x;
        out.rpmMax = rpm.y;
        out.rpmAlt = j.value("rpmAlt", 0.0f);
        out.size   = j.value("size", out.size);
        for (const auto& [name, entry] : j.at("fonts").items())
        {
            Font font;
            font.texture    = resolve(entry.at("texture"));
            const XMFLOAT2 size = ReadFloat2(entry.at("size"));
            font.width      = size.x;
            font.height     = size.y;
            font.cellHeight = entry.at("height").get<float>();
            for (const auto& g : entry.at("glyphs"))
                font.glyphs.push_back({ g.at(0).get<float>(), g.at(1).get<float>(),
                                        g.at(2).get<float>(), g.at(3).get<float>() });
            out.fonts.emplace(name, std::move(font));
        }
        for (const auto& entry : j.at("texts"))
        {
            Text text;
            text.value    = entry.at("value").get<std::string>();
            text.font     = entry.at("font").get<std::string>();
            text.fallback = entry.at("default").get<std::string>();
            text.position = ReadFloat2(entry.at("position"));
            text.scale    = ReadFloat2(entry.at("scale"));
            text.align    = entry.at("align").get<int>();
            text.alignV   = entry.at("alignV").get<int>();
            text.color    = ReadColor(entry.at("color"));
            if (out.fonts.count(text.font) == 0)
            {
                error = path + ": gauge \"" + text.value + "\" names the unknown font \"" + text.font + "\"";
                return false;
            }
            out.texts.push_back(std::move(text));
        }
        for (const auto& entry : j.at("bars"))
        {
            Bar bar;
            bar.value       = entry.at("value").get<std::string>();
            bar.texture     = resolve(entry.at("texture"));
            bar.position    = ReadFloat2(entry.at("position"));
            bar.size        = ReadFloat2(entry.at("size"));
            const auto& uv  = entry.at("uv");
            bar.uv          = { uv.at(0).get<float>(), uv.at(1).get<float>(), uv.at(2).get<float>(), uv.at(3).get<float>() };
            bar.orientation = entry.at("orientation").get<int>();
            bar.elements    = (std::max)(entry.at("elements").get<int>(), 1);
            bar.maximum     = (std::max)(entry.at("max").get<float>(), 1e-3f);
            bar.altValue    = entry.at("altValue").get<float>();
            bar.altUvOffset = ReadFloat2(entry.at("altUvOffset"));
            bar.color       = ReadColor(entry.at("color"));
            bar.altColor    = ReadColor(entry.at("altColor"));
            out.bars.push_back(std::move(bar));
        }
    }
    catch (const nlohmann::json::exception& exception)
    {
        error = path + ": " + exception.what();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- gauges

std::string VehicleDash::TextFor(const Text& text, const DashState& state)
{
    const std::string& v = text.value;
    if (v == "gears")
        return state.gear < 0 ? "R" : state.gear == 0 ? "N" : std::to_string(state.gear);
    if (v == "speed")
        return std::to_string(static_cast<int>(std::fabs(state.speedKmh) + 0.5f));
    if (v == "rpm")
        return std::to_string(static_cast<int>(state.rpm + 0.5f));
    if (v == "tcmap")
        return std::to_string(state.tractionControlLevel);

    const LapClock* clock = state.clock;
    float delta = 0.0f;
    const bool hasDelta = clock && clock->Delta(delta);
    if (v == "currentlap")
        return LapText(clock ? clock->Current() : -1.0f);
    if (v == "lastlap")
        return LapText(clock ? clock->Last() : -1.0f);
    if (v == "bestlap")
        return LapText(clock ? clock->Best() : -1.0f);
    if (v == "laptimepredicted")
        return LapText(hasDelta ? clock->Best() + delta : -1.0f);
    if (v == "lapsinstint" || v == "lapscompleted")
        return std::to_string(clock ? clock->Laps() : 0);
    if (StartsWith(v, "delta"))
    {
        // Three gauges in one place, one of them shown.
        if (!hasDelta)
            return v == "deltaneutral" ? "-.---" : "";
        if ((v == "deltapositive" && delta <= 0.0f) || (v == "deltanegative" && delta > 0.0f) || v == "deltaneutral")
            return "";
        char value[16];
        std::snprintf(value, sizeof(value), "%+.3f", delta);
        return value;
    }
    return text.fallback;
}

float VehicleDash::LevelFor(const Bar& bar, const Definition& definition, const DashState& state)
{
    const std::string& v = bar.value;
    const auto on = [](bool lit) { return lit ? 1.0f : -1.0f; };
    if (v == "rpmbar")
    {
        const float full = definition.rpmMax > 0.0f ? definition.rpmMax : state.rpmLimit;
        const float level = (state.rpm - definition.rpmMin) / (std::max)(full - definition.rpmMin, 1.0f);
        return level < 0.0f ? -1.0f : (std::min)(level, 1.0f);
    }
    if (v == "rpmaltbar")
        return on(state.rpm >= (definition.rpmAlt > 0.0f ? definition.rpmAlt : state.rpmLimit));
    if (StartsWith(v, "tc"))
        return on(state.tractionControlActive);
    if (v == "absleftbar" || v == "absrightbar")
        return on(state.absActive);
    if (v == "headlightsicon")
        return on(state.headlightsOn);
    float delta = 0.0f;
    if ((v == "deltapositivebar" || v == "deltanegativebar") && state.clock && state.clock->Delta(delta))
    {
        const float amount = v == "deltapositivebar" ? delta : -delta;
        return amount > 0.0f ? (std::min)(amount / bar.maximum, 1.0f) : -1.0f;
    }
    // Not simulated: a car in its working range, which every car's icons have in the middle
    // of theirs, and the levels of the text gauges' defaults.
    if (StartsWith(v, "tyretemp") || StartsWith(v, "tyrepress") || StartsWith(v, "braketemp"))
        return 0.5f;
    if (v == "fuelbar")
        return 0.52f;
    if (v == "batterybar")
        return 0.82f;
    if (v == "virtualenergybar")
        return 0.73f;
    return -1.0f; // flags, pit limiter, warnings, launch control: off
}

// ---------------------------------------------------------------- rendering

bool VehicleDash::Init(ID3D11Device* device, ShaderLibrary& shaders, RenderStateCache& states, AssetManager& assets,
                       Definition definition)
{
    m_definition = std::move(definition);
    m_shader = shaders.Get(L"Engine/Shaders/Dash.hlsl");
    if (!m_shader)
        return false;

    static constexpr D3D11_INPUT_ELEMENT_DESC k_layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof(Vertex, position), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof(Vertex, uv),       D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, color),    D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    if (FAILED(device->CreateInputLayout(k_layout, static_cast<UINT>(std::size(k_layout)),
                                         m_shader->vsBlob->GetBufferPointer(), m_shader->vsBlob->GetBufferSize(),
                                         &m_layout)))
        return false;

    D3D11_BUFFER_DESC buffer = {};
    buffer.ByteWidth      = static_cast<UINT>(k_maxVertices * sizeof(Vertex));
    buffer.Usage          = D3D11_USAGE_DYNAMIC;
    buffer.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&buffer, nullptr, &m_vertexBuffer)))
        return false;

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sampler.MaxLOD   = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sampler, &m_sampler)))
        return false;

    D3D11_BLEND_DESC blend = {};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable    = TRUE;
    target.SrcBlend       = target.SrcBlendAlpha  = D3D11_BLEND_ONE;
    target.DestBlend      = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp        = target.BlendOpAlpha   = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    m_blend = states.GetBlendState(blend);
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode        = D3D11_FILL_SOLID;
    raster.CullMode        = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    m_raster = states.GetRasterizerState(raster);
    m_depth  = states.GetDepthStencilState(D3D11_DEPTH_STENCIL_DESC{});

    const auto load = [&](const std::string& path) {
        if (m_images.count(path) != 0)
            return;
        const std::wstring wide(path.begin(), path.end());
        AssetHandle<Texture2D> texture = assets.FindTexture(wide);
        TextureSourceData source;
        if (!texture && Texture2D::Decode(wide.c_str(), source))
        {
            texture = std::make_shared<Texture2D>();
            if (texture->Upload(device, source))
                assets.CacheTexture(wide, texture);
            else
                texture.reset();
        }
        if (!texture)
            SE_LOG_WARN("VehicleDash: cannot load %s; its gauges stay off", path.c_str());
        m_images.emplace(path, std::move(texture));
    };
    for (const auto& [name, font] : m_definition.fonts)
        load(font.texture);
    for (const Bar& bar : m_definition.bars)
        load(bar.texture);

    m_readout = std::make_shared<Texture2D>();
    return m_readout->CreateRenderable(device, k_readoutSize, k_readoutSize, m_target);
}

void VehicleDash::AddQuad(const std::string& texture, XMFLOAT2 position, XMFLOAT2 size, XMFLOAT4 uv,
                          const XMFLOAT4& color)
{
    const auto image = m_images.find(texture);
    if (image == m_images.end() || !image->second || m_vertices.size() + 6 > k_maxVertices)
        return;
    ID3D11ShaderResourceView* srv = image->second->GetSRV();
    if (m_batches.empty() || m_batches.back().image != srv)
        m_batches.push_back({ srv, static_cast<uint32_t>(m_vertices.size()), 0 });
    const float x1 = position.x + size.x, y1 = position.y + size.y;
    const Vertex a{ position, { uv.x, uv.y }, color }, b{ { x1, position.y }, { uv.z, uv.y }, color },
                 c{ { position.x, y1 }, { uv.x, uv.w }, color }, d{ { x1, y1 }, { uv.z, uv.w }, color };
    m_vertices.insert(m_vertices.end(), { a, b, c, c, b, d });
    m_batches.back().count += 6;
}

void VehicleDash::AddText(const Text& text, const std::string& value)
{
    const Font& font = m_definition.fonts.at(text.font);
    const auto glyph = [&font](char c) -> const Glyph* {
        const size_t i = static_cast<size_t>(static_cast<unsigned char>(c)) - ' ';
        return static_cast<unsigned char>(c) >= ' ' && i < font.glyphs.size() ? &font.glyphs[i] : nullptr;
    };
    const XMFLOAT2 texel = { text.scale.x / m_definition.size, text.scale.y / m_definition.size };
    float width = 0.0f;
    for (const char c : value)
        if (const Glyph* g = glyph(c))
            width += g->advance * texel.x;
    float x = text.position.x - 0.5f * static_cast<float>(text.align) * width;
    const float y = text.position.y - 0.5f * static_cast<float>(text.alignV) * font.cellHeight * texel.y;
    for (const char c : value)
    {
        const Glyph* g = glyph(c);
        if (!g)
            continue;
        AddQuad(font.texture, { x, y }, { g->width * texel.x, font.cellHeight * texel.y },
                { g->x / font.width, g->y / font.height, (g->x + g->width) / font.width,
                  (g->y + font.cellHeight) / font.height }, text.color);
        x += g->advance * texel.x;
    }
}

void VehicleDash::AddBar(const Bar& bar, float level)
{
    if (level < 0.0f)
        return;
    XMFLOAT4 uv = bar.uv;
    XMFLOAT2 position = bar.position, size = bar.size;
    const bool alternate = bar.altValue > 0.0f && level >= bar.altValue;
    if (alternate)
    {
        uv.x += bar.altUvOffset.x; uv.z += bar.altUvOffset.x;
        uv.y += bar.altUvOffset.y; uv.w += bar.altUvOffset.y;
    }
    const float steps = static_cast<float>(bar.elements);
    if (bar.orientation == 2)
    {
        const float frame = (std::min)(std::floor(level * steps), steps - 1.0f);
        const float width = (uv.z - uv.x) / steps;
        uv.x += frame * width;
        uv.z = uv.x + width;
    }
    else if (bar.orientation == 0 || bar.orientation == 1 || bar.orientation == 3)
    {
        const float lit = (std::min)(std::floor(level * steps + 1.0f), steps) / steps;
        if (bar.orientation == 1)
        {
            position.y += size.y * (1.0f - lit);
            uv.y += (uv.w - uv.y) * (1.0f - lit);
            size.y *= lit;
        }
        else if (bar.orientation == 3)
        {
            position.x += size.x * (1.0f - lit);
            uv.x += (uv.z - uv.x) * (1.0f - lit);
            size.x *= lit;
        }
        else
        {
            uv.z = uv.x + (uv.z - uv.x) * lit;
            size.x *= lit;
        }
    }
    AddQuad(bar.texture, position, size, uv, alternate ? bar.altColor : bar.color);
}

void VehicleDash::Render(ID3D11DeviceContext* ctx, const DashState& state)
{
    m_vertices.clear();
    m_batches.clear();
    for (const Bar& bar : m_definition.bars)
        AddBar(bar, LevelFor(bar, m_definition, state));
    for (const Text& text : m_definition.texts)
        AddText(text, TextFor(text, state));

    const float clear[4] = {};
    ctx->ClearRenderTargetView(m_target.Get(), clear);
    if (!m_vertices.empty())
    {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(ctx->Map(m_vertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            return;
        std::memcpy(mapped.pData, m_vertices.data(), m_vertices.size() * sizeof(Vertex));
        ctx->Unmap(m_vertexBuffer.Get(), 0);

        ID3D11RenderTargetView* savedTarget = nullptr;
        ID3D11DepthStencilView* savedDepth = nullptr;
        D3D11_VIEWPORT savedViewport = {};
        UINT viewports = 1;
        ctx->OMGetRenderTargets(1, &savedTarget, &savedDepth);
        ctx->RSGetViewports(&viewports, &savedViewport);

        // The readout may still be bound as a material's texture from the last frame.
        ID3D11ShaderResourceView* none[16] = {};
        ctx->PSSetShaderResources(0, static_cast<UINT>(std::size(none)), none);
        D3D11_VIEWPORT viewport = {};
        viewport.Width = viewport.Height = static_cast<float>(k_readoutSize);
        viewport.MaxDepth = 1.0f;
        ctx->OMSetRenderTargets(1, m_target.GetAddressOf(), nullptr);
        ctx->RSSetViewports(1, &viewport);
        ctx->OMSetBlendState(m_blend, nullptr, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(m_depth, 0);
        ctx->RSSetState(m_raster);
        const UINT stride = sizeof(Vertex), offset = 0;
        ctx->IASetInputLayout(m_layout.Get());
        ctx->IASetVertexBuffers(0, 1, m_vertexBuffer.GetAddressOf(), &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(m_shader->vs.Get(), nullptr, 0);
        ctx->PSSetShader(m_shader->ps.Get(), nullptr, 0);
        ctx->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
        for (const Batch& batch : m_batches)
        {
            ctx->PSSetShaderResources(0, 1, &batch.image);
            ctx->Draw(batch.count, batch.first);
        }
        ctx->PSSetShaderResources(0, 1, none);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->RSSetState(nullptr);
        ctx->OMSetRenderTargets(1, &savedTarget, savedDepth);
        if (viewports > 0)
            ctx->RSSetViewports(1, &savedViewport);
        if (savedTarget)
            savedTarget->Release();
        if (savedDepth)
            savedDepth->Release();
    }
    ctx->GenerateMips(m_readout->GetSRV());
}

} // namespace SE
