#include "Engine/UI/UiDrawList.h"

#include <cmath>

namespace SE {

void UiDrawList::Clear()
{
    instances.clear();
    batches.clear();
}

void UiDrawList::Append(const UiDrawList& other)
{
    instances.insert(instances.end(), other.instances.begin(), other.instances.end());
    for (const UiBatch& batch : other.batches)
    {
        if (!batches.empty() && (batches.back().image == batch.image || batches.back().image == 0 || batch.image == 0))
        {
            batches.back().count += batch.count;
            if (batches.back().image == 0)
                batches.back().image = batch.image;
        }
        else
            batches.push_back(batch);
    }
}

UiInstance& UiDrawList::Push(UiShape kind, uint32_t image, const UiRect& rect, const UiRect& clip)
{
    if (batches.empty() || (image != 0 && batches.back().image != 0 && batches.back().image != image))
        batches.push_back({ image, 0 });
    UiBatch& batch = batches.back();
    if (image != 0)
        batch.image = image;
    ++batch.count;

    UiInstance& instance = instances.emplace_back();
    instance = {};
    instance.rect[0] = rect.x;
    instance.rect[1] = rect.y;
    instance.rect[2] = rect.w;
    instance.rect[3] = rect.h;
    instance.clip[0] = clip.x;
    instance.clip[1] = clip.y;
    instance.clip[2] = clip.x + clip.w;
    instance.clip[3] = clip.y + clip.h;
    instance.kind = static_cast<uint32_t>(kind);
    return instance;
}

void UiDrawList::Rect(const UiRect& rect, const UiRectStyle& style, const UiRect& clip)
{
    const bool border = style.borderWidth > 0.0f && UiAlpha(style.border) != 0;
    if (rect.Empty() || (UiAlpha(style.fill) == 0 && UiAlpha(style.fillEnd) == 0 && !border))
        return;
    const float reach = style.softness + std::fabs(style.skew) * rect.h * 0.5f + 1.0f;
    if (clip.Intersect({ rect.x - reach, rect.y - reach, rect.w + 2 * reach, rect.h + 2 * reach }).Empty())
        return;
    UiInstance& instance = Push(UiShape::Rect, 0, rect, clip);
    const float limit = (std::min)(rect.w, rect.h) * 0.5f;
    for (int i = 0; i < 4; ++i)
        instance.shape[i] = (std::min)(style.radius[i], limit);
    instance.color0 = style.fill;
    instance.color1 = style.fillEnd;
    instance.border = style.border;
    instance.params[0] = border ? style.borderWidth : 0.0f;
    instance.params[1] = style.softness;
    instance.params[2] = style.skew;
    instance.params[3] = style.gradientAngle;
}

void UiDrawList::Image(const UiRect& rect, const UiRect& uv, uint32_t image, UiColor tint, const float radius[4],
                       const UiRect& clip)
{
    if (image == 0 || UiAlpha(tint) == 0 || clip.Intersect(rect).Empty())
        return;
    UiInstance& instance = Push(UiShape::Image, image, rect, clip);
    const float limit = (std::min)(rect.w, rect.h) * 0.5f;
    for (int i = 0; i < 4; ++i)
        instance.shape[i] = (std::min)(radius[i], limit);
    instance.uv[0] = uv.x;
    instance.uv[1] = uv.y;
    instance.uv[2] = uv.w;
    instance.uv[3] = uv.h;
    instance.color0 = tint;
}

void UiDrawList::Line(float x0, float y0, float x1, float y1, float thickness, UiColor color, const UiRect& clip)
{
    if (UiAlpha(color) == 0 || thickness <= 0.0f)
        return;
    const float reach = thickness * 0.5f;
    const UiRect bounds = { (std::min)(x0, x1) - reach, (std::min)(y0, y1) - reach,
                            std::fabs(x1 - x0) + thickness, std::fabs(y1 - y0) + thickness };
    if (clip.Intersect(bounds).Empty())
        return;
    UiInstance& instance = Push(UiShape::Line, 0, bounds, clip);
    instance.shape[0] = x0;
    instance.shape[1] = y0;
    instance.shape[2] = x1;
    instance.shape[3] = y1;
    instance.color0 = color;
    instance.params[0] = thickness;
}

void UiDrawList::Arc(float cx, float cy, float radius, float thickness, float start, float end, UiColor color,
                     const UiRect& clip)
{
    if (UiAlpha(color) == 0 || radius <= 0.0f || end <= start)
        return;
    const UiRect bounds = { cx - radius, cy - radius, 2.0f * radius, 2.0f * radius };
    if (clip.Intersect(bounds).Empty())
        return;
    UiInstance& instance = Push(UiShape::Arc, 0, bounds, clip);
    instance.shape[0] = start;
    instance.shape[1] = end;
    instance.shape[2] = radius;
    instance.shape[3] = (std::min)(thickness, radius);
    instance.color0 = color;
}

void UiDrawList::Triangle(float x0, float y0, float x1, float y1, float x2, float y2, UiColor color,
                          const UiRect& clip)
{
    if (UiAlpha(color) == 0)
        return;
    const float left = (std::min)({ x0, x1, x2 }), top = (std::min)({ y0, y1, y2 });
    const UiRect bounds = { left, top, (std::max)({ x0, x1, x2 }) - left, (std::max)({ y0, y1, y2 }) - top };
    if (clip.Intersect(bounds).Empty())
        return;
    UiInstance& instance = Push(UiShape::Triangle, 0, bounds, clip);
    instance.shape[0] = x0;
    instance.shape[1] = y0;
    instance.shape[2] = x1;
    instance.shape[3] = y1;
    instance.uv[0] = x2;
    instance.uv[1] = y2;
    instance.color0 = color;
}

float UiDrawList::Text(UiFontLibrary& fonts, const UiTextStyle& style, std::string_view text, float x, float y,
                       UiColor color, const UiRect& clip, float zoom)
{
    if (UiAlpha(color) == 0)
        return 0.0f;
    // Small text is rasterized at quarter-pixel positions, which keeps its spacing
    // even; larger glyphs snap to whole pixels.
    constexpr int k_subpixelSize = 34;
    const bool subpixels = zoom == 1.0f && style.pixelSize <= k_subpixelSize;
    const float baseline = y + fonts.Metrics(style.font, style.pixelSize).ascent * zoom;
    float pen = x;
    for (size_t i = 0; i < text.size();)
    {
        const uint32_t code = UiDecodeUtf8(text, i);
        const float advance = fonts.Advance(style, code);
        // Tabular digits sit centred in their shared cell.
        const float inset = style.tabular && code >= '0' && code <= '9'
            ? (advance - style.letterSpacing - fonts.Glyph(style.font, style.pixelSize, code).advance) * 0.5f : 0.0f;
        float origin = pen + inset * zoom;
        int subpixel = 0;
        if (subpixels)
        {
            const float quarters = std::floor(origin * 4.0f + 0.5f);
            origin = std::floor(quarters * 0.25f);
            subpixel = static_cast<int>(quarters - origin * 4.0f);
        }
        const UiGlyph glyph = fonts.Glyph(style.font, style.pixelSize, code, subpixel);
        if (glyph.w != 0)
        {
            UiRect rect = { origin + glyph.left * zoom, baseline - glyph.top * zoom, glyph.w * zoom, glyph.h * zoom };
            if (zoom == 1.0f)
            {
                rect.x = std::round(rect.x);
                rect.y = std::round(rect.y);
            }
            if (!clip.Intersect(rect).Empty())
            {
                UiInstance& instance = Push(UiShape::Glyph, 0, rect, clip);
                instance.uv[0] = glyph.x;
                instance.uv[1] = glyph.y;
                instance.uv[2] = glyph.w;
                instance.uv[3] = glyph.h;
                instance.color0 = color;
            }
        }
        pen += advance * zoom;
    }
    return pen - x;
}

} // namespace SE
