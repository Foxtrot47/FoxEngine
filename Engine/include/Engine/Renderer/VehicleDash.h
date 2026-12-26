#pragma once
#include <d3d11.h>
#include <DirectXMath.h>
#include <string>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>
#include "Engine/Assets/AssetManager.h"
#include "Engine/Renderer/Texture2D.h"

namespace SE {

class RenderStateCache;
class ShaderLibrary;
struct ShaderPermutation;

// Lap times of one car on the level's AI track, from its distance along the lap.
class LapClock
{
public:
    // `s` is the distance from the start line, `length` the lap's; dt in seconds of game time.
    void Update(float s, float length, float dt);

    int   Laps() const { return m_laps; }
    float Current() const { return m_running ? m_time : -1.0f; } // s, < 0: no timed lap yet
    float Last() const { return m_last; }
    float Best() const { return m_best; }
    // Seconds behind (> 0) or ahead of the best lap at this point; false without a best lap.
    bool  Delta(float& seconds) const;

private:
    static constexpr float k_station = 10.0f; // m between the times kept for the delta

    float              m_previous = -1.0f;
    float              m_s        = 0.0f;
    float              m_time     = 0.0f;
    float              m_last     = -1.0f;
    float              m_best     = -1.0f;
    int                m_laps     = 0;
    bool               m_running  = false;
    std::vector<float> m_current;   // time at each station of this lap
    std::vector<float> m_reference; // and of the best one
};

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

// The live display of a vehicle ("visual"/"dash" of its definition): text and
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

    bool Init(ID3D11Device* device, ShaderLibrary& shaders, RenderStateCache& states, AssetManager& assets,
              Definition definition);
    void Render(ID3D11DeviceContext* ctx, const DashState& state);
    const AssetHandle<Texture2D>& GetTexture() const { return m_readout; }

private:
    struct Vertex
    {
        DirectX::XMFLOAT2 position, uv;
        DirectX::XMFLOAT4 color;
    };
    struct Batch
    {
        ID3D11ShaderResourceView* image = nullptr;
        uint32_t first = 0, count = 0;
    };
    void AddQuad(const std::string& texture, DirectX::XMFLOAT2 position, DirectX::XMFLOAT2 size,
                 DirectX::XMFLOAT4 uv, const DirectX::XMFLOAT4& color);
    void AddText(const Text& text, const std::string& value);
    void AddBar(const Bar& bar, float level);

    Definition m_definition;
    std::unordered_map<std::string, AssetHandle<Texture2D>> m_images;
    AssetHandle<Texture2D>                          m_readout;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView>  m_target;
    Microsoft::WRL::ComPtr<ID3D11Buffer>            m_vertexBuffer;
    Microsoft::WRL::ComPtr<ID3D11InputLayout>       m_layout;
    Microsoft::WRL::ComPtr<ID3D11SamplerState>      m_sampler;
    const ShaderPermutation*                        m_shader = nullptr;
    ID3D11BlendState*                               m_blend  = nullptr; // owned by the state cache
    ID3D11RasterizerState*                          m_raster = nullptr;
    ID3D11DepthStencilState*                        m_depth  = nullptr;
    std::vector<Vertex> m_vertices;
    std::vector<Batch>  m_batches;
};

} // namespace SE
