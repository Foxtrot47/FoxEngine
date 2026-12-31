// Layout, styling, input and painting of the game UI (Engine/UI), without a
// device or scripts.

#include "Engine/UI/UiContext.h"
#include <cmath>
#include <cstdio>
#include <string>

using namespace SE;

namespace {

int g_failures = 0;

void Check(bool ok, const char* what)
{
    if (!ok)
    {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

void CheckNear(float actual, float expected, float tolerance, const char* what)
{
    if (std::fabs(actual - expected) > tolerance)
    {
        std::printf("FAIL: %s: expected %.3f, got %.3f\n", what, expected, actual);
        ++g_failures;
    }
}

struct Ui
{
    explicit Ui(UiFontLibrary& fonts, float width = 1000.0f, float height = 500.0f, float scale = 1.0f) : ctx(fonts)
    {
        ctx.SetView(width, height, scale);
    }

    UiNodeId Add(UiNodeId parent, UiNodeKind kind = UiNodeKind::Box)
    {
        const UiNodeId node = ctx.Create(kind);
        ctx.AddChild(parent, node);
        return node;
    }
    UiNodeId Root(float width, float height, int layer = 0, bool modal = false)
    {
        const UiNodeId node = ctx.Create(UiNodeKind::Box);
        Set(node, "width", width);
        Set(node, "height", height);
        ctx.AddRoot(node, layer, modal);
        return node;
    }
    void Set(UiNodeId node, const char* property, float value) { Set(node, property, UiRawValue::Number(value)); }
    void Set(UiNodeId node, const char* property, const char* value) { Set(node, property, UiRawValue::String(value)); }
    void Set(UiNodeId node, const char* property, const UiRawValue& value, UiState state = UiState::Base)
    {
        std::string error;
        if (!ctx.SetStyle(node, state, property, value, error))
            Check(false, error.c_str());
    }
    void Frame(const UiInput& input = {}, float dt = 1.0f / 60.0f)
    {
        ctx.ProcessInput(input, dt);
        events = ctx.Events();
        ctx.Layout(dt);
        list.Clear();
        ctx.Paint(list);
    }
    int Count(UiEvent::Type type, UiNodeId node) const
    {
        int count = 0;
        for (const UiEvent& event : events)
            count += event.type == type && event.node == node;
        return count;
    }

    UiContext ctx;
    UiDrawList list;
    std::vector<UiEvent> events;
};

UiInput Pointer(float x, float y)
{
    UiInput input;
    input.mouseX = x;
    input.mouseY = y;
    input.mouseMoved = true;
    return input;
}

UiInput Press(float x, float y)
{
    UiInput input = Pointer(x, y);
    input.mousePressed = input.mouseDown = true;
    return input;
}

UiInput Release(float x, float y)
{
    UiInput input = Pointer(x, y);
    input.mouseReleased = true;
    return input;
}

void TestFlexRow(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId row = ui.Root(600.0f, 100.0f);
    ui.Set(row, "direction", "row");
    ui.Set(row, "padding", 10.0f);
    ui.Set(row, "gap", 20.0f);
    const UiNodeId fixed = ui.Add(row), one = ui.Add(row), two = ui.Add(row);
    ui.Set(fixed, "width", 100.0f);
    ui.Set(one, "grow", 1.0f);
    ui.Set(two, "grow", 3.0f);
    ui.Frame();
    // 600 - 20 padding - 40 gaps - 100 fixed = 440 shared 1:3.
    CheckNear(ui.ctx.GetRect(one).x, 130.0f, 0.01f, "row: second child starts after the gap");
    CheckNear(ui.ctx.GetRect(one).w, 110.0f, 0.01f, "row: grow 1 share");
    CheckNear(ui.ctx.GetRect(two).w, 330.0f, 0.01f, "row: grow 3 share");
    CheckNear(ui.ctx.GetRect(two).h, 80.0f, 0.01f, "row: stretch fills the inner height");

    ui.ctx.SetVisible(two, false);
    ui.Frame();
    CheckNear(ui.ctx.GetRect(one).w, 460.0f, 0.01f, "row: a hidden child gives up its space and gap");
}

void TestAutoSizeAndAnchors(UiFontLibrary& fonts)
{
    Ui ui(fonts, 2000.0f, 1000.0f, 2.0f); // 1000 x 500 points
    const UiNodeId panel = ui.ctx.Create(UiNodeKind::Box);
    ui.ctx.AddRoot(panel, 0, false);
    ui.Set(panel, "anchor", "bottom_right");
    ui.Set(panel, "x", -10.0f);
    ui.Set(panel, "y", -20.0f);
    ui.Set(panel, "padding", 5.0f);
    const UiNodeId a = ui.Add(panel), b = ui.Add(panel);
    ui.Set(a, "width", 80.0f);
    ui.Set(a, "height", 30.0f);
    ui.Set(b, "height", 10.0f);
    const UiNodeId badge = ui.Add(panel);
    ui.Set(badge, "absolute", UiRawValue::Bool(true));
    ui.Set(badge, "anchor", "top_right");
    ui.Set(badge, "width", "50%");
    ui.Set(badge, "height", 4.0f);
    ui.Frame();
    const UiRect rect = ui.ctx.GetRect(panel);
    CheckNear(rect.w, 90.0f, 0.01f, "auto width wraps the widest child");
    CheckNear(rect.h, 50.0f, 0.01f, "auto height sums a column, absolute children excluded");
    CheckNear(rect.x, 1000.0f - 90.0f - 10.0f, 0.01f, "bottom_right anchor x");
    CheckNear(rect.y, 500.0f - 50.0f - 20.0f, 0.01f, "bottom_right anchor y");
    CheckNear(ui.ctx.GetRect(b).w, 80.0f, 0.01f, "a column stretches auto-width children");
    CheckNear(ui.ctx.GetRect(badge).x, rect.x + 45.0f, 0.01f, "absolute child uses its parent's box");
}

void TestWrapAndText(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId grid = ui.Root(250.0f, 400.0f);
    ui.Set(grid, "direction", "row");
    ui.Set(grid, "wrap", UiRawValue::Bool(true));
    ui.Set(grid, "gap", 10.0f);
    ui.Set(grid, "align", "start");
    UiNodeId cells[3];
    for (UiNodeId& cell : cells)
    {
        cell = ui.Add(grid);
        ui.Set(cell, "width", 100.0f);
        ui.Set(cell, "height", 40.0f);
    }
    ui.Frame();
    CheckNear(ui.ctx.GetRect(cells[1]).x, 110.0f, 0.01f, "wrap: two cells fit the first line");
    CheckNear(ui.ctx.GetRect(cells[2]).x, 0.0f, 0.01f, "wrap: the third starts a line");
    CheckNear(ui.ctx.GetRect(cells[2]).y, 50.0f, 0.01f, "wrap: lines keep the gap");

    const UiNodeId column = ui.Root(120.0f, 300.0f);
    const UiNodeId text = ui.Add(column, UiNodeKind::Text), after = ui.Add(column);
    ui.Set(after, "height", 5.0f);
    ui.ctx.SetText(text, "several words that need more than one line");
    ui.Frame();
    const float oneLine = ui.ctx.GetRect(text).h;
    ui.Set(text, "text_wrap", UiRawValue::Bool(true));
    ui.Frame();
    Check(ui.ctx.GetRect(text).h > oneLine * 1.9f, "wrapped text grows taller");
    CheckNear(ui.ctx.GetRect(after).y, ui.ctx.GetRect(text).h, 0.01f, "siblings move below wrapped text");
}

void TestTabularDigits(UiFontLibrary& fonts)
{
    UiTextStyle style;
    style.font = fonts.Find("default");
    style.pixelSize = 32;
    style.tabular = true;
    CheckNear(fonts.MeasureLine(style, "1:11.111"), fonts.MeasureLine(style, "8:08.088"), 0.01f,
              "tabular digits share a width");
}

void TestStatesAndTransition(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    ui.ctx.SetToken("accent", UiRawValue::String("#ff0000"));
    UiRuleSet button;
    std::string error;
    button.Set(UiState::Base, "background", UiRawValue::String("#000000"), error);
    button.Set(UiState::Hover, "background", UiRawValue::String("$accent"), error);
    button.Set(UiState::Hover, "color", UiRawValue::String("#00ff00"), error);
    ui.ctx.DefineClass("button", button);
    const UiNodeId node = ui.Root(100.0f, 50.0f);
    ui.ctx.SetClasses(node, { "button" });
    ui.ctx.SetInteraction(node, UiInteract_Click);
    const UiNodeId label = ui.Add(node, UiNodeKind::Text);
    ui.ctx.SetText(label, "I");
    ui.Frame();
    ui.Frame(Pointer(10.0f, 10.0f));
    Check(ui.list.instances[0].color0 == UiRgba(255, 0, 0), "hover style applies with its token");
    Check(ui.list.instances[1].color0 == UiRgba(0, 255, 0), "a state's colour reaches the label");
    ui.ctx.SetToken("accent", UiRawValue::String("#0000ff"));
    ui.Frame(Pointer(10.0f, 10.0f));
    Check(ui.list.instances[0].color0 == UiRgba(0, 0, 255), "a theme change restyles live nodes");

    ui.Set(node, "transition", 1.0f);
    ui.Frame(Pointer(10.0f, 10.0f));
    ui.Frame(Pointer(500.0f, 400.0f), 0.1f);
    const uint32_t blue = (ui.list.instances[0].color0 >> 16) & 255;
    Check(blue > 0 && blue < 255, "a transition passes through intermediate colours");
    for (int i = 0; i < 12; ++i)
        ui.Frame(Pointer(500.0f, 400.0f), 0.1f);
    Check(ui.list.instances[0].color0 == UiRgba(0, 0, 0), "a transition ends on the target");

    Check(!ui.ctx.SetStyle(node, UiState::Base, "colour", UiRawValue::Number(1), error), "unknown properties are refused");
    Check(!ui.ctx.SetStyle(node, UiState::Base, "width", UiRawValue::String("wide"), error), "bad values are refused");
}

void TestClicksAndModal(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId below = ui.Root(200.0f, 200.0f);
    ui.ctx.SetInteraction(below, UiInteract_Click);
    ui.Frame();
    ui.Frame(Press(50.0f, 50.0f));
    ui.Frame(Release(50.0f, 50.0f));
    Check(ui.Count(UiEvent::Type::Click, below) == 1, "press and release click");
    ui.Frame(Press(50.0f, 50.0f));
    ui.Frame(Release(500.0f, 50.0f));
    Check(ui.Count(UiEvent::Type::Click, below) == 0, "releasing elsewhere does not click");

    const UiNodeId modal = ui.Root(100.0f, 100.0f, 5, true);
    ui.Set(modal, "anchor", "center");
    ui.Frame();
    UiInput cancel;
    cancel.cancel = true;
    ui.Frame(cancel);
    Check(ui.Count(UiEvent::Type::Cancel, modal) == 0, "the key that opened a modal does not close it");
    ui.Frame(cancel);
    Check(ui.Count(UiEvent::Type::Cancel, modal) == 1, "cancel reaches the modal root");
    ui.Frame(Press(50.0f, 50.0f));
    ui.Frame(Release(50.0f, 50.0f));
    Check(ui.events.empty(), "a modal root blocks the roots below it");
    Check(ui.ctx.WantsMouse() && ui.ctx.WantsKeyboard(), "a modal root takes mouse and keyboard");
    ui.ctx.Remove(modal);
    ui.Frame(Pointer(500.0f, 400.0f));
    Check(!ui.ctx.WantsMouse(), "nothing wants the mouse away from the UI");
}

void TestNavigation(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId menu = ui.Root(300.0f, 120.0f, 0, true);
    ui.Set(menu, "overflow", "scroll");
    UiNodeId items[6];
    for (UiNodeId& item : items)
    {
        item = ui.Add(menu);
        ui.Set(item, "height", 50.0f);
        ui.ctx.SetInteraction(item, UiInteract_Click | UiInteract_Focus);
    }
    ui.ctx.SetInteraction(items[1], UiInteract_Focus | UiInteract_Adjust);
    ui.ctx.SetState(items[2], UiState::Disabled, true);
    ui.Frame();
    ui.Frame();
    UiInput down, idle, right, accept;
    down.down = true;
    right.right = true;
    accept.accept = true;
    const auto step = [&](const UiInput& input) { ui.Frame(input); const auto e = ui.events; ui.Frame(idle); ui.events = e; };
    step(down);
    Check(ui.ctx.GetFocus() == items[0], "the first direction focuses the first item");
    step(down);
    Check(ui.ctx.GetFocus() == items[1], "down moves to the next item");
    step(right);
    Check(ui.Count(UiEvent::Type::Adjust, items[1]) == 1, "left and right adjust a slider");
    step(down);
    Check(ui.ctx.GetFocus() == items[3], "disabled items are skipped");
    step(accept);
    Check(ui.Count(UiEvent::Type::Click, items[3]) == 1, "accept clicks the focused item");
    step(down);
    step(down);
    for (int i = 0; i < 120; ++i)
        ui.Frame(idle);
    const UiRect last = ui.ctx.GetRect(items[5]);
    Check(ui.ctx.GetFocus() == items[5] && last.y >= 0.0f && last.y + last.h <= 120.5f,
          "focus scrolls an item into view");
    ui.ctx.ScrollTo(menu, 1e6f);
    for (int i = 0; i < 120; ++i)
        ui.Frame(idle);
    CheckNear(ui.ctx.GetRect(items[5]).y + 50.0f, 120.0f, 0.5f, "scrolling stops at the end");
}

void TestTextInput(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId form = ui.Root(300.0f, 40.0f);
    const UiNodeId field = ui.Add(form, UiNodeKind::Input);
    ui.Set(field, "height", 40.0f);
    ui.ctx.SetInteraction(field, UiInteract_Click | UiInteract_Focus);
    ui.Frame();
    ui.Frame(Press(10.0f, 10.0f));
    ui.Frame(Release(10.0f, 10.0f));
    Check(ui.ctx.WantsKeyboard(), "a focused field takes the keyboard");
    UiInput type;
    type.text = "a\xC3\xA9z"; // a, e-acute, z
    ui.Frame(type);
    Check(ui.Count(UiEvent::Type::Change, field) == 1, "typing reports a change");
    UiInput left, backspace, submit;
    left.caretLeft = true;
    backspace.backspace = true;
    submit.enter = submit.accept = true;
    ui.Frame(left);
    ui.Frame(backspace);
    Check(ui.ctx.GetText(field) == "az", "backspace removes a whole character before the caret");
    ui.Frame(submit);
    Check(ui.Count(UiEvent::Type::Submit, field) == 1 && ui.Count(UiEvent::Type::Click, field) == 0, "enter submits");
}

void TestPaint(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId clip = ui.Root(100.0f, 50.0f);
    ui.Set(clip, "overflow", "hidden");
    const UiNodeId wide = ui.Add(clip), outside = ui.Add(clip);
    ui.Set(wide, "background", "#ffffff");
    ui.Set(wide, "height", 50.0f);
    ui.Set(outside, "background", "#ffffff");
    ui.Set(outside, "height", 50.0f);
    ui.Set(outside, "margin", 5.0f);
    ui.Frame();
    Check(ui.list.instances.size() == 1, "children outside a clip are not drawn");
    ui.Set(clip, "opacity", 0.0f);
    ui.Frame();
    Check(ui.list.instances.empty(), "transparent trees draw nothing");

    UiDrawList list;
    const UiRect view = { 0.0f, 0.0f, 100.0f, 100.0f };
    const float square[4] = {};
    UiRectStyle style;
    style.fill = style.fillEnd = UiRgba(1, 2, 3);
    list.Rect(view, style, view);
    list.Image(view, { 0, 0, 1, 1 }, 7, UiRgba(255, 255, 255), square, view);
    list.Line(0, 0, 10, 10, 2, UiRgba(255, 255, 255), view);
    Check(list.batches.size() == 1, "shapes and one image share a draw call");
    list.Image(view, { 0, 0, 1, 1 }, 8, UiRgba(255, 255, 255), square, view);
    Check(list.batches.size() == 2 && list.batches[0].count == 3, "another image starts a batch");
}

void TestRemovedAndInterruptedPress(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId root = ui.Root(100.0f, 100.0f);
    const UiNodeId button = ui.Add(root);
    ui.Set(button, "height", 50.0f);
    ui.ctx.SetInteraction(button, UiInteract_Click | UiInteract_Drag);
    ui.Frame();
    ui.Frame(Press(10.0f, 10.0f));
    Check(ui.ctx.WantsMouse(), "a press wants the mouse");
    ui.ctx.Remove(button);
    ui.Frame(Pointer(500.0f, 400.0f));
    Check(!ui.ctx.WantsMouse(), "removing a pressed node lets the mouse go");

    // A scrollbar dragged while a modal opens, and a press.
    const UiNodeId list = ui.Root(100.0f, 100.0f, 1);
    ui.Set(list, "overflow", "scroll");
    const UiNodeId tall = ui.Add(list);
    ui.Set(tall, "height", 1000.0f);
    ui.Frame();
    ui.Frame(Press(98.0f, 5.0f));
    const UiNodeId modal = ui.Root(50.0f, 50.0f, 5, true);
    ui.Set(modal, "anchor", "center");
    ui.Frame();
    UiInput drag = Pointer(98.0f, 60.0f);
    drag.mouseDown = true;
    ui.Frame(drag);
    ui.Frame(drag);
    CheckNear(ui.ctx.GetRect(tall).y, 0.0f, 0.01f, "a modal ends a scrollbar drag below it");
    ui.ctx.Remove(modal);
    ui.ctx.Remove(list);

    const UiNodeId handle = ui.Add(root);
    ui.Set(handle, "height", 50.0f);
    ui.ctx.SetInteraction(handle, UiInteract_Drag);
    ui.Set(handle, "background", "#000000");
    ui.Set(handle, "background", UiRawValue::String("#ffffff"), UiState::Pressed);
    ui.Frame();
    ui.Frame(Press(10.0f, 10.0f));
    Check(ui.list.instances[0].color0 == UiRgba(255, 255, 255), "pressed style shows");
    const UiNodeId second = ui.Root(50.0f, 50.0f, 5, true);
    ui.Frame();
    ui.Frame(drag);
    Check(ui.Count(UiEvent::Type::Release, handle) + ui.Count(UiEvent::Type::Drag, handle) <= 1,
          "an interrupted drag reports its end once");
    ui.Frame(drag);
    Check(ui.list.instances[0].color0 == UiRgba(0, 0, 0), "a modal clears the pressed look");
    ui.ctx.Remove(second);
}

void TestDisabledAncestor(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId root = ui.Root(100.0f, 100.0f);
    const UiNodeId widget = ui.Add(root), part = ui.Add(widget);
    ui.Set(part, "height", 50.0f);
    ui.ctx.SetInteraction(part, UiInteract_Drag | UiInteract_Focus);
    ui.Frame();
    ui.Frame(Press(10.0f, 10.0f));
    Check(ui.Count(UiEvent::Type::Drag, part) == 1, "an enabled part drags");
    ui.ctx.SetState(widget, UiState::Disabled, true);
    UiInput drag = Pointer(60.0f, 10.0f);
    drag.mouseDown = true;
    ui.Frame(drag);
    Check(ui.Count(UiEvent::Type::Drag, part) == 0 && ui.Count(UiEvent::Type::Release, part) == 1,
          "disabling an ancestor ends the drag");
    Check(ui.ctx.GetFocus() == 0, "and takes the focus");
    ui.Frame(Press(10.0f, 10.0f));
    Check(ui.events.empty(), "parts of a disabled widget take no input");
}

void TestLayoutEdges(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId narrow = ui.Root(100.0f, 100.0f);
    const UiNodeId child = ui.Add(narrow), inner = ui.Add(child);
    ui.Set(child, "margin", 60.0f); // 120 of 100 points
    ui.Set(inner, "width", 40.0f);
    ui.Set(inner, "height", 10.0f);
    ui.Frame();
    CheckNear(ui.ctx.GetRect(child).w, 0.0f, 0.01f, "margins wider than the parent leave no width");

    // An auto-height row in a finite column: the child's 100% height has nothing to refer to.
    const UiNodeId column = ui.Root(200.0f, 400.0f);
    const UiNodeId row = ui.Add(column);
    ui.Set(row, "direction", "row");
    const UiNodeId grown = ui.Add(row), full = ui.Add(grown), text = ui.Add(full);
    ui.Set(grown, "grow", 1.0f);
    ui.Set(full, "height", "100%");
    ui.Set(text, "height", 30.0f);
    ui.Frame();
    CheckNear(ui.ctx.GetRect(row).h, 30.0f, 0.01f, "a growing item does not inflate an auto-height row");

    const UiNodeId bar = ui.Root(100.0f, 10.0f);
    ui.Set(bar, "overflow", "scroll");
    const UiNodeId content = ui.Add(bar);
    ui.Set(content, "height", 100.0f);
    ui.Frame();
    ui.ctx.ScrollTo(bar, 90.0f);
    for (int i = 0; i < 60; ++i)
        ui.Frame();
    const UiInstance& thumb = ui.list.instances.back();
    Check(thumb.rect[1] >= 0.0f && thumb.rect[1] + thumb.rect[3] <= 10.01f, "the thumb stays inside a short bar");
}

void TestCyclesAndQueuedFocus(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId a = ui.ctx.Create(UiNodeKind::Box), b = ui.ctx.Create(UiNodeKind::Box);
    const UiNodeId c = ui.ctx.Create(UiNodeKind::Box);
    Check(ui.ctx.AddChild(a, b) && ui.ctx.AddChild(b, c), "a detached chain builds");
    Check(!ui.ctx.AddChild(c, a) && !ui.ctx.AddChild(a, a), "a node cannot go below itself");

    const UiNodeId root = ui.Root(100.0f, 100.0f);
    const UiNodeId field = ui.Add(root);
    ui.ctx.SetInteraction(field, UiInteract_Focus);
    ui.Frame();
    ui.ctx.SetFocus(field);
    ui.Frame();
    Check(ui.Count(UiEvent::Type::Focus, field) == 1, "focus set by its owner is reported");
    ui.Frame();
    Check(ui.events.empty(), "once");
}

void TestTreeReuse(UiFontLibrary& fonts)
{
    Ui ui(fonts);
    const UiNodeId root = ui.Root(100.0f, 100.0f);
    const UiNodeId child = ui.Add(root);
    ui.Add(child);
    ui.ctx.Remove(child);
    Check(!ui.ctx.Valid(child) && ui.ctx.NodeCount() == 1, "removing a node removes its subtree");
    const UiNodeId next = ui.Add(root);
    Check(next != child && !ui.ctx.Valid(child), "a reused slot gets a new id");
    ui.Frame();
}

} // namespace

int main()
{
    UiFontLibrary fonts;
    if (!fonts.LoadDefaults())
        return 1;
    TestFlexRow(fonts);
    TestAutoSizeAndAnchors(fonts);
    TestWrapAndText(fonts);
    TestTabularDigits(fonts);
    TestStatesAndTransition(fonts);
    TestClicksAndModal(fonts);
    TestNavigation(fonts);
    TestTextInput(fonts);
    TestPaint(fonts);
    TestTreeReuse(fonts);
    TestRemovedAndInterruptedPress(fonts);
    TestDisabledAncestor(fonts);
    TestLayoutEdges(fonts);
    TestCyclesAndQueuedFocus(fonts);
    if (g_failures == 0)
        std::printf("UiTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
