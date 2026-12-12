#pragma once
#include <string>
#include <vector>
#include <imgui.h>

// UE-style property grid for the Details panel: collapsible category bands
// over a two-column table (resizable label column, value column filling the
// rest). Every editable row carries a reset-to-default arrow, shown only
// when the value differs from its default.
//
// Search filters rows: a row shows when its label or the name/keywords of a
// category it sits in match; categories without a matching row are hidden
// and matching ones are forced open (their stored open state is kept).
//
// Widgets keep ImGui's edited/active semantics, so PropertyUndoTracker turns
// one gesture into one undo entry; the reset arrow and EditButton mark their
// item edited.
//
//   PropertyGrid::Begin("details", &filter);
//   if (PropertyGrid::BeginCategory("Light")) { PropertyGrid::Float(...); }
//   PropertyGrid::EndCategory();   // always, also when BeginCategory was false
//   PropertyGrid::End();
namespace Editor::PropertyGrid {

struct CategoryOptions
{
    const char* icon     = nullptr; // Material icon glyph before the name
    const char* keywords = nullptr; // extra search terms matching the whole category
    const char* tooltip  = nullptr;
    bool        defaultOpen = true;
    int         idSuffix = 0;       // disambiguates categories sharing a name (e.g. two scripts)
    // Right-aligned header icon buttons; EndCategory reports the pressed one.
    // The arrays must outlive EndCategory.
    const char* const* buttonIcons    = nullptr;
    const char* const* buttonTooltips = nullptr;
    int                buttonCount    = 0;
};

// One grid per window section; filter may be null (no search).
void Begin(const char* id, const ImGuiTextFilter* filter);
void End();
// True while the search box has text.
bool Filtering();

// Categories nest (sub-categories indent). Returns false when collapsed
// (skip its rows); EndCategory must always be called and returns the index
// of the header button pressed this frame, or -1.
bool BeginCategory(const char* name, const CategoryOptions& options = {});
int  EndCategory();

// --- Custom rows ---------------------------------------------------------------
// Starts a row: draws the label and moves to the value cell. Returns false
// when the row is filtered out or collapsed; call EndRow only after true.
bool  BeginRow(const char* label, const char* tooltip = nullptr);
void  EndRow();
// Width left for the value widget(s) of the current row, keeping the reset slot.
float ValueWidth();
// The row's reset arrow (drawn only when show). Returns true when pressed;
// the item is then marked edited.
bool  ResetButton(bool show);
// Content spanning the whole grid width (messages, wide buttons). False when
// filtered out or collapsed; keywords (or the category) must match a search.
bool  FullWidth(const char* keywords = nullptr);

// --- Value widgets (inside a row) ---------------------------------------------------
// n (1..4) drag fields with coloured component markers filling width (0 = ValueWidth).
bool VectorInput(const char* id, float* v, int n, float speed, float vMin = 0.0f,
                 float vMax = 0.0f, const char* format = "%.3f", float width = 0.0f);
// Three-component scale input (respects the uniform-scale lock state).
bool ScaleInput(const char* id, float* v, float speed, float vMin = 0.0f);
// n = 3 or 4; hdr allows values above 1 (linear light colours).
bool ColorInput(const char* id, float* rgba, int n, bool hdr);
// Editable file path with an in-editor Assets picker popup, native Windows
// browse dialog, and Content Browser drag-and-drop target (width 0 = ValueWidth).
bool FileInput(const char* id, std::string& path,
               const std::vector<std::string>& extensions = {},
               const char* tooltip = nullptr, float width = 0.0f);

// --- Complete rows (label, widget, reset arrow) -------------------------------------
// Each returns true when the value changed this frame (including a reset).
bool Float(const char* label, float& v, float def, float speed = 0.01f, float vMin = 0.0f,
           float vMax = 0.0f, const char* format = "%.3f", ImGuiSliderFlags flags = 0,
           const char* tooltip = nullptr);
bool Slider(const char* label, float& v, float def, float vMin, float vMax,
            const char* format = "%.3f", ImGuiSliderFlags flags = 0, const char* tooltip = nullptr);
bool Int(const char* label, int& v, int def, float speed = 0.2f, int vMin = 0, int vMax = 0,
         const char* tooltip = nullptr);
bool SliderInt(const char* label, int& v, int def, int vMin, int vMax, const char* tooltip = nullptr);
bool Bool(const char* label, bool& v, bool def, const char* tooltip = nullptr);
bool Combo(const char* label, int& v, int def, const char* const items[], int count,
           const char* tooltip = nullptr);
bool Color(const char* label, float* rgba, int n, const float* def, bool hdr,
           const char* tooltip = nullptr);
bool Vector(const char* label, float* v, int n, const float* def, float speed,
            float vMin = 0.0f, float vMax = 0.0f, const char* format = "%.3f",
            const char* tooltip = nullptr);
bool Scale(const char* label, float* v, const float* def, float speed, float vMin = 0.0f,
           const char* tooltip = nullptr);

// Read-only rows.
void Text(const char* label, const char* value, const char* tooltip = nullptr);
void TextF(const char* label, const char* format, ...) IM_FMTARGS(2);
// A file path, elided from the left so the file name stays visible; the
// full path shows as tooltip.
void Path(const char* label, const std::string& path);

// A button row. Button is an action (not an entity edit); EditButton marks
// the item edited so the Details undo tracker records what it changed.
bool Button(const char* label, const char* text, const char* tooltip = nullptr);
bool EditButton(const char* label, const char* text, const char* tooltip = nullptr);

} // namespace Editor::PropertyGrid
