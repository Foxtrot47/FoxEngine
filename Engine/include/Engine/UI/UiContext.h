#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "Engine/UI/UiDrawList.h"
#include "Engine/UI/UiFont.h"
#include "Engine/UI/UiStyle.h"
#include "Engine/UI/UiTypes.h"

namespace SE {

// Slot index in the low bits, reuse generation above; 0 is never a node.
using UiNodeId = uint32_t;

enum class UiNodeKind : uint8_t { Box, Text, Input, Canvas };

enum UiInteraction : uint32_t
{
    UiInteract_Click  = 1 << 0,
    UiInteract_Drag   = 1 << 1, // press and move report the pointer in the node
    UiInteract_Hover  = 1 << 2, // enter/leave events
    UiInteract_Focus  = 1 << 3, // reachable by keyboard and gamepad
    UiInteract_Adjust = 1 << 4, // takes left/right while focused (sliders)
};

struct UiEvent
{
    enum class Type : uint8_t { Click, Drag, Release, Enter, Leave, Focus, Blur, Adjust, Change, Submit, Cancel };
    Type     type = Type::Click;
    UiNodeId node = 0;
    float    x = 0.0f; // drag: pointer in the node, 0..1 (unclamped); adjust: -1 or 1
    float    y = 0.0f;
};

// Pointer, navigation and text for one frame. Positions are view pixels.
struct UiInput
{
    float mouseX = 0.0f, mouseY = 0.0f;
    bool  mouseMoved = false;
    bool  mouseDown = false, mousePressed = false, mouseReleased = false;
    float wheel = 0.0f;
    // Held directions repeat after a delay.
    bool  up = false, down = false, left = false, right = false;
    bool  accept = false, cancel = false;   // pressed this frame
    bool  tab = false, shift = false;
    // Text editing (keys pressed this frame).
    std::string text;                       // typed characters, UTF-8
    bool  backspace = false, erase = false, home = false, end = false, caretLeft = false, caretRight = false;
    bool  enter = false;
};

// Supplies images by path. Headless contexts have none.
class UiImageSource
{
public:
    // Image id (0: unavailable) and its size in pixels.
    virtual uint32_t AcquireImage(const std::string& path, UiSize& size) = 0;

protected:
    ~UiImageSource() = default;
};

// Retained drawing recorded by a canvas node in its own coordinates (points).
struct UiCanvasCommand
{
    enum class Type : uint8_t { Rect, Border, Gradient, Line, Polyline, Arc, Triangle, Text, Image };
    Type        type = Type::Rect;
    UiColor     color = 0;
    UiColor     color2 = 0;
    float       v[6] = {};
    uint32_t    first = 0, count = 0; // polyline points
    int         font = 0;
    bool        tabular = false;
    std::string text;                 // text, image path
};

// The game UI: a retained tree of nodes with flex layout, class styles with
// interaction states and transitions, pointer and gamepad navigation, and
// drawing into UiDrawLists. No D3D and no Lua: UiRenderer draws the result and
// the script bindings build the tree. Lengths are points; one point is
// Scale() pixels, so interfaces keep their proportions at any resolution.
//
// Frame: ProcessInput (events against what was last painted), node changes,
// Layout, canvas recording, Paint. Roots that did not change replay their
// recorded primitives.
class UiContext
{
public:
    explicit UiContext(UiFontLibrary& fonts, UiImageSource* images = nullptr);
    ~UiContext();
    UiContext(const UiContext&) = delete;
    UiContext& operator=(const UiContext&) = delete;

    UiFontLibrary& Fonts() { return m_fonts; }

    // --- Tree ---
    UiNodeId Create(UiNodeKind kind);
    // Attaches a detached node; index -1 appends. False for invalid ids and for a
    // parent inside the child's own subtree.
    bool AddChild(UiNodeId parent, UiNodeId child, int index = -1);
    // Shows a detached node as a top-level tree. Higher layers draw above and
    // take input first; a modal root blocks every root below it.
    bool AddRoot(UiNodeId node, int layer, bool modal);
    void Remove(UiNodeId node); // with its subtree
    bool Valid(UiNodeId node) const { return Find(node) != nullptr; }
    size_t NodeCount() const { return m_nodeCount; }
    void MoveChild(UiNodeId child, int index);

    void SetText(UiNodeId node, std::string_view text);
    const std::string& GetText(UiNodeId node) const;
    void SetVisible(UiNodeId node, bool visible);
    bool IsVisible(UiNodeId node) const; // the node and all its ancestors
    void SetClasses(UiNodeId node, std::vector<std::string> classes);
    bool SetStyle(UiNodeId node, UiState state, std::string_view property, const UiRawValue& value,
                  std::string& error);
    void UnsetStyle(UiNodeId node, UiState state, std::string_view property);
    // Checked and Disabled are set by the owner; the others follow input.
    void SetState(UiNodeId node, UiState state, bool on);
    void SetInteraction(UiNodeId node, uint32_t flags);
    void SetFocus(UiNodeId node); // 0 clears it; its events come with the next ProcessInput
    UiNodeId GetFocus() const { return m_focus; }

    // --- Styles ---
    // Replaces a class. Nodes using it restyle on the next Layout.
    void DefineClass(const std::string& name, UiRuleSet rules);
    void SetToken(const std::string& name, const UiRawValue& value);
    const UiTokens& Tokens() const { return m_tokens; }

    // --- Canvas ---
    struct Canvas
    {
        std::vector<UiCanvasCommand>* commands = nullptr; // null when the node is gone or no canvas
        std::vector<float>*           points = nullptr;   // x, y pairs of the polylines
    };
    Canvas GetCanvas(UiNodeId node);
    void ClearCanvas(UiNodeId node); // starts a new recording

    // --- Frame ---
    void SetView(float widthPixels, float heightPixels, float pixelsPerPoint);
    float Scale() const { return m_scale; }
    UiSize ViewSize() const { return { m_viewW / m_scale, m_viewH / m_scale }; }
    void ProcessInput(const UiInput& input, float dt);
    // Events of the last ProcessInput, in order. Handlers may change the tree.
    const std::vector<UiEvent>& Events() const { return m_events; }
    void Layout(float dt); // styles, layout and transitions
    void Paint(UiDrawList& out);

    // Laid-out box in points, relative to the view (scrolling included).
    UiRect GetRect(UiNodeId node) const;
    void ScrollTo(UiNodeId container, float offset);

    // The pointer is over an interactive node or being dragged, or a modal root is open.
    bool WantsMouse() const { return m_wantsMouse; }
    bool WantsKeyboard() const { return m_wantsKeyboard; } // a text field has focus or a modal root is open
    bool WantsText() const { return m_wantsText; }         // a text field has focus

private:
    struct Node;
    struct FlexItem;
    struct Transform;

    Node* Find(UiNodeId id) const;
    void Destroy(Node& node);
    void SetRoot(Node& node, Node* root);
    static void MarkPaint(Node& node);
    static void MarkLayout(Node& node);
    static void MarkStyle(Node& node);
    bool SetStateBit(Node& node, UiState state, bool on);

    void ResolveStyles(Node& node, const UiInheritedStyle& inherited, bool force);
    void ComputeStyle(Node& node, const UiInheritedStyle& inherited);
    UiTextStyle TextStyle(const Node& node) const;
    float LineHeight(const Node& node) const;
    UiSize MeasureText(Node& node, float maxWidth);
    // Border-box size within the available space (infinite: unconstrained).
    UiSize Measure(Node& node, float availW, float availH, uint8_t flags);
    UiSize MeasureContent(Node& node, float innerW, float innerH, bool definiteW, bool definiteH);
    void ResolveMain(Node& node, std::vector<FlexItem>& items, size_t first, size_t last, float mainAvail,
                     float crossAvail, bool definiteMain, bool definiteCross);
    void CollectItems(Node& node, std::vector<FlexItem>& items, float mainAvail, float crossAvail,
                      bool definiteMain, bool definiteCross);
    size_t LineEnd(const Node& node, const std::vector<FlexItem>& items, size_t first, float mainAvail) const;
    void Arrange(Node& node, const UiRect& rect);
    void ArrangeFlex(Node& node, const UiRect& inner);
    void PlaceAnchored(Node& node, const UiRect& box);

    void PaintNode(Node& node, const Transform& transform, const UiRect& clip, float opacity, UiDrawList& out);
    void PaintBox(Node& node, const Transform& transform, const UiRect& rect, const UiRect& clip, float opacity,
                  UiDrawList& out);
    void PaintText(Node& node, const Transform& transform, const UiRect& clip, float opacity, UiDrawList& out);
    void PaintCanvas(Node& node, const Transform& transform, const UiRect& clip, float opacity, UiDrawList& out);
    void PaintScrollbar(Node& node, const Transform& transform, const UiRect& clip, float opacity, UiDrawList& out);

    Node* HitTest(Node& node, float x, float y, uint32_t flags) const;
    Node* HitScroll(Node& node, float x, float y) const;
    Node* ModalRoot() const;
    bool Shown(const Node& node) const;
    static bool Enabled(const Node& node); // no ancestor is disabled either
    void ReleasePointer(); // ends a press or scrollbar drag without a click
    void Navigate(int dx, int dy);
    void MoveFocus(Node* node, bool byKeys);
    void CollectFocusable(Node& node, std::vector<Node*>& out) const;
    void ScrollIntoView(Node& node);
    void EditText(Node& node, const UiInput& input);
    void Emit(UiEvent::Type type, const Node& node, float x = 0.0f, float y = 0.0f);
    void EmitDrag(const Node& node);

    UiFontLibrary& m_fonts;
    UiImageSource* m_images;
    std::vector<std::unique_ptr<Node>> m_slots;
    std::vector<uint32_t> m_generations;
    std::vector<uint32_t> m_free;
    std::vector<Node*> m_roots; // draw order
    size_t m_nodeCount = 0;
    std::unordered_map<std::string, UiRuleSet> m_classes;
    UiTokens m_tokens;
    std::vector<UiNodeId> m_animating;
    std::vector<UiEvent> m_events;
    std::vector<UiEvent> m_queuedEvents; // raised between two ProcessInput calls

    float m_viewW = 1.0f, m_viewH = 1.0f, m_scale = 1.0f;
    uint32_t m_fontGeneration = 0;
    uint32_t m_rootOrder = 0;
    uint32_t m_layoutPass = 0;
    bool m_restyleAll = false;

    UiNodeId m_hover = 0;
    UiNodeId m_pressed = 0;
    UiNodeId m_scrollDrag = 0;
    float    m_scrollGrab = 0.0f;
    UiNodeId m_focus = 0;
    UiNodeId m_modal = 0;     // topmost visible modal root of the last ProcessInput
    bool     m_focusVisible = false;
    float    m_mouseX = 0.0f, m_mouseY = 0.0f;
    int      m_navX = 0, m_navY = 0;
    float    m_navRepeat = 0.0f;
    float    m_caretTime = 0.0f;
    bool     m_wantsMouse = false;
    bool     m_wantsKeyboard = false;
    bool     m_wantsText = false;
};

} // namespace SE
