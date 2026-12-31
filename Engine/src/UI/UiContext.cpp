#include "Engine/UI/UiContext.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace SE {

namespace {

constexpr float k_infinity = std::numeric_limits<float>::infinity();
constexpr float k_degToRad = 3.14159265f / 180.0f;
constexpr float k_navDelay = 0.38f;       // s before a held direction repeats
constexpr float k_navInterval = 0.09f;
constexpr float k_wheelStep = 72.0f;      // points per wheel notch
constexpr float k_scrollRate = 18.0f;     // 1/s: how fast scrolling settles
constexpr float k_scrollbarWidth = 5.0f;  // points
constexpr float k_scrollbarGrab = 14.0f;  // points from the edge that grab it
constexpr float k_scrollbarThumb = 24.0f; // points: shortest thumb, in a bar that has room for it
constexpr float k_caretPeriod = 1.0f;     // s per blink
constexpr int   k_minPixelSize = 6;

constexpr uint32_t k_slotBits = 20;
constexpr uint32_t k_slotMask = (1u << k_slotBits) - 1;

// Measure flags: how lengths relate to the available size.
constexpr uint8_t k_percentAutoW = 1; // the parent's width depends on its content
constexpr uint8_t k_percentAutoH = 2;
constexpr uint8_t k_exactW = 4;       // the parent decided the width
constexpr uint8_t k_exactH = 8;

float Resolve(const UiLength& length, float available, bool percentAuto)
{
    switch (length.unit)
    {
    case UiLength::Unit::Points: return length.value;
    case UiLength::Unit::Percent:
        return percentAuto || !std::isfinite(available) ? -1.0f : available * length.value * 0.01f;
    default: return -1.0f;
    }
}

float ClampLength(float value, const UiLength& lo, const UiLength& hi, float available)
{
    const float top = Resolve(hi, available, false), bottom = Resolve(lo, available, false);
    if (top >= 0.0f) value = (std::min)(value, top);
    if (bottom >= 0.0f) value = (std::max)(value, bottom);
    return (std::max)(value, 0.0f);
}

// Thumb of a scrollbar `height` pixels long; scale: pixels per point.
float ThumbLength(float height, float viewLength, float contentLength, float scale)
{
    return (std::min)((std::max)(height * viewLength / (std::max)(contentLength, 1.0f), k_scrollbarThumb * scale), height);
}

size_t PreviousChar(const std::string& text, size_t at)
{
    while (at > 0 && (static_cast<uint8_t>(text[--at]) & 0xC0) == 0x80) {}
    return at;
}

size_t NextChar(const std::string& text, size_t at)
{
    if (at < text.size())
        while (++at < text.size() && (static_cast<uint8_t>(text[at]) & 0xC0) == 0x80) {}
    return at;
}

} // namespace

struct UiContext::Node
{
    UiNodeId   id = 0;
    UiNodeKind kind = UiNodeKind::Box;
    Node*      parent = nullptr;
    Node*      root = nullptr; // null while detached
    std::vector<Node*> children;

    std::vector<std::string> classes;
    UiRuleSet rules;
    uint8_t   states = 0;
    uint32_t  interaction = 0;
    bool      visible = true;
    bool      styled = false;
    bool      styleDirty = true;
    bool      childStyleDirty = false;
    bool      queued = false;       // in m_animating

    UiComputedStyle style;          // where transitions head
    UiPaintStyle    shown;          // what is painted
    UiPaintStyle    from;
    float           transitionTime = -1.0f; // -1: settled

    std::string text;
    size_t      caret = 0;
    uint32_t    image = 0;
    UiSize      imageSize;

    UiRect rect;                    // points, before scrolling
    UiRect painted;                 // pixels
    UiRect paintedClip;
    float  scroll = 0.0f, scrollTarget = 0.0f, contentHeight = 0.0f;

    struct Measured
    {
        float availW = 0.0f, availH = 0.0f;
        uint8_t flags = 0;
        uint32_t pass = 0;
        UiSize size;
    };
    Measured measured[3];
    uint8_t  measuredNext = 0;
    struct TextMeasured
    {
        float maxWidth = 0.0f;
        bool  valid = false;
        UiSize size;
    };
    TextMeasured textMeasured[2];

    std::vector<UiCanvasCommand> commands;
    std::vector<float>           points;

    struct Root
    {
        int        layer = 0;
        uint32_t   order = 0;
        bool       modal = false;
        bool       layoutDirty = true;
        bool       paintDirty = true;
        UiNodeId   lastFocus = 0;
        UiDrawList recorded;
    };
    std::unique_ptr<Root> top; // roots only

    bool Has(UiState state) const { return (states & (1u << static_cast<uint32_t>(state))) != 0; }
    void ForgetText() { textMeasured[0].valid = textMeasured[1].valid = false; }
};

struct UiContext::FlexItem
{
    Node* node;
    float main, cross;
    float mainMargin, crossMargin; // both sides
    float mainStart, crossStart;   // leading margin
};

// view pixel = point * s + t
struct UiContext::Transform
{
    float s, tx, ty;
};

UiContext::UiContext(UiFontLibrary& fonts, UiImageSource* images) : m_fonts(fonts), m_images(images)
{
    m_fontGeneration = fonts.Generation();
}

UiContext::~UiContext() = default;

// --- Tree -----------------------------------------------------------------------------

UiContext::Node* UiContext::Find(UiNodeId id) const
{
    const uint32_t slot = id & k_slotMask;
    if (id == 0 || slot >= m_slots.size())
        return nullptr;
    Node* node = m_slots[slot].get();
    return node && node->id == id ? node : nullptr;
}

UiNodeId UiContext::Create(UiNodeKind kind)
{
    uint32_t slot;
    if (!m_free.empty())
    {
        slot = m_free.back();
        m_free.pop_back();
    }
    else
    {
        slot = static_cast<uint32_t>(m_slots.size());
        if (slot > k_slotMask)
            return 0;
        m_slots.emplace_back();
        m_generations.push_back(0);
    }
    // Generation 0 is skipped so an id is never 0.
    m_generations[slot] = m_generations[slot] % ((1u << (32 - k_slotBits)) - 1) + 1;
    auto node = std::make_unique<Node>();
    node->id = (m_generations[slot] << k_slotBits) | slot;
    node->kind = kind;
    const UiNodeId id = node->id;
    m_slots[slot] = std::move(node);
    ++m_nodeCount;
    return id;
}

void UiContext::SetRoot(Node& node, Node* root)
{
    node.root = root;
    for (Node* child : node.children)
        SetRoot(*child, root);
}

bool UiContext::AddChild(UiNodeId parentId, UiNodeId childId, int index)
{
    Node* parent = Find(parentId);
    Node* child = Find(childId);
    if (!parent || !child || child->parent || child->top)
        return false;
    for (const Node* up = parent; up; up = up->parent)
        if (up == child)
            return false;
    child->parent = parent;
    if (index < 0 || index >= static_cast<int>(parent->children.size()))
        parent->children.push_back(child);
    else
        parent->children.insert(parent->children.begin() + index, child);
    SetRoot(*child, parent->root);
    child->childStyleDirty = true;
    MarkStyle(*child);
    MarkLayout(*parent);
    return true;
}

bool UiContext::AddRoot(UiNodeId id, int layer, bool modal)
{
    Node* node = Find(id);
    if (!node || node->parent || node->top)
        return false;
    node->top = std::make_unique<Node::Root>();
    node->top->layer = layer;
    node->top->order = ++m_rootOrder;
    node->top->modal = modal;
    SetRoot(*node, node);
    const auto above = std::find_if(m_roots.begin(), m_roots.end(),
                                    [&](const Node* other) { return other->top->layer > layer; });
    m_roots.insert(above, node);
    return true;
}

void UiContext::Destroy(Node& node)
{
    for (Node* child : node.children)
        Destroy(*child);
    for (UiNodeId* used : { &m_hover, &m_pressed, &m_scrollDrag })
        if (*used == node.id)
            *used = 0;
    const uint32_t slot = node.id & k_slotMask;
    m_free.push_back(slot);
    --m_nodeCount;
    m_slots[slot].reset(); // node is gone
}

void UiContext::Remove(UiNodeId id)
{
    Node* node = Find(id);
    if (!node)
        return;
    if (node->parent)
    {
        auto& siblings = node->parent->children;
        siblings.erase(std::remove(siblings.begin(), siblings.end(), node), siblings.end());
        MarkLayout(*node->parent);
    }
    if (node->top)
        m_roots.erase(std::remove(m_roots.begin(), m_roots.end(), node), m_roots.end());
    Destroy(*node);
}

void UiContext::MoveChild(UiNodeId id, int index)
{
    Node* node = Find(id);
    if (!node || !node->parent)
        return;
    auto& siblings = node->parent->children;
    const auto at = std::find(siblings.begin(), siblings.end(), node);
    const int current = static_cast<int>(at - siblings.begin());
    const int target = std::clamp(index, 0, static_cast<int>(siblings.size()) - 1);
    if (current == target)
        return;
    siblings.erase(at);
    siblings.insert(siblings.begin() + target, node);
    MarkLayout(*node->parent);
}

void UiContext::MarkPaint(Node& node)
{
    if (node.root)
        node.root->top->paintDirty = true;
}

void UiContext::MarkLayout(Node& node)
{
    if (node.root)
        node.root->top->layoutDirty = node.root->top->paintDirty = true;
}

void UiContext::MarkStyle(Node& node)
{
    node.styleDirty = true;
    for (Node* up = node.parent; up && !up->childStyleDirty; up = up->parent)
        up->childStyleDirty = true;
}

void UiContext::SetText(UiNodeId id, std::string_view text)
{
    Node* node = Find(id);
    if (!node || node->text == text)
        return;
    const bool fixed = node->style.layout.width.unit == UiLength::Unit::Points &&
                       node->style.layout.height.unit == UiLength::Unit::Points;
    const bool compare = node->styled && !fixed && !node->style.layout.textWrap && !node->styleDirty;
    const UiSize before = compare ? MeasureText(*node, 0.0f) : UiSize{};
    node->text.assign(text);
    // A field being typed in keeps its caret when its owner corrects the text.
    node->caret = node->kind != UiNodeKind::Input ? 0
                : node->id == m_focus ? (std::min)(node->caret, node->text.size()) : node->text.size();
    node->ForgetText();
    if (node->styled && fixed)
        return MarkPaint(*node);
    if (compare)
    {
        // Same footprint (a ticking clock with tabular digits): nothing moves.
        const UiSize after = MeasureText(*node, 0.0f);
        if (after.w == before.w && after.h == before.h)
            return MarkPaint(*node);
    }
    MarkLayout(*node);
}

const std::string& UiContext::GetText(UiNodeId id) const
{
    static const std::string k_empty;
    const Node* node = Find(id);
    return node ? node->text : k_empty;
}

void UiContext::SetVisible(UiNodeId id, bool visible)
{
    Node* node = Find(id);
    if (!node || node->visible == visible)
        return;
    node->visible = visible;
    MarkLayout(*node);
}

bool UiContext::Shown(const Node& node) const
{
    if (!node.root)
        return false;
    for (const Node* up = &node; up; up = up->parent)
        if (!up->visible)
            return false;
    return true;
}

bool UiContext::Enabled(const Node& node)
{
    for (const Node* up = &node; up; up = up->parent)
        if (up->Has(UiState::Disabled))
            return false;
    return true;
}

bool UiContext::IsVisible(UiNodeId id) const
{
    const Node* node = Find(id);
    return node && Shown(*node);
}

void UiContext::SetClasses(UiNodeId id, std::vector<std::string> classes)
{
    Node* node = Find(id);
    if (!node || node->classes == classes)
        return;
    node->classes = std::move(classes);
    MarkStyle(*node);
}

bool UiContext::SetStyle(UiNodeId id, UiState state, std::string_view property, const UiRawValue& value,
                         std::string& error)
{
    Node* node = Find(id);
    if (!node)
    {
        error = "the element was removed";
        return false;
    }
    if (!node->rules.Set(state, property, value, error))
        return false;
    MarkStyle(*node);
    return true;
}

void UiContext::UnsetStyle(UiNodeId id, UiState state, std::string_view property)
{
    if (Node* node = Find(id))
    {
        node->rules.Unset(state, property);
        MarkStyle(*node);
    }
}

bool UiContext::SetStateBit(Node& node, UiState state, bool on)
{
    const uint8_t bit = static_cast<uint8_t>(1u << static_cast<uint32_t>(state));
    if (((node.states & bit) != 0) == on)
        return false;
    node.states ^= bit;
    MarkStyle(node);
    return true;
}

void UiContext::SetState(UiNodeId id, UiState state, bool on)
{
    if (Node* node = Find(id))
        SetStateBit(*node, state, on);
}

void UiContext::SetInteraction(UiNodeId id, uint32_t flags)
{
    if (Node* node = Find(id))
        node->interaction = flags;
}

void UiContext::SetFocus(UiNodeId id)
{
    const size_t first = m_events.size();
    MoveFocus(Find(id), m_focusVisible);
    m_queuedEvents.insert(m_queuedEvents.end(), m_events.begin() + static_cast<ptrdiff_t>(first), m_events.end());
    m_events.resize(first);
}

void UiContext::DefineClass(const std::string& name, UiRuleSet rules)
{
    m_classes[name] = std::move(rules);
    m_restyleAll = true;
}

void UiContext::SetToken(const std::string& name, const UiRawValue& value)
{
    UiRawValue resolved = value;
    // A token naming another token takes its present value.
    if (value.type == UiRawValue::Type::String && value.string.size() > 1 && value.string[0] == '$')
    {
        UiColor color;
        const auto plain = m_tokens.find(value.string.substr(1));
        if (plain != m_tokens.end())
            resolved = plain->second;
        else if (UiParseColor(value, m_tokens, color))
            resolved = UiRawValue::Color(color);
    }
    m_tokens[name] = std::move(resolved);
    m_restyleAll = true;
}

UiContext::Canvas UiContext::GetCanvas(UiNodeId id)
{
    Node* node = Find(id);
    if (!node || node->kind != UiNodeKind::Canvas)
        return {};
    return { &node->commands, &node->points };
}

void UiContext::ClearCanvas(UiNodeId id)
{
    Node* node = Find(id);
    if (!node)
        return;
    node->commands.clear();
    node->points.clear();
    MarkPaint(*node);
}

// --- Styles ---------------------------------------------------------------------------

void UiContext::ComputeStyle(Node& node, const UiInheritedStyle& inherited)
{
    UiComputedStyle style;
    style.text = inherited;
    const UiStyleContext context{ m_tokens, &m_fonts };
    for (size_t state = 0; state < static_cast<size_t>(UiState::Count); ++state)
    {
        if (state != 0 && !node.Has(static_cast<UiState>(state)))
            continue;
        for (const std::string& name : node.classes)
        {
            const auto found = m_classes.find(name);
            if (found != m_classes.end())
                UiApplyRules(found->second.states[state], context, style);
        }
        UiApplyRules(node.rules.states[state], context, style);
    }
    style.paint.color = style.text.color;
    if (!style.decor.gradient)
        style.paint.backgroundEnd = style.paint.background;

    const bool first = !node.styled;
    if (first || !(style.text.SameLayout(node.style.text) && style.layout == node.style.layout))
    {
        node.ForgetText();
        MarkLayout(node);
    }
    if (first || style.decor.image != node.style.decor.image)
    {
        node.image = 0;
        node.imageSize = {};
        if (m_images && !style.decor.image.empty())
            node.image = m_images->AcquireImage(style.decor.image, node.imageSize);
        MarkLayout(node);
    }
    if (!first && !(style.paint == node.style.paint) && style.text.transition > 0.0f && Shown(node))
    {
        node.from = node.shown;
        node.transitionTime = 0.0f;
        if (!node.queued)
        {
            node.queued = true;
            m_animating.push_back(node.id);
        }
    }
    else if (first || !(style.paint == node.style.paint))
    {
        node.shown = style.paint;
        node.transitionTime = -1.0f;
    }
    if (first || !(style.text == node.style.text && style.decor == node.style.decor && style.paint == node.style.paint))
        MarkPaint(node);
    node.style = std::move(style);
    node.styled = true;
}

void UiContext::ResolveStyles(Node& node, const UiInheritedStyle& inherited, bool force)
{
    bool forceChildren = m_restyleAll;
    if (force || node.styleDirty)
    {
        const UiInheritedStyle before = node.style.text;
        const bool first = !node.styled;
        ComputeStyle(node, inherited);
        forceChildren = forceChildren || first || !(before == node.style.text);
    }
    if (forceChildren || node.childStyleDirty)
        for (Node* child : node.children)
            ResolveStyles(*child, node.style.text, forceChildren);
    node.styleDirty = node.childStyleDirty = false;
}

// --- Measuring ------------------------------------------------------------------------

UiTextStyle UiContext::TextStyle(const Node& node) const
{
    const UiInheritedStyle& text = node.style.text;
    UiTextStyle style;
    style.font = text.font;
    style.pixelSize = (std::max)(static_cast<int>(std::lround(text.fontSize * m_scale)), k_minPixelSize);
    style.letterSpacing = text.letterSpacing * m_scale;
    style.tabular = text.tabular;
    return style;
}

float UiContext::LineHeight(const Node& node) const // pixels
{
    const UiTextStyle style = TextStyle(node);
    const UiFontMetrics metrics = m_fonts.Metrics(style.font, style.pixelSize);
    const float factor = node.style.text.lineHeight > 0.0f ? node.style.text.lineHeight : 1.0f;
    return std::round((metrics.ascent + metrics.descent) * factor);
}

UiSize UiContext::MeasureText(Node& node, float maxWidth)
{
    if (!node.style.layout.textWrap || !std::isfinite(maxWidth))
        maxWidth = 0.0f;
    for (const Node::TextMeasured& known : node.textMeasured)
        if (known.valid && known.maxWidth == maxWidth)
            return known.size;

    static thread_local std::vector<UiTextLine> lines;
    m_fonts.BreakLines(TextStyle(node), node.text, maxWidth * m_scale, lines);
    float width = 0.0f;
    for (const UiTextLine& line : lines)
        width = (std::max)(width, line.width);
    const UiSize size = { std::ceil(width) / m_scale, LineHeight(node) * static_cast<float>(lines.size()) / m_scale };
    node.textMeasured[1] = node.textMeasured[0];
    node.textMeasured[0] = { maxWidth, true, size };
    return size;
}

UiSize UiContext::Measure(Node& node, float availW, float availH, uint8_t flags)
{
    // Margins may exceed the space there is; negative lengths mean "auto" below.
    availW = (std::max)(availW, 0.0f);
    availH = (std::max)(availH, 0.0f);
    for (const Node::Measured& known : node.measured)
        if (known.pass == m_layoutPass && known.flags == flags && known.availW == availW && known.availH == availH)
            return known.size;

    const UiLayoutStyle& s = node.style.layout;
    const float padX = s.padding[1] + s.padding[3], padY = s.padding[0] + s.padding[2];
    float w = (flags & k_exactW) ? availW : Resolve(s.width, availW, (flags & k_percentAutoW) != 0);
    float h = (flags & k_exactH) ? availH : Resolve(s.height, availH, (flags & k_percentAutoH) != 0);
    if (w >= 0.0f && !(flags & k_exactW)) w = ClampLength(w, s.minWidth, s.maxWidth, availW);
    if (h >= 0.0f && !(flags & k_exactH)) h = ClampLength(h, s.minHeight, s.maxHeight, availH);
    if (w < 0.0f || h < 0.0f)
    {
        const float limitW = w >= 0.0f ? w : ClampLength(availW, {}, s.maxWidth, availW);
        const float limitH = h >= 0.0f ? h : ClampLength(availH, {}, s.maxHeight, availH);
        const UiSize content = MeasureContent(node, (std::max)(limitW - padX, 0.0f), (std::max)(limitH - padY, 0.0f),
                                              w >= 0.0f, h >= 0.0f);
        if (w < 0.0f) w = ClampLength(content.w + padX, s.minWidth, s.maxWidth, availW);
        if (h < 0.0f) h = ClampLength(content.h + padY, s.minHeight, s.maxHeight, availH);
    }
    Node::Measured& slot = node.measured[node.measuredNext];
    node.measuredNext = static_cast<uint8_t>((node.measuredNext + 1) % std::size(node.measured));
    slot = { availW, availH, flags, m_layoutPass, { w, h } };
    return slot.size;
}

UiSize UiContext::MeasureContent(Node& node, float innerW, float innerH, bool definiteW, bool definiteH)
{
    if (node.kind == UiNodeKind::Text || node.kind == UiNodeKind::Input)
        return MeasureText(node, innerW);

    UiSize size;
    if (node.image != 0 && node.children.empty())
        size = node.imageSize;
    const UiLayoutStyle& s = node.style.layout;
    if (s.direction == UiDirection::Stack)
    {
        const uint8_t flags = static_cast<uint8_t>((definiteW ? 0 : k_percentAutoW) | (definiteH ? 0 : k_percentAutoH));
        for (Node* child : node.children)
        {
            const UiLayoutStyle& c = child->style.layout;
            if (!child->visible || c.absolute)
                continue;
            const float marginX = c.margin[1] + c.margin[3], marginY = c.margin[0] + c.margin[2];
            const UiSize m = Measure(*child, innerW - marginX, innerH - marginY, flags);
            size.w = (std::max)(size.w, m.w + marginX);
            size.h = (std::max)(size.h, m.h + marginY);
        }
        return size;
    }

    const bool row = s.direction == UiDirection::Row;
    const bool scroll = s.overflow == UiOverflow::Scroll && !row;
    const float mainAvail = row ? innerW : scroll ? k_infinity : innerH;
    const float crossAvail = row ? innerH : innerW;
    std::vector<FlexItem> items;
    CollectItems(node, items, mainAvail, crossAvail, row ? definiteW : definiteH && !scroll,
                 row ? definiteH : definiteW);
    float cross = 0.0f, widest = 0.0f;
    for (size_t first = 0; first < items.size();)
    {
        const size_t last = LineEnd(node, items, first, mainAvail);
        ResolveMain(node, items, first, last, mainAvail, crossAvail, row ? definiteW : definiteH && !scroll,
                    row ? definiteH : definiteW);
        float main = s.gap * static_cast<float>(last - first - 1), lineCross = 0.0f;
        for (size_t i = first; i < last; ++i)
        {
            main += items[i].main + items[i].mainMargin;
            lineCross = (std::max)(lineCross, items[i].cross + items[i].crossMargin);
        }
        widest = (std::max)(widest, main);
        cross += lineCross + (first > 0 ? s.gap : 0.0f);
        first = last;
    }
    size.w = (std::max)(size.w, row ? widest : cross);
    size.h = (std::max)(size.h, row ? cross : widest);
    return size;
}

void UiContext::CollectItems(Node& node, std::vector<FlexItem>& items, float mainAvail, float crossAvail,
                             bool definiteMain, bool definiteCross)
{
    const bool row = node.style.layout.direction == UiDirection::Row;
    items.reserve(node.children.size());
    for (Node* child : node.children)
    {
        const UiLayoutStyle& c = child->style.layout;
        if (!child->visible || c.absolute)
            continue;
        FlexItem item = {};
        item.node = child;
        const float marginX = c.margin[1] + c.margin[3], marginY = c.margin[0] + c.margin[2];
        item.mainMargin = row ? marginX : marginY;
        item.crossMargin = row ? marginY : marginX;
        item.mainStart = row ? c.margin[3] : c.margin[0];
        item.crossStart = row ? c.margin[0] : c.margin[3];
        const float main = mainAvail - item.mainMargin, cross = crossAvail - item.crossMargin;
        uint8_t flags = 0;
        if (!(row ? definiteMain : definiteCross)) flags |= k_percentAutoW;
        if (!(row ? definiteCross : definiteMain)) flags |= k_percentAutoH;
        const UiAlign align = c.alignSelf >= 0 ? static_cast<UiAlign>(c.alignSelf) : node.style.layout.align;
        if (!row && definiteCross && align == UiAlign::Stretch && c.width.IsAuto() && c.maxWidth.IsAuto())
            flags |= k_exactW; // the height depends on the width it will get
        const UiSize m = row ? Measure(*child, main, cross, flags) : Measure(*child, cross, main, flags);
        item.main = row ? m.w : m.h;
        item.cross = row ? m.h : m.w;
        items.push_back(item);
    }
}

size_t UiContext::LineEnd(const Node& node, const std::vector<FlexItem>& items, size_t first, float mainAvail) const
{
    const UiLayoutStyle& s = node.style.layout;
    if (!s.wrap || s.direction != UiDirection::Row || !std::isfinite(mainAvail))
        return items.size();
    float used = 0.0f;
    size_t i = first;
    for (; i < items.size(); ++i)
    {
        const float next = items[i].main + items[i].mainMargin + (i > first ? s.gap : 0.0f);
        if (i > first && used + next > mainAvail + 0.01f)
            break;
        used += next;
    }
    return i;
}

void UiContext::ResolveMain(Node& node, std::vector<FlexItem>& items, size_t first, size_t last, float mainAvail,
                            float crossAvail, bool definiteMain, bool definiteCross)
{
    if (first == last || !std::isfinite(mainAvail))
        return;
    const bool row = node.style.layout.direction == UiDirection::Row;
    float used = node.style.layout.gap * static_cast<float>(last - first - 1);
    float grow = 0.0f, shrink = 0.0f;
    const auto shrinkOf = [](const UiLayoutStyle& c) { return c.shrink >= 0.0f ? c.shrink : c.grow > 0.0f ? 1.0f : 0.0f; };
    for (size_t i = first; i < last; ++i)
    {
        used += items[i].main + items[i].mainMargin;
        grow += items[i].node->style.layout.grow;
        shrink += shrinkOf(items[i].node->style.layout) * items[i].main;
    }
    const float free = mainAvail - used;
    if ((free > 0.0f && (grow <= 0.0f || !definiteMain)) || (free < 0.0f && shrink <= 0.0f) || free == 0.0f)
        return;
    for (size_t i = first; i < last; ++i)
    {
        FlexItem& item = items[i];
        const UiLayoutStyle& c = item.node->style.layout;
        const float change = free > 0.0f ? free * c.grow / grow : free * shrinkOf(c) * item.main / shrink;
        if (change == 0.0f)
            continue;
        item.main = ClampLength(item.main + change, row ? c.minWidth : c.minHeight, row ? c.maxWidth : c.maxHeight,
                                mainAvail);
        if (row) // wrapped text gets taller as its column narrows
            item.cross = Measure(*item.node, item.main, crossAvail - item.crossMargin,
                                 k_exactW | (definiteCross ? 0 : k_percentAutoH)).h;
    }
}

// --- Arranging ------------------------------------------------------------------------

void UiContext::PlaceAnchored(Node& node, const UiRect& box)
{
    const UiLayoutStyle& s = node.style.layout;
    const UiRect area = { box.x + s.margin[3], box.y + s.margin[0],
                          (std::max)(box.w - s.margin[1] - s.margin[3], 0.0f),
                          (std::max)(box.h - s.margin[0] - s.margin[2], 0.0f) };
    const UiSize size = Measure(node, area.w, area.h, 0);
    const int anchor = static_cast<int>(s.anchor);
    const auto offset = [](const UiLength& length, float extent) {
        return length.unit == UiLength::Unit::Percent ? length.value * 0.01f * extent : length.value;
    };
    Arrange(node, { area.x + static_cast<float>(anchor % 3) * 0.5f * (area.w - size.w) + offset(s.x, area.w),
                    area.y + static_cast<float>(anchor / 3) * 0.5f * (area.h - size.h) + offset(s.y, area.h),
                    size.w, size.h });
}

void UiContext::Arrange(Node& node, const UiRect& rect)
{
    node.rect = rect;
    const UiLayoutStyle& s = node.style.layout;
    const UiRect inner = { rect.x + s.padding[3], rect.y + s.padding[0],
                           (std::max)(rect.w - s.padding[1] - s.padding[3], 0.0f),
                           (std::max)(rect.h - s.padding[0] - s.padding[2], 0.0f) };
    node.contentHeight = rect.h;
    if (node.children.empty())
        return;
    if (s.direction != UiDirection::Stack)
        ArrangeFlex(node, inner);
    for (Node* child : node.children)
    {
        if (!child->visible)
            continue;
        if (child->style.layout.absolute)
            PlaceAnchored(*child, rect);
        else if (s.direction == UiDirection::Stack)
            PlaceAnchored(*child, inner);
    }
    if (s.overflow == UiOverflow::Scroll)
    {
        const float range = (std::max)(node.contentHeight - rect.h, 0.0f);
        node.scrollTarget = std::clamp(node.scrollTarget, 0.0f, range);
        node.scroll = std::clamp(node.scroll, 0.0f, range);
    }
}

void UiContext::ArrangeFlex(Node& node, const UiRect& inner)
{
    const UiLayoutStyle& s = node.style.layout;
    const bool row = s.direction == UiDirection::Row;
    const bool scroll = s.overflow == UiOverflow::Scroll && !row;
    const float mainAvail = scroll ? k_infinity : row ? inner.w : inner.h;
    const float crossAvail = row ? inner.h : inner.w;
    std::vector<FlexItem> items;
    CollectItems(node, items, mainAvail, crossAvail, !scroll, true);

    float crossAt = 0.0f;
    for (size_t first = 0; first < items.size();)
    {
        const size_t last = LineEnd(node, items, first, mainAvail);
        ResolveMain(node, items, first, last, mainAvail, crossAvail, !scroll, true);
        float used = s.gap * static_cast<float>(last - first - 1), lineCross = 0.0f;
        for (size_t i = first; i < last; ++i)
        {
            used += items[i].main + items[i].mainMargin;
            lineCross = (std::max)(lineCross, items[i].cross + items[i].crossMargin);
        }
        if (!(row && s.wrap))
            lineCross = crossAvail;

        const float free = scroll ? 0.0f : (std::max)(mainAvail - used, 0.0f);
        const float count = static_cast<float>(last - first);
        float at = 0.0f, between = s.gap;
        switch (s.justify)
        {
        case UiJustify::Center: at = free * 0.5f; break;
        case UiJustify::End:    at = free; break;
        case UiJustify::Between: if (count > 1.0f) between += free / (count - 1.0f); break;
        case UiJustify::Around: between += free / count; at = free / count * 0.5f; break;
        default: break;
        }
        for (size_t i = first; i < last; ++i)
        {
            FlexItem& item = items[i];
            const UiLayoutStyle& c = item.node->style.layout;
            const UiAlign align = c.alignSelf >= 0 ? static_cast<UiAlign>(c.alignSelf) : s.align;
            const float room = lineCross - item.crossMargin;
            if (align == UiAlign::Stretch && (row ? c.height : c.width).IsAuto())
                item.cross = ClampLength(room, row ? c.minHeight : c.minWidth, row ? c.maxHeight : c.maxWidth,
                                         crossAvail);
            const float shift = align == UiAlign::Center ? (room - item.cross) * 0.5f
                              : align == UiAlign::End    ? room - item.cross : 0.0f;
            const float main = at + item.mainStart, cross = crossAt + item.crossStart + shift;
            Arrange(*item.node, row ? UiRect{ inner.x + main, inner.y + cross, item.main, item.cross }
                                    : UiRect{ inner.x + cross, inner.y + main, item.cross, item.main });
            at += item.main + item.mainMargin + between;
        }
        if (scroll)
            node.contentHeight = used + s.padding[0] + s.padding[2];
        crossAt += lineCross + s.gap;
        first = last;
    }
    if (row && s.overflow == UiOverflow::Scroll)
        node.contentHeight = (std::max)(crossAt - s.gap, 0.0f) + s.padding[0] + s.padding[2];
}

void UiContext::SetView(float widthPixels, float heightPixels, float pixelsPerPoint)
{
    widthPixels = (std::max)(widthPixels, 1.0f);
    heightPixels = (std::max)(heightPixels, 1.0f);
    pixelsPerPoint = (std::max)(pixelsPerPoint, 0.05f);
    if (widthPixels == m_viewW && heightPixels == m_viewH && pixelsPerPoint == m_scale)
        return;
    if (pixelsPerPoint != m_scale)
        for (const auto& node : m_slots)
            if (node)
                node->ForgetText();
    m_viewW = widthPixels;
    m_viewH = heightPixels;
    m_scale = pixelsPerPoint;
    for (Node* root : m_roots)
        MarkLayout(*root);
}

void UiContext::Layout(float dt)
{
    m_fonts.BeginFrame();
    if (m_fontGeneration != m_fonts.Generation())
    {
        m_fontGeneration = m_fonts.Generation();
        m_restyleAll = true; // a face may have been replaced
        for (const auto& node : m_slots)
            if (node)
                node->ForgetText();
        for (Node* root : m_roots)
            MarkLayout(*root);
    }
    const UiSize view = ViewSize();
    static const UiInheritedStyle k_defaults;
    for (Node* root : m_roots)
    {
        if (m_restyleAll || root->styleDirty || root->childStyleDirty)
            ResolveStyles(*root, k_defaults, m_restyleAll);
        if (!root->visible || !root->top->layoutDirty)
            continue;
        ++m_layoutPass;
        PlaceAnchored(*root, { 0.0f, 0.0f, view.w, view.h });
        root->top->layoutDirty = false;
        root->top->paintDirty = true;
    }
    m_restyleAll = false;

    // Transitions and scrolling. Settled nodes leave the list.
    size_t kept = 0;
    for (const UiNodeId id : m_animating)
    {
        Node* node = Find(id);
        if (!node)
            continue;
        bool busy = false;
        if (node->transitionTime >= 0.0f)
        {
            node->transitionTime += dt;
            const float duration = node->style.text.transition;
            const float t = duration > 0.0f ? (std::min)(node->transitionTime / duration, 1.0f) : 1.0f;
            const float eased = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
            node->shown = t >= 1.0f ? node->style.paint : UiPaintStyle::Lerp(node->from, node->style.paint, eased);
            if (t >= 1.0f)
                node->transitionTime = -1.0f;
            else
                busy = true;
            MarkPaint(*node);
        }
        if (node->scroll != node->scrollTarget)
        {
            node->scroll += (node->scrollTarget - node->scroll) * (1.0f - std::exp(-k_scrollRate * dt));
            if (std::fabs(node->scroll - node->scrollTarget) < 0.5f)
                node->scroll = node->scrollTarget;
            else
                busy = true;
            MarkPaint(*node);
        }
        if (busy)
            m_animating[kept++] = id;
        else
            node->queued = false;
    }
    m_animating.resize(kept);

    if (Node* focus = Find(m_focus); focus && focus->kind == UiNodeKind::Input)
    {
        const float before = m_caretTime;
        m_caretTime = std::fmod(m_caretTime + dt, k_caretPeriod);
        if ((before < 0.5f * k_caretPeriod) != (m_caretTime < 0.5f * k_caretPeriod))
            MarkPaint(*focus);
    }
}

UiRect UiContext::GetRect(UiNodeId id) const
{
    const Node* node = Find(id);
    if (!node)
        return {};
    UiRect rect = node->rect;
    for (const Node* up = node->parent; up; up = up->parent)
        rect.y -= up->scroll;
    return rect;
}

void UiContext::ScrollTo(UiNodeId id, float offset)
{
    Node* node = Find(id);
    if (!node || node->style.layout.overflow != UiOverflow::Scroll)
        return;
    node->scrollTarget = std::clamp(offset, 0.0f, (std::max)(node->contentHeight - node->rect.h, 0.0f));
    if (!node->queued)
    {
        node->queued = true;
        m_animating.push_back(node->id);
    }
}

// --- Painting -------------------------------------------------------------------------

void UiContext::Paint(UiDrawList& out)
{
    for (Node* root : m_roots)
    {
        if (!root->visible || !root->styled)
            continue;
        Node::Root& top = *root->top;
        if (top.paintDirty)
        {
            top.paintDirty = false;
            top.recorded.Clear();
            PaintNode(*root, { m_scale, 0.0f, 0.0f }, { 0.0f, 0.0f, m_viewW, m_viewH }, 1.0f, top.recorded);
        }
        out.Append(top.recorded);
    }
}

void UiContext::PaintNode(Node& node, const Transform& parent, const UiRect& clip, float opacity, UiDrawList& out)
{
    const UiPaintStyle& paint = node.shown;
    opacity *= std::clamp(paint.opacity, 0.0f, 1.0f);
    if (!node.visible || opacity <= 0.002f)
        return;
    Transform t = parent;
    if (paint.scale != 1.0f || paint.translateX != 0.0f || paint.translateY != 0.0f)
    {
        const float cx = node.rect.x + node.rect.w * 0.5f, cy = node.rect.y + node.rect.h * 0.5f;
        t.s = parent.s * (std::max)(paint.scale, 0.0f);
        t.tx = parent.tx + parent.s * (paint.translateX + cx * (1.0f - paint.scale));
        t.ty = parent.ty + parent.s * (paint.translateY + cy * (1.0f - paint.scale));
    }
    UiRect rect = { node.rect.x * t.s + t.tx, node.rect.y * t.s + t.ty, node.rect.w * t.s, node.rect.h * t.s };
    if (t.s == m_scale) // whole pixels keep edges sharp and neighbours flush
    {
        const float x1 = std::round(rect.x + rect.w), y1 = std::round(rect.y + rect.h);
        rect.x = std::round(rect.x);
        rect.y = std::round(rect.y);
        rect.w = x1 - rect.x;
        rect.h = y1 - rect.y;
    }
    node.painted = rect;
    node.paintedClip = clip;
    PaintBox(node, t, rect, clip, opacity, out);

    const bool clips = node.style.layout.overflow != UiOverflow::Visible;
    const UiRect inner = clips ? clip.Intersect(rect) : clip;
    if (clips && inner.Empty())
        return;
    if (node.kind == UiNodeKind::Text || node.kind == UiNodeKind::Input)
        PaintText(node, t, inner, opacity, out);
    else if (node.kind == UiNodeKind::Canvas)
        PaintCanvas(node, t, clip.Intersect(rect), opacity, out);
    Transform content = t;
    content.ty -= node.scroll * t.s;
    for (Node* child : node.children)
        PaintNode(*child, content, inner, opacity, out);
    if (node.style.layout.overflow == UiOverflow::Scroll)
        PaintScrollbar(node, t, clip, opacity, out);
}

void UiContext::PaintBox(Node& node, const Transform& t, const UiRect& rect, const UiRect& clip, float opacity,
                         UiDrawList& out)
{
    const UiPaintStyle& paint = node.shown;
    const UiDecorStyle& decor = node.style.decor;
    UiRectStyle box;
    for (int i = 0; i < 4; ++i)
        box.radius[i] = decor.radius[i] * t.s;
    box.skew = decor.skew;
    if (UiAlpha(paint.shadowColor) != 0)
    {
        UiRectStyle shadow = box;
        shadow.fill = shadow.fillEnd = UiFade(paint.shadowColor, opacity);
        shadow.softness = decor.shadowBlur * t.s;
        out.Rect({ rect.x + decor.shadowX * t.s, rect.y + decor.shadowY * t.s, rect.w, rect.h }, shadow, clip);
    }
    box.fill = UiFade(paint.background, opacity);
    box.fillEnd = UiFade(decor.gradient ? paint.backgroundEnd : paint.background, opacity);
    box.gradientAngle = decor.gradientAngle * k_degToRad;
    box.border = UiFade(paint.borderColor, opacity);
    box.borderWidth = decor.borderWidth > 0.0f ? (std::max)(std::round(decor.borderWidth * t.s), 1.0f) : 0.0f;
    if (node.image == 0)
        return out.Rect(rect, box, clip);

    UiRectStyle fill = box, frame = box;
    fill.borderWidth = 0.0f;
    frame.fill = frame.fillEnd = 0;
    out.Rect(rect, fill, clip);
    UiRect target = rect, uv = { 0.0f, 0.0f, 1.0f, 1.0f };
    if (decor.imageFit != UiImageFit::Stretch && node.imageSize.w > 0.0f && node.imageSize.h > 0.0f && !rect.Empty())
    {
        const float sx = rect.w / node.imageSize.w, sy = rect.h / node.imageSize.h;
        if (decor.imageFit == UiImageFit::Contain)
        {
            const float s = (std::min)(sx, sy);
            target.w = node.imageSize.w * s;
            target.h = node.imageSize.h * s;
            target.x += (rect.w - target.w) * 0.5f;
            target.y += (rect.h - target.h) * 0.5f;
        }
        else
        {
            const float s = (std::max)(sx, sy);
            uv.w = sx / s;
            uv.h = sy / s;
            uv.x = (1.0f - uv.w) * 0.5f;
            uv.y = (1.0f - uv.h) * 0.5f;
        }
    }
    out.Image(target, uv, node.image, UiFade(paint.imageTint, opacity), box.radius, clip);
    out.Rect(rect, frame, clip);
}

void UiContext::PaintText(Node& node, const Transform& t, const UiRect& clip, float opacity, UiDrawList& out)
{
    const UiLayoutStyle& s = node.style.layout;
    const UiTextStyle style = TextStyle(node);
    const float zoom = t.s / m_scale;
    const UiRect inner = { node.painted.x + s.padding[3] * t.s, node.painted.y + s.padding[0] * t.s,
                           node.painted.w - (s.padding[1] + s.padding[3]) * t.s,
                           node.painted.h - (s.padding[0] + s.padding[2]) * t.s };
    const float lineHeight = LineHeight(node) * zoom;
    const UiFontMetrics metrics = m_fonts.Metrics(style.font, style.pixelSize);
    const float leading = (lineHeight - (metrics.ascent + metrics.descent) * zoom) * 0.5f;
    const UiColor color = UiFade(node.shown.color, opacity);
    const UiColor shadow = UiFade(node.style.text.textShadow, opacity);
    const float shadowOffset = (std::max)(std::round(1.5f * t.s), 1.0f);

    const auto draw = [&](std::string_view text, float x, float y, const UiRect& area) {
        if (UiAlpha(shadow) != 0)
            out.Text(m_fonts, style, text, x + shadowOffset, y + shadowOffset, shadow, area, zoom);
        out.Text(m_fonts, style, text, x, y, color, area, zoom);
    };

    if (node.kind == UiNodeKind::Input)
    {
        const UiRect area = clip.Intersect(inner);
        const float caretX = m_fonts.MeasureLine(style, std::string_view(node.text).substr(0, node.caret)) * zoom;
        const float x = inner.x - (std::max)(caretX + 2.0f - inner.w, 0.0f); // keep the caret in view
        const float y = inner.y + (inner.h - lineHeight) * 0.5f + leading;
        draw(node.text, x, y, area);
        if (m_focus == node.id && m_caretTime < 0.5f * k_caretPeriod)
        {
            UiRectStyle caret;
            caret.fill = caret.fillEnd = color;
            out.Rect({ std::round(x + caretX), y, (std::max)(std::round(1.5f * t.s), 1.0f), lineHeight }, caret,
                     area);
        }
        return;
    }
    if (node.text.empty())
        return;

    static thread_local std::vector<UiTextLine> lines;
    m_fonts.BreakLines(style, node.text, s.textWrap && zoom > 0.0f ? inner.w / zoom : 0.0f, lines);
    const UiAlign align = node.style.text.textAlign;
    float y = inner.y + leading;
    for (const UiTextLine& line : lines)
    {
        std::string_view text = std::string_view(node.text).substr(line.begin, line.end - line.begin);
        float width = line.width * zoom;
        std::string shortened;
        if (s.ellipsis && width > inner.w + 1.0f)
        {
            static constexpr std::string_view k_dots = "\xE2\x80\xA6";
            const float room = inner.w - m_fonts.MeasureLine(style, k_dots) * zoom;
            float used = 0.0f;
            size_t end = 0;
            for (size_t i = 0; i < text.size(); end = i)
            {
                used += m_fonts.Advance(style, UiDecodeUtf8(text, i)) * zoom;
                if (used > room)
                    break;
            }
            shortened.assign(text.substr(0, end)).append(k_dots);
            text = shortened;
            width = m_fonts.MeasureLine(style, text) * zoom;
        }
        const float x = align == UiAlign::Center ? inner.x + (inner.w - width) * 0.5f
                      : align == UiAlign::End    ? inner.x + inner.w - width : inner.x;
        draw(text, x, y, clip);
        y += lineHeight;
    }
}

void UiContext::PaintCanvas(Node& node, const Transform& t, const UiRect& clip, float opacity, UiDrawList& out)
{
    if (clip.Empty())
        return;
    const float ox = node.painted.x, oy = node.painted.y, s = t.s;
    for (const UiCanvasCommand& c : node.commands)
    {
        const UiColor color = UiFade(c.color, opacity);
        switch (c.type)
        {
        case UiCanvasCommand::Type::Rect:
        case UiCanvasCommand::Type::Border:
        case UiCanvasCommand::Type::Gradient:
        {
            UiRectStyle style;
            std::fill(style.radius, style.radius + 4, c.v[4] * s);
            if (c.type == UiCanvasCommand::Type::Border)
            {
                style.border = color;
                style.borderWidth = (std::max)(c.v[5] * s, 1.0f);
            }
            else
            {
                style.fill = color;
                style.fillEnd = c.type == UiCanvasCommand::Type::Gradient ? UiFade(c.color2, opacity) : color;
                style.gradientAngle = c.v[5] * k_degToRad;
            }
            out.Rect({ ox + c.v[0] * s, oy + c.v[1] * s, c.v[2] * s, c.v[3] * s }, style, clip);
            break;
        }
        case UiCanvasCommand::Type::Line:
            out.Line(ox + c.v[0] * s, oy + c.v[1] * s, ox + c.v[2] * s, oy + c.v[3] * s, c.v[4] * s, color, clip);
            break;
        case UiCanvasCommand::Type::Polyline:
            for (uint32_t i = c.first; i + 3 < c.first + c.count; i += 2)
                out.Line(ox + node.points[i] * s, oy + node.points[i + 1] * s, ox + node.points[i + 2] * s,
                         oy + node.points[i + 3] * s, c.v[0] * s, color, clip);
            break;
        case UiCanvasCommand::Type::Arc:
            out.Arc(ox + c.v[0] * s, oy + c.v[1] * s, c.v[2] * s, c.v[3] * s, c.v[4] * k_degToRad,
                    c.v[5] * k_degToRad, color, clip);
            break;
        case UiCanvasCommand::Type::Triangle:
            out.Triangle(ox + c.v[0] * s, oy + c.v[1] * s, ox + c.v[2] * s, oy + c.v[3] * s, ox + c.v[4] * s,
                         oy + c.v[5] * s, color, clip);
            break;
        case UiCanvasCommand::Type::Text:
        {
            UiTextStyle style;
            style.font = c.font;
            style.tabular = c.tabular;
            style.pixelSize = (std::max)(static_cast<int>(std::lround(c.v[2] * s)), k_minPixelSize);
            const UiFontMetrics metrics = m_fonts.Metrics(style.font, style.pixelSize);
            // v[3], v[4]: which point of the text sits on (x, y), 0..1.
            const float x = ox + c.v[0] * s - (c.v[3] > 0.0f ? m_fonts.MeasureLine(style, c.text) * c.v[3] : 0.0f);
            const float y = oy + c.v[1] * s - (metrics.ascent + metrics.descent) * c.v[4];
            out.Text(m_fonts, style, c.text, x, y, color, clip);
            break;
        }
        case UiCanvasCommand::Type::Image:
        {
            UiSize size;
            const float radius[4] = { c.v[4] * s, c.v[4] * s, c.v[4] * s, c.v[4] * s };
            if (m_images)
                out.Image({ ox + c.v[0] * s, oy + c.v[1] * s, c.v[2] * s, c.v[3] * s }, { 0.0f, 0.0f, 1.0f, 1.0f },
                          m_images->AcquireImage(c.text, size), color, radius, clip);
            break;
        }
        }
    }
}

void UiContext::PaintScrollbar(Node& node, const Transform& t, const UiRect& clip, float opacity, UiDrawList& out)
{
    const float range = node.contentHeight - node.rect.h;
    if (range <= 0.5f)
        return;
    const float height = node.painted.h, thumb = ThumbLength(height, node.rect.h, node.contentHeight, t.s);
    const float width = k_scrollbarWidth * t.s;
    UiRectStyle style;
    style.fill = style.fillEnd = UiFade(node.shown.color, opacity * (m_scrollDrag == node.id ? 0.6f : 0.28f));
    std::fill(style.radius, style.radius + 4, width);
    out.Rect({ node.painted.x + node.painted.w - width - 2.0f * t.s,
               node.painted.y + (height - thumb) * node.scroll / range, width, thumb }, style, clip);
}

// --- Input ----------------------------------------------------------------------------

UiContext::Node* UiContext::HitTest(Node& node, float x, float y, uint32_t flags) const
{
    if (!node.visible || node.shown.opacity <= 0.02f || node.Has(UiState::Disabled))
        return nullptr;
    const bool inside = node.painted.Contains(x, y) && node.paintedClip.Contains(x, y);
    if (!inside && node.style.layout.overflow != UiOverflow::Visible)
        return nullptr;
    for (size_t i = node.children.size(); i-- > 0;)
        if (Node* hit = HitTest(*node.children[i], x, y, flags))
            return hit;
    return inside && (node.interaction & flags) != 0 ? &node : nullptr;
}

UiContext::Node* UiContext::HitScroll(Node& node, float x, float y) const
{
    if (!node.visible)
        return nullptr;
    const bool inside = node.painted.Contains(x, y) && node.paintedClip.Contains(x, y);
    if (!inside && node.style.layout.overflow != UiOverflow::Visible)
        return nullptr;
    for (size_t i = node.children.size(); i-- > 0;)
        if (Node* hit = HitScroll(*node.children[i], x, y))
            return hit;
    return inside && node.style.layout.overflow == UiOverflow::Scroll && node.contentHeight > node.rect.h + 0.5f
        ? &node : nullptr;
}

UiContext::Node* UiContext::ModalRoot() const
{
    for (size_t i = m_roots.size(); i-- > 0;)
        if (m_roots[i]->visible && m_roots[i]->top->modal && m_roots[i]->styled)
            return m_roots[i];
    return nullptr;
}

void UiContext::Emit(UiEvent::Type type, const Node& node, float x, float y)
{
    m_events.push_back({ type, node.id, x, y });
}

void UiContext::EmitDrag(const Node& node)
{
    Emit(UiEvent::Type::Drag, node, (m_mouseX - node.painted.x) / (std::max)(node.painted.w, 1.0f),
         (m_mouseY - node.painted.y) / (std::max)(node.painted.h, 1.0f));
}

void UiContext::MoveFocus(Node* node, bool byKeys)
{
    Node* previous = Find(m_focus);
    m_focusVisible = byKeys;
    if (previous != node)
    {
        if (previous)
        {
            SetStateBit(*previous, UiState::Focus, false);
            Emit(UiEvent::Type::Blur, *previous);
            MarkPaint(*previous);
        }
        m_focus = node ? node->id : 0;
        m_caretTime = 0.0f;
        if (node)
        {
            Emit(UiEvent::Type::Focus, *node);
            if (node->root)
                node->root->top->lastFocus = node->id;
            MarkPaint(*node);
        }
    }
    if (node)
    {
        // A mouse click does not leave the keyboard focus look behind.
        SetStateBit(*node, UiState::Focus, byKeys || node->kind == UiNodeKind::Input);
        if (byKeys)
            ScrollIntoView(*node);
    }
}

void UiContext::ScrollIntoView(Node& node)
{
    for (Node* up = node.parent; up; up = up->parent)
    {
        if (up->style.layout.overflow != UiOverflow::Scroll)
            continue;
        constexpr float k_margin = 12.0f;
        const float top = node.rect.y - up->rect.y - k_margin;
        const float bottom = top + node.rect.h + 2.0f * k_margin;
        if (top < up->scrollTarget)
            ScrollTo(up->id, top);
        else if (bottom > up->scrollTarget + up->rect.h)
            ScrollTo(up->id, bottom - up->rect.h);
    }
}

void UiContext::CollectFocusable(Node& node, std::vector<Node*>& out) const
{
    if (!node.visible || node.shown.opacity <= 0.02f || node.Has(UiState::Disabled))
        return;
    if (node.interaction & UiInteract_Focus)
        out.push_back(&node);
    for (Node* child : node.children)
        CollectFocusable(*child, out);
}

void UiContext::Navigate(int dx, int dy)
{
    Node* root = Find(m_modal);
    if (!root)
        return;
    std::vector<Node*> nodes;
    CollectFocusable(*root, nodes);
    if (nodes.empty())
        return;
    Node* current = Find(m_focus);
    if (!current || std::find(nodes.begin(), nodes.end(), current) == nodes.end())
        return MoveFocus(nodes.front(), true);
    if (!m_focusVisible) // the first key press only shows where the focus is
        return MoveFocus(current, true);

    // Nearest node ahead; sideways distance costs more than distance along the way.
    const UiRect& from = current->painted;
    const auto gap = [](float a0, float a1, float b0, float b1) { return (std::max)({ b0 - a1, a0 - b1, 0.0f }); };
    Node* best = nullptr;
    float bestScore = k_infinity;
    for (Node* node : nodes)
    {
        const UiRect& to = node->painted;
        const float ahead = dx != 0 ? static_cast<float>(dx) * ((to.x + to.w * 0.5f) - (from.x + from.w * 0.5f))
                                    : static_cast<float>(dy) * ((to.y + to.h * 0.5f) - (from.y + from.h * 0.5f));
        if (node == current || ahead <= 1.0f)
            continue;
        const float gapX = gap(from.x, from.x + from.w, to.x, to.x + to.w);
        const float gapY = gap(from.y, from.y + from.h, to.y, to.y + to.h);
        const float along = dx != 0 ? gapX : gapY, across = dx != 0 ? gapY : gapX;
        const float centre = dx != 0 ? std::fabs(to.y + to.h * 0.5f - from.y - from.h * 0.5f)
                                     : std::fabs(to.x - from.x);
        // Neighbours on the same row are not "below".
        if (along <= 0.0f && across > 0.0f)
            continue;
        const float score = along + 3.0f * across + 0.1f * centre;
        if (score < bestScore)
        {
            bestScore = score;
            best = node;
        }
    }
    if (best)
        MoveFocus(best, true);
}

void UiContext::EditText(Node& node, const UiInput& input)
{
    std::string& text = node.text;
    node.caret = (std::min)(node.caret, text.size());
    const std::string before = text;
    const size_t caretBefore = node.caret;
    if (input.caretLeft) node.caret = PreviousChar(text, node.caret);
    if (input.caretRight) node.caret = NextChar(text, node.caret);
    if (input.home) node.caret = 0;
    if (input.end) node.caret = text.size();
    if (input.backspace && node.caret > 0)
    {
        const size_t at = PreviousChar(text, node.caret);
        text.erase(at, node.caret - at);
        node.caret = at;
    }
    if (input.erase)
        text.erase(node.caret, NextChar(text, node.caret) - node.caret);
    if (!input.text.empty())
    {
        text.insert(node.caret, input.text);
        node.caret += input.text.size();
    }
    if (text != before || node.caret != caretBefore)
    {
        m_caretTime = 0.0f;
        MarkPaint(node);
    }
    if (text != before)
    {
        node.ForgetText();
        Emit(UiEvent::Type::Change, node);
    }
    if (input.enter)
        Emit(UiEvent::Type::Submit, node);
}

void UiContext::ReleasePointer()
{
    if (Node* pressed = Find(m_pressed))
    {
        SetStateBit(*pressed, UiState::Pressed, false);
        if (pressed->interaction & UiInteract_Drag)
            Emit(UiEvent::Type::Release, *pressed);
    }
    if (Node* bar = Find(m_scrollDrag))
        MarkPaint(*bar);
    m_pressed = m_scrollDrag = 0;
}

void UiContext::ProcessInput(const UiInput& input, float dt)
{
    m_events.swap(m_queuedEvents);
    m_queuedEvents.clear();
    m_mouseX = input.mouseX;
    m_mouseY = input.mouseY;

    // A newly opened modal root takes the focus and ignores the key that opened it.
    Node* modal = ModalRoot();
    const bool modalChanged = m_modal != (modal ? modal->id : 0);
    if (modalChanged)
    {
        m_modal = modal ? modal->id : 0;
        const bool byKeys = m_focusVisible;
        Node* restored = modal ? Find(modal->top->lastFocus) : nullptr;
        MoveFocus(restored && Shown(*restored) ? restored : nullptr, byKeys);
        ReleasePointer();
    }
    if (Node* focus = Find(m_focus); m_focus != 0 && (!focus || !Shown(*focus) || !Enabled(*focus)))
        MoveFocus(nullptr, m_focusVisible);
    if (Node* pressed = Find(m_pressed); pressed && (!Shown(*pressed) || !Enabled(*pressed)))
        ReleasePointer();

    // --- Pointer ---
    if (input.mouseMoved && m_focusVisible)
    {
        m_focusVisible = false;
        if (Node* focus = Find(m_focus); focus && focus->kind != UiNodeKind::Input)
            SetStateBit(*focus, UiState::Focus, false);
    }
    const auto topmost = [&](auto&& test) -> Node* {
        for (size_t i = m_roots.size(); i-- > 0;)
        {
            if (Node* hit = test(*m_roots[i]))
                return hit;
            if (m_roots[i] == modal)
                break;
        }
        return nullptr;
    };
    constexpr uint32_t k_any = UiInteract_Click | UiInteract_Drag | UiInteract_Hover | UiInteract_Focus;
    Node* hit = topmost([&](Node& root) { return HitTest(root, m_mouseX, m_mouseY, k_any); });
    if (m_hover != (hit ? hit->id : 0))
    {
        if (Node* previous = Find(m_hover))
        {
            SetStateBit(*previous, UiState::Hover, false);
            if (previous->interaction & UiInteract_Hover)
                Emit(UiEvent::Type::Leave, *previous);
        }
        m_hover = hit ? hit->id : 0;
        if (hit)
        {
            SetStateBit(*hit, UiState::Hover, true);
            if (hit->interaction & UiInteract_Hover)
                Emit(UiEvent::Type::Enter, *hit);
        }
    }
    Node* scrollable = input.wheel != 0.0f || input.mousePressed
        ? topmost([&](Node& root) { return HitScroll(root, m_mouseX, m_mouseY); }) : nullptr;
    if (scrollable && input.wheel != 0.0f)
        ScrollTo(scrollable->id, scrollable->scrollTarget - input.wheel * k_wheelStep);

    if (input.mousePressed)
    {
        if (scrollable && m_mouseX >= scrollable->painted.x + scrollable->painted.w - k_scrollbarGrab * m_scale)
        {
            m_scrollDrag = scrollable->id;
            m_scrollGrab = m_mouseY;
            MarkPaint(*scrollable);
        }
        else if (hit)
        {
            m_pressed = hit->id;
            SetStateBit(*hit, UiState::Pressed, true);
            if (hit->interaction & UiInteract_Focus)
                MoveFocus(hit, false);
            if (hit->interaction & UiInteract_Drag)
                EmitDrag(*hit);
        }
        if (Node* focus = Find(m_focus); focus && focus->kind == UiNodeKind::Input && focus != hit)
            MoveFocus(nullptr, false);
    }
    if (Node* bar = Find(m_scrollDrag))
    {
        const float travel = bar->painted.h - ThumbLength(bar->painted.h, bar->rect.h, bar->contentHeight, m_scale);
        const float range = bar->contentHeight - bar->rect.h;
        if (travel > 0.0f && m_mouseY != m_scrollGrab)
        {
            ScrollTo(bar->id, bar->scrollTarget + (m_mouseY - m_scrollGrab) / travel * range);
            bar->scroll = bar->scrollTarget;
            m_scrollGrab = m_mouseY;
            MarkPaint(*bar);
        }
        if (!input.mouseDown)
        {
            m_scrollDrag = 0;
            MarkPaint(*bar);
        }
    }
    if (Node* pressed = Find(m_pressed))
    {
        if ((pressed->interaction & UiInteract_Drag) && input.mouseMoved && !input.mousePressed)
            EmitDrag(*pressed);
        if (input.mouseReleased || !input.mouseDown)
        {
            SetStateBit(*pressed, UiState::Pressed, false);
            if (pressed->interaction & UiInteract_Drag)
                Emit(UiEvent::Type::Release, *pressed);
            if (input.mouseReleased && pressed == hit && (pressed->interaction & UiInteract_Click))
                Emit(UiEvent::Type::Click, *pressed);
            m_pressed = 0;
        }
    }

    // --- Keyboard and gamepad ---
    Node* focus = Find(m_focus);
    const bool editing = focus && focus->kind == UiNodeKind::Input;
    if (editing)
        EditText(*focus, input);
    int dx = editing ? 0 : static_cast<int>(input.right) - static_cast<int>(input.left);
    const int dy = static_cast<int>(input.down) - static_cast<int>(input.up);
    if (dy != 0)
        dx = 0;
    bool step = false;
    if (dx != m_navX || dy != m_navY)
    {
        m_navX = dx;
        m_navY = dy;
        m_navRepeat = k_navDelay;
        step = dx != 0 || dy != 0;
    }
    else if (dx != 0 || dy != 0)
    {
        m_navRepeat -= dt;
        if (m_navRepeat <= 0.0f)
        {
            m_navRepeat = k_navInterval;
            step = true;
        }
    }
    if (modal && !modalChanged)
    {
        if (step && dx != 0 && focus && m_focusVisible && (focus->interaction & UiInteract_Adjust))
            Emit(UiEvent::Type::Adjust, *focus, static_cast<float>(dx));
        else if (step)
            Navigate(dx, dy);
        if (input.tab)
        {
            std::vector<Node*> nodes;
            CollectFocusable(*modal, nodes);
            if (!nodes.empty())
            {
                const auto at = std::find(nodes.begin(), nodes.end(), focus);
                const size_t count = nodes.size();
                const size_t index = at == nodes.end() ? (input.shift ? count - 1 : 0)
                    : (static_cast<size_t>(at - nodes.begin()) + (input.shift ? count - 1 : 1)) % count;
                MoveFocus(nodes[index], true);
            }
        }
        if (input.accept && focus && !editing && m_focusVisible && (focus->interaction & UiInteract_Click) &&
            Shown(*focus))
            Emit(UiEvent::Type::Click, *focus);
        if (input.cancel && !editing)
            Emit(UiEvent::Type::Cancel, *modal);
    }
    if (input.cancel && editing)
        MoveFocus(nullptr, false);

    focus = Find(m_focus);
    m_wantsText = focus && focus->kind == UiNodeKind::Input;
    m_wantsKeyboard = modal || m_wantsText;
    m_wantsMouse = modal || m_hover != 0 || m_pressed != 0 || m_scrollDrag != 0;
}

} // namespace SE
