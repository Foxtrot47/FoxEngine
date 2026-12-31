#pragma once
#include <cstdint>
#include <string_view>
#include <vector>
#include "Engine/UI/UiFont.h"
#include "Engine/UI/UiTypes.h"

namespace SE {

enum class UiShape : uint32_t { Rect = 0, Glyph = 1, Image = 2, Line = 3, Arc = 4, Triangle = 5 };

// One primitive, drawn as an instanced quad whose pixels UI.hlsl evaluates as
// a signed distance field. Mirrors the per-instance input layout in UiRenderer.
struct UiInstance
{
    float    rect[4];   // x, y, w, h in pixels
    float    clip[4];   // x0, y0, x1, y1
    float    shape[4];  // rect/image: corner radii tl, tr, br, bl; line: x0, y0, x1, y1;
                        // arc: start, end, radius, thickness; triangle: p0, p1
    float    uv[4];     // glyph (atlas pixels) and image uv rectangle; triangle: p2 in xy
    uint32_t color0;    // fill, tint
    uint32_t color1;    // gradient end
    uint32_t border;
    uint32_t kind;      // UiShape
    float    params[4]; // rect: border width, softness, skew, gradient angle (radians); line: thickness
};
static_assert(sizeof(UiInstance) == 96);

// Consecutive instances sharing an image (0: none). Rectangles, text and
// vector shapes fit any batch, so only a change of image starts a new one.
struct UiBatch
{
    uint32_t image = 0;
    uint32_t count = 0;
};

struct UiRectStyle
{
    UiColor fill = 0;
    UiColor fillEnd = 0;          // gradient end; equal to fill for a flat colour
    float   gradientAngle = 0.0f; // radians: 0 left to right, pi/2 top to bottom
    UiColor border = 0;
    float   borderWidth = 0.0f;
    float   radius[4] = {};       // tl, tr, br, bl
    float   softness = 0.0f;      // blur radius (shadows, glows)
    float   skew = 0.0f;          // horizontal shift per unit of height (slanted panels)
};

class UiDrawList
{
public:
    void Clear();
    void Append(const UiDrawList& other);

    void Rect(const UiRect& rect, const UiRectStyle& style, const UiRect& clip);
    void Image(const UiRect& rect, const UiRect& uv, uint32_t image, UiColor tint, const float radius[4],
               const UiRect& clip);
    void Line(float x0, float y0, float x1, float y1, float thickness, UiColor color, const UiRect& clip);
    // Angles in radians, clockwise from 12 o'clock. thickness >= radius fills the sector.
    void Arc(float cx, float cy, float radius, float thickness, float start, float end, UiColor color,
             const UiRect& clip);
    void Triangle(float x0, float y0, float x1, float y1, float x2, float y2, UiColor color, const UiRect& clip);
    // One line of text with its top-left at (x, y). zoom scales the rasterized
    // glyphs (animated scaling without filling the atlas). Returns the width.
    float Text(UiFontLibrary& fonts, const UiTextStyle& style, std::string_view text, float x, float y,
               UiColor color, const UiRect& clip, float zoom = 1.0f);

    std::vector<UiInstance> instances;
    std::vector<UiBatch>    batches;

private:
    UiInstance& Push(UiShape kind, uint32_t image, const UiRect& rect, const UiRect& clip);
};

} // namespace SE
