#pragma once
#include <DirectXMath.h>
#include <string>
#include <unordered_map>
#include <vector>
#include "Sector4.h"
#include "Dash/LapClock.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/Texture2D.h"

namespace Sector4 {

// What the gauges show. Values the simulation does not have (temperatures,
// fuel, settings) keep the definition's default text.
struct DashState
{
    int   gear     = 0;    // -1 reverse, 0 neutral
    float speedKmh = 0.0f;
    float rpm      = 0.0f;
    float rpmLimit = 9000.0f;
    int   tractionControlLevel  = 0;
    bool  tractionControlActive = false;
    bool  absActive    = false;
    bool  headlightsOn = false;
    const LapClock* clock = nullptr; // null without a track
};

// The live display of a vehicle ("game"/"dash" of its definition): text and
// bar gauges drawn into one texture that the cockpit's display materials show
// (their emissive texture is k_readoutTexture).
class VehicleDash
{
public:
    static constexpr const char* k_readoutTexture = "dash_readout.dds";

    struct Glyph { float x, y, width, advance; }; // texels
    struct Font
    {
        std::string        texture; // path
        float              width = 1.0f, height = 1.0f, cellHeight = 1.0f; // texels
        std::vector<Glyph> glyphs;  // from ' '
    };
    struct Text
    {
        std::string         value;
        std::string         font;
        std::string         fallback; // shown when the value is not simulated
        DirectX::XMFLOAT2   position = {}; // readout fraction
        DirectX::XMFLOAT2   scale    = { 1.0f, 1.0f };
        int                 align    = 0;  // of `position` along the text: 0 left, 1 centre, 2 right
        int                 alignV   = 0;  // and across it: 0 top, 1 middle, 2 bottom
        DirectX::XMFLOAT4   color    = { 1.0f, 1.0f, 1.0f, 1.0f };
    };
    struct Bar
    {
        std::string         value;
        std::string         texture; // path
        DirectX::XMFLOAT2   position = {}, size = {};
        DirectX::XMFLOAT4   uv = { 0.0f, 0.0f, 1.0f, 1.0f }; // u0, v0, u1, v1
        int                 orientation = 0; // 0 fills right, 1 up, 3 left, 2 picks a frame, others switch
        int                 elements    = 1;
        float               maximum     = 1.0f;
        float               altValue    = 0.0f; // from here on the region moves by altUvOffset; 0 = never
        DirectX::XMFLOAT2   altUvOffset = {};
        DirectX::XMFLOAT4   color = { 1.0f, 1.0f, 1.0f, 1.0f }, altColor = { 1.0f, 1.0f, 1.0f, 1.0f };
    };
    struct Definition
    {
        std::unordered_map<std::string, Font> fonts;
        std::vector<Text> texts;
        std::vector<Bar>  bars;
        // Shift lights: first, all, alternate set; 0 or less for the last two is the engine's limiter.
        float rpmMin = 0.0f, rpmMax = 0.0f, rpmAlt = 0.0f;
        float size = 1024.0f; // readout texels: a font texel is one of them at scale 1
    };
    // Reads a FoxDash file; texture paths come back relative to the project.
    static bool LoadDefinition(const std::string& path, Definition& out, std::string& error);
    // The text a gauge shows; also the pure part of the renderer, for tests.
    static std::string TextFor(const Text& text, const DashState& state);
    // Fraction 0..1 of a bar, or below 0 when it is off.
    static float LevelFor(const Bar& bar, const Definition& definition, const DashState& state);

    bool Init(Rhi::Device& device, AssetManager& assets, Definition definition);
    // Outside render passes; leaves the texture ready to be sampled.
    void Render(Rhi::Device& device, const DashState& state);
    const AssetHandle<Texture2D>& GetTexture() const { return m_readout; }

private:
    struct Vertex
    {
        DirectX::XMFLOAT2 position, uv;
        DirectX::XMFLOAT4 color;
    };
    struct Batch
    {
        const Texture2D* image = nullptr;
        uint32_t first = 0, count = 0;
    };
    void AddQuad(const std::string& texture, DirectX::XMFLOAT2 position, DirectX::XMFLOAT2 size,
                 DirectX::XMFLOAT4 uv, const DirectX::XMFLOAT4& color);
    void AddText(const Text& text, const std::string& value);
    void AddBar(const Bar& bar, float level);

    Definition m_definition;
    std::unordered_map<std::string, AssetHandle<Texture2D>> m_images;
    AssetHandle<Texture2D> m_readout;
    Rhi::PipelinePtr       m_pipeline;
    Rhi::SamplerPtr        m_sampler;
    std::vector<Vertex> m_vertices;
    std::vector<Batch>  m_batches;
};

} // namespace Sector4
