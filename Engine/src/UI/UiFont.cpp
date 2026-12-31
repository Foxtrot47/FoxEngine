#include "Engine/UI/UiFont.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include "Engine/Core/Logger.h"
#include "Engine/Core/ProjectRoot.h"

namespace SE {

uint32_t UiDecodeUtf8(std::string_view text, size_t& i)
{
    const auto byte = [&](size_t at) { return static_cast<uint8_t>(text[at]); };
    const uint8_t lead = byte(i++);
    if (lead < 0x80)
        return lead;
    const int extra = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
    if (extra == 0 || i + extra > text.size())
        return 0xFFFD;
    uint32_t code = lead & (0x3Fu >> extra);
    for (int k = 0; k < extra; ++k)
    {
        if ((byte(i + k) & 0xC0) != 0x80)
            return 0xFFFD;
        code = (code << 6) | (byte(i + k) & 0x3Fu);
    }
    i += extra;
    return code;
}

struct UiFontLibrary::Library
{
    FT_Library ft = nullptr;
    ~Library()
    {
        if (ft)
            FT_Done_FreeType(ft);
    }
};

struct UiFontLibrary::Face
{
    std::string name;
    std::vector<uint8_t> data; // FreeType reads from it for the face's lifetime
    FT_Face ft = nullptr;
    int pixelSize = 0;
    ~Face()
    {
        if (ft)
            FT_Done_Face(ft);
    }
};

namespace {

constexpr int k_glyphPadding = 1; // keeps bilinear samples off the neighbours

uint64_t GlyphKey(int font, int pixelSize, uint32_t codepoint, int subpixel)
{
    return (static_cast<uint64_t>(font) << 48) | (static_cast<uint64_t>(pixelSize) << 28) |
           (static_cast<uint64_t>(subpixel) << 24) | codepoint;
}

} // namespace

UiFontLibrary::UiFontLibrary()
    : m_library(std::make_unique<Library>()), m_atlas(static_cast<size_t>(k_atlasSize) * k_atlasSize, uint8_t(0))
{
    if (FT_Init_FreeType(&m_library->ft) != 0)
        SE_LOG_ERROR("UI: could not initialise FreeType");
}

UiFontLibrary::~UiFontLibrary()
{
    m_faces.clear(); // before the library that owns their allocations
}

bool UiFontLibrary::LoadDefaults()
{
    static constexpr struct { const char* name; const char* file; } k_fonts[] = {
        { "default", "HarmonyOS_Sans_Medium.ttf" },
        { "regular", "HarmonyOS_Sans_Regular.ttf" },
        { "semibold", "HarmonyOS_Sans_Semibold.ttf" },
        { "bold", "HarmonyOS_Sans_Bold.ttf" },
        { "black", "HarmonyOS_Sans_Black.ttf" },
        { "italic", "HarmonyOS_SansItalic_Bold.ttf" },
        { "condensed", "HarmonyOS_Sans_Condensed_Medium.ttf" },
        { "condensed_semibold", "HarmonyOS_Sans_Condensed_SemiBold.ttf" },
        { "condensed_bold", "HarmonyOS_Sans_Condensed_Bold.ttf" },
        { k_iconFont, "MaterialIcons-Regular.ttf" },
    };
    bool ok = true;
    for (const auto& font : k_fonts)
    {
        std::string error;
        if (!Load(font.name, (EnginePath("ThirdParty/fonts") / font.file).string(), &error))
        {
            SE_LOG_ERROR("UI font '%s': %s", font.name, error.c_str());
            ok = false;
        }
    }
    return ok;
}

bool UiFontLibrary::Load(const std::string& name, const std::string& path, std::string* error)
{
    std::ifstream file(path, std::ios::binary);
    auto face = std::make_unique<Face>();
    face->name = name;
    if (file)
        face->data.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    if (face->data.empty())
    {
        if (error)
            *error = "cannot read '" + path + "'";
        return false;
    }
    if (!m_library->ft || FT_New_Memory_Face(m_library->ft, face->data.data(), static_cast<FT_Long>(face->data.size()),
                                             0, &face->ft) != 0)
    {
        if (error)
            *error = "'" + path + "' is not a font FreeType can read";
        return false;
    }
    const int existing = Find(name);
    if (existing < 0)
    {
        m_faces.push_back(std::move(face));
        return true;
    }
    m_faces[static_cast<size_t>(existing)] = std::move(face);
    m_full = true; // drop the replaced face's glyphs next frame
    return true;
}

int UiFontLibrary::Find(std::string_view name) const
{
    for (size_t i = 0; i < m_faces.size(); ++i)
        if (m_faces[i]->name == name)
            return static_cast<int>(i);
    return -1;
}

void UiFontLibrary::BeginFrame()
{
    if (!m_full)
        return;
    m_full = false;
    m_glyphs.clear();
    m_digitAdvance.clear();
    std::fill(m_atlas.begin(), m_atlas.end(), uint8_t(0));
    m_shelfX = m_shelfY = m_shelfH = 0;
    m_dirtyX0 = m_dirtyY0 = 0;
    m_dirtyX1 = m_dirtyY1 = k_atlasSize;
    ++m_generation;
}

bool UiFontLibrary::SetSize(Face& face, int pixelSize)
{
    if (face.pixelSize == pixelSize)
        return true;
    if (FT_Set_Pixel_Sizes(face.ft, 0, static_cast<FT_UInt>(pixelSize)) != 0)
        return false;
    face.pixelSize = pixelSize;
    return true;
}

UiFontMetrics UiFontLibrary::Metrics(int font, int pixelSize)
{
    if (font < 0 || font >= static_cast<int>(m_faces.size()))
        return { static_cast<float>(pixelSize), 0.0f };
    const FT_Face face = m_faces[static_cast<size_t>(font)]->ft;
    const float scale = static_cast<float>(pixelSize) / static_cast<float>((std::max)(face->units_per_EM, FT_UShort(1)));
    return { std::round(face->ascender * scale), std::round(-face->descender * scale) };
}

int UiFontLibrary::ResolveFace(int font, uint32_t codepoint, uint32_t& glyphIndex) const
{
    const auto lookup = [&](int index) {
        if (index < 0 || index >= static_cast<int>(m_faces.size()))
            return false;
        glyphIndex = FT_Get_Char_Index(m_faces[static_cast<size_t>(index)]->ft, codepoint);
        return glyphIndex != 0;
    };
    if (lookup(font))
        return font;
    if (lookup(0))
        return 0;
    const int icons = Find(k_iconFont);
    if (lookup(icons))
        return icons;
    glyphIndex = 0;
    return -1;
}

bool UiFontLibrary::Pack(int w, int h, int& x, int& y)
{
    if (m_shelfX + w > k_atlasSize)
    {
        m_shelfY += m_shelfH;
        m_shelfX = m_shelfH = 0;
    }
    if (w > k_atlasSize || m_shelfY + h > k_atlasSize)
        return false;
    x = m_shelfX;
    y = m_shelfY;
    m_shelfX += w;
    m_shelfH = (std::max)(m_shelfH, h);
    return true;
}

const UiGlyph& UiFontLibrary::Glyph(int font, int pixelSize, uint32_t codepoint, int subpixel)
{
    const uint64_t key = GlyphKey(font, pixelSize, codepoint, subpixel);
    const auto found = m_glyphs.find(key);
    if (found != m_glyphs.end())
        return found->second;

    UiGlyph glyph;
    uint32_t index = 0;
    const int faceIndex = codepoint < 32 ? -1 : ResolveFace(font, codepoint, index);
    if (faceIndex < 0 || !SetSize(*m_faces[static_cast<size_t>(faceIndex)], pixelSize) ||
        FT_Load_Glyph(m_faces[static_cast<size_t>(faceIndex)]->ft, index, FT_LOAD_TARGET_LIGHT) != 0)
        return m_glyphs.emplace(key, glyph).first->second;

    const FT_GlyphSlot slot = m_faces[static_cast<size_t>(faceIndex)]->ft->glyph;
    if (subpixel != 0 && slot->format == FT_GLYPH_FORMAT_OUTLINE)
        FT_Outline_Translate(&slot->outline, subpixel * 16, 0); // 26.6 fixed point
    if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0)
        return m_glyphs.emplace(key, glyph).first->second;
    glyph.advance = static_cast<float>(slot->linearHoriAdvance) / 65536.0f;
    const FT_Bitmap& bitmap = slot->bitmap;
    const int w = static_cast<int>(bitmap.width), h = static_cast<int>(bitmap.rows);
    if (w > 0 && h > 0)
    {
        int x = 0, y = 0;
        if (Pack(w + 2 * k_glyphPadding, h + 2 * k_glyphPadding, x, y))
        {
            x += k_glyphPadding;
            y += k_glyphPadding;
            for (int row = 0; row < h; ++row)
                std::memcpy(&m_atlas[static_cast<size_t>(y + row) * k_atlasSize + x],
                            bitmap.buffer + static_cast<ptrdiff_t>(row) * bitmap.pitch, static_cast<size_t>(w));
            glyph.x = static_cast<uint16_t>(x);
            glyph.y = static_cast<uint16_t>(y);
            glyph.w = static_cast<uint16_t>(w);
            glyph.h = static_cast<uint16_t>(h);
            glyph.left = static_cast<int16_t>(slot->bitmap_left);
            glyph.top = static_cast<int16_t>(slot->bitmap_top);
            if (m_dirtyX1 <= m_dirtyX0)
            {
                m_dirtyX0 = x;
                m_dirtyY0 = y;
                m_dirtyX1 = x + w;
                m_dirtyY1 = y + h;
            }
            else
            {
                m_dirtyX0 = (std::min)(m_dirtyX0, x);
                m_dirtyY0 = (std::min)(m_dirtyY0, y);
                m_dirtyX1 = (std::max)(m_dirtyX1, x + w);
                m_dirtyY1 = (std::max)(m_dirtyY1, y + h);
            }
        }
        else
            m_full = true; // blank this frame; BeginFrame starts a new atlas
    }
    return m_glyphs.emplace(key, glyph).first->second;
}

float UiFontLibrary::DigitAdvance(int font, int pixelSize)
{
    const uint32_t key = (static_cast<uint32_t>(font) << 16) | static_cast<uint32_t>(pixelSize);
    const auto found = m_digitAdvance.find(key);
    if (found != m_digitAdvance.end())
        return found->second;
    float widest = 0.0f;
    for (uint32_t c = '0'; c <= '9'; ++c)
        widest = (std::max)(widest, Glyph(font, pixelSize, c).advance);
    m_digitAdvance.emplace(key, widest);
    return widest;
}

float UiFontLibrary::Advance(const UiTextStyle& style, uint32_t codepoint)
{
    const float advance = style.tabular && codepoint >= '0' && codepoint <= '9'
        ? DigitAdvance(style.font, style.pixelSize)
        : Glyph(style.font, style.pixelSize, codepoint).advance;
    return advance + style.letterSpacing;
}

float UiFontLibrary::MeasureLine(const UiTextStyle& style, std::string_view text)
{
    float width = 0.0f;
    for (size_t i = 0; i < text.size();)
        width += Advance(style, UiDecodeUtf8(text, i));
    return width > 0.0f ? width - style.letterSpacing : 0.0f;
}

void UiFontLibrary::BreakLines(const UiTextStyle& style, std::string_view text, float maxWidth,
                               std::vector<UiTextLine>& lines)
{
    lines.clear();
    size_t begin = 0;       // current line
    size_t lastBreak = 0;   // end of the last word that fits (0: none on this line)
    float width = 0.0f, breakWidth = 0.0f;
    const auto push = [&](size_t end, float lineWidth) {
        lines.push_back({ static_cast<uint32_t>(begin), static_cast<uint32_t>(end),
                          (std::max)(lineWidth - (lineWidth > 0.0f ? style.letterSpacing : 0.0f), 0.0f) });
    };
    for (size_t i = 0; i < text.size();)
    {
        const size_t at = i;
        const uint32_t code = UiDecodeUtf8(text, i);
        if (code == '\n')
        {
            push(at, width);
            begin = i;
            lastBreak = 0;
            width = 0.0f;
            continue;
        }
        if (code == ' ' && at > begin)
        {
            lastBreak = at;
            breakWidth = width;
        }
        const float advance = Advance(style, code);
        // Half a pixel of slack absorbs rounding between measuring and arranging.
        if (maxWidth > 0.0f && code != ' ' && at > begin && width + advance - style.letterSpacing > maxWidth + 0.5f)
        {
            if (lastBreak > begin)
            {
                push(lastBreak, breakWidth);
                i = lastBreak + 1;
            }
            else
            {
                push(at, width); // one word wider than the line
                i = at;
            }
            begin = i;
            lastBreak = 0;
            width = 0.0f;
            continue;
        }
        width += advance;
    }
    push(text.size(), width);
}

bool UiFontLibrary::TakeDirty(int& x, int& y, int& w, int& h)
{
    if (m_dirtyX1 <= m_dirtyX0 || m_dirtyY1 <= m_dirtyY0)
        return false;
    x = m_dirtyX0;
    y = m_dirtyY0;
    w = m_dirtyX1 - m_dirtyX0;
    h = m_dirtyY1 - m_dirtyY0;
    m_dirtyX0 = m_dirtyY0 = m_dirtyX1 = m_dirtyY1 = 0;
    return true;
}

} // namespace SE
