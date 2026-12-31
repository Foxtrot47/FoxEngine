#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "Engine/UI/UiTypes.h"

namespace SE {

struct UiGlyph
{
    uint16_t x = 0, y = 0, w = 0, h = 0; // atlas rectangle; w 0: nothing to draw
    int16_t  left = 0, top = 0;          // bitmap offset from the pen on the baseline (top up)
    float    advance = 0.0f;
};

struct UiFontMetrics
{
    float ascent = 0.0f;
    float descent = 0.0f; // positive, below the baseline
};

struct UiTextStyle
{
    int   font = 0;
    int   pixelSize = 16;
    float letterSpacing = 0.0f; // pixels
    bool  tabular = false;      // digits share one advance, so changing numbers do not jitter
};

struct UiTextLine
{
    uint32_t begin = 0;
    uint32_t end = 0;
    float    width = 0.0f;
};

// TrueType faces and one shared coverage atlas, rasterized with FreeType per
// pixel size on first use. CPU only: UiRenderer uploads the atlas, headless
// sessions just measure. A codepoint a face lacks falls back to the first
// registered face, then to the icon face.
class UiFontLibrary
{
public:
    static constexpr int k_atlasSize = 2048;
    static constexpr const char* k_iconFont = "icons";

    UiFontLibrary();
    ~UiFontLibrary();
    UiFontLibrary(const UiFontLibrary&) = delete;
    UiFontLibrary& operator=(const UiFontLibrary&) = delete;

    // Registers the engine's fonts (HarmonyOS Sans, its Condensed cut and Material Icons
    // in ThirdParty/fonts). "default" is the first face.
    bool LoadDefaults();
    // Registers or replaces a face under a name. False with the reason in error.
    bool Load(const std::string& name, const std::string& path, std::string* error = nullptr);
    int  Find(std::string_view name) const; // -1 when unknown

    // Call once per frame before measuring or painting: empties an atlas that
    // filled up, which invalidates every recorded glyph (Generation changes).
    void BeginFrame();
    uint32_t Generation() const { return m_generation; }

    UiFontMetrics Metrics(int font, int pixelSize);
    // subpixel: horizontal quarter-pixel offset the bitmap is rasterized at, 0..3.
    const UiGlyph& Glyph(int font, int pixelSize, uint32_t codepoint, int subpixel = 0);
    // Advance of a codepoint in the style, letter spacing included.
    float Advance(const UiTextStyle& style, uint32_t codepoint);

    float MeasureLine(const UiTextStyle& style, std::string_view text);
    // Splits text at newlines and, when maxWidth > 0, at spaces so lines fit.
    void BreakLines(const UiTextStyle& style, std::string_view text, float maxWidth,
                    std::vector<UiTextLine>& lines);

    // Atlas coverage, one byte per pixel. TakeDirty returns the area written
    // since the last call.
    const uint8_t* AtlasPixels() const { return m_atlas.data(); }
    bool TakeDirty(int& x, int& y, int& w, int& h);

private:
    struct Face;
    struct Library;

    int ResolveFace(int font, uint32_t codepoint, uint32_t& glyphIndex) const;
    bool SetSize(Face& face, int pixelSize);
    bool Pack(int w, int h, int& x, int& y);
    float DigitAdvance(int font, int pixelSize);

    std::unique_ptr<Library> m_library;
    std::vector<std::unique_ptr<Face>> m_faces;
    std::unordered_map<uint64_t, UiGlyph> m_glyphs;
    std::unordered_map<uint32_t, float> m_digitAdvance;
    std::vector<uint8_t> m_atlas;
    int m_shelfX = 0, m_shelfY = 0, m_shelfH = 0;
    int m_dirtyX0 = 0, m_dirtyY0 = 0, m_dirtyX1 = 0, m_dirtyY1 = 0;
    bool m_full = false;
    uint32_t m_generation = 1;
};

} // namespace SE
