#include "EditorOutliner.h"
#include "EditorEntityOps.h"
#include "EditorGizmo.h"
#include "EditorIcons.h"
#include "EditorScripts.h"
#include "EditorUndo.h"
#include "EditorWidgets.h"

#include "Engine/Renderer/ReflectionProbes.h"
#include "Engine/Scene/SceneRuntime.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace Editor {

namespace {

using Kind = Selection::Kind;

// Outliner groups. Level holds the camera and sun directly under the World
// row; every other category is a collapsible folder.
enum class Category { Level, Lighting, Reflection, Geometry, Effects, Markers, Actors, Count };
constexpr int k_categoryCount = static_cast<int>(Category::Count);

const char* const k_categoryNames[k_categoryCount] = {
    "Level (Camera, Sun)", "Lighting", "Reflection", "Geometry", "Effects", "Markers", "Actors"
};

struct CategoryKinds
{
    Kind kinds[2];
    int  count;
};

CategoryKinds KindsOf(Category category)
{
    switch (category)
    {
    case Category::Level:      return { { Kind::Camera, Kind::Sun }, 2 };
    case Category::Lighting:   return { { Kind::PointLight, Kind::SpotLight }, 2 };
    case Category::Reflection: return { { Kind::ReflectionProbe, Kind::None }, 1 };
    case Category::Geometry:   return { { Kind::Mesh, Kind::Object }, 2 };
    case Category::Effects:    return { { Kind::Emitter, Kind::Decal }, 2 };
    case Category::Markers:    return { { Kind::Empty, Kind::None }, 1 };
    case Category::Actors:     return { { Kind::Actor, Kind::None }, 1 };
    default:                   return { { Kind::None, Kind::None }, 0 };
    }
}

Category CategoryOf(Kind kind)
{
    switch (kind)
    {
    case Kind::PointLight:
    case Kind::SpotLight:       return Category::Lighting;
    case Kind::ReflectionProbe: return Category::Reflection;
    case Kind::Mesh:
    case Kind::Object:          return Category::Geometry;
    case Kind::Emitter:
    case Kind::Decal:           return Category::Effects;
    case Kind::Empty:           return Category::Markers;
    case Kind::Actor:
    case Kind::ActorPart:       return Category::Actors;
    default:                    return Category::Level;
    }
}

// One line of the flattened, visible tree (rebuilt every frame into a
// reused vector): the World root, a category folder or an entity.
struct Row
{
    Selection entity;
    Category  folder   = Category::Level;
    bool      isFolder = false;
    int       depth    = 0;
};

// Inline-rename state for the row being edited (at most one at a time).
struct RenameState
{
    Selection::Kind kind  = Selection::Kind::None;
    int             index = -1;
    char            buf[128] = {};
    bool            takeFocus = false;
};

struct RenameCommit
{
    bool        pending = false;
    Selection   target;
    std::string name;
};

RenameState     s_rename;
ImGuiTextFilter s_filter;
// Play mode: rows stay selectable for inspection, but nothing is editable.
bool            s_readOnly = false;

bool             s_worldOpen = true;
bool             s_folderOpen[k_categoryCount]    = { true, true, true, true, true, true, true };
bool             s_categoryShown[k_categoryCount] = { true, true, true, true, true, true, true };
int              s_folderCounts[k_categoryCount]  = {};
std::vector<uint8_t> s_actorOpen;
std::vector<Row> s_rows;
// Shift+click / Shift+arrow ranges start here (last plain or Ctrl click).
Selection        s_anchor;
// Primary at the end of the last draw: a different primary at the next draw
// was selected elsewhere (viewport pick) and gets scrolled into view.
Selection        s_lastPrimary;
Selection        s_scrollTarget;
bool             s_openEntityMenu = false;
bool             s_openFolderMenu = false;
Category         s_menuFolder     = Category::Level;

void BeginRename(Selection::Kind kind, int index, const std::string& current)
{
    s_rename.kind  = kind;
    s_rename.index = index;
    snprintf(s_rename.buf, sizeof(s_rename.buf), "%s", current.c_str());
    s_rename.takeFocus = true;
}

// File name of an actor class path without directory and ".lua".
const char* ClassStem(const std::string& path, char* buf, size_t size)
{
    const size_t slash = path.find_last_of('/');
    const char* stem = path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
    size_t len = strlen(stem);
    if (len > 4 && strcmp(stem + len - 4, ".lua") == 0)
        len -= 4;
    if (len == 0)
        return "Actor";
    snprintf(buf, size, "%.*s", static_cast<int>(len), stem);
    return buf;
}

bool IsPlane(const SE::SceneRuntime& scene, const Selection& s)
{
    using ObjType = SE::SceneDescriptor::SceneObject::Type;
    return s.kind == Kind::Object && s.index >= 0 &&
           s.index < static_cast<int>(scene.sceneObjects.size()) &&
           scene.sceneObjects[s.index].def.type == ObjType::Plane;
}

const SE::SceneRuntime::ActorPart* FindActorPart(const SE::SceneRuntime& scene, const Selection& s)
{
    if (s.kind != Kind::ActorPart || s.index < 0 ||
        s.index >= static_cast<int>(scene.actors.size()))
        return nullptr;
    const auto& parts = scene.actors[s.index].parts;
    if (s.part < 0 || s.part >= static_cast<int>(parts.size()))
        return nullptr;
    return &parts[s.part];
}

bool IsActorOpen(const SE::SceneRuntime& scene, int index)
{
    return index >= 0 && index < static_cast<int>(scene.actors.size()) &&
           index < static_cast<int>(s_actorOpen.size()) && s_actorOpen[index] != 0;
}

void SetActorOpen(const SE::SceneRuntime& scene, int index, bool open)
{
    if (index < 0 || index >= static_cast<int>(scene.actors.size()))
        return;
    if (s_actorOpen.size() < scene.actors.size())
        s_actorOpen.resize(scene.actors.size(), 0);
    s_actorOpen[index] = open ? 1 : 0;
}

const char* PartTypeLabel(SE::ActorComponentType type)
{
    using Type = SE::ActorComponentType;
    switch (type)
    {
    case Type::Mesh:            return "Static Mesh";
    case Type::PointLight:      return "Point Light";
    case Type::ParticleEmitter: return "Particle Emitter";
    case Type::Box:             return "Box";
    case Type::Sphere:          return "Sphere";
    default:                    return "Component";
    }
}

// Allocation-free variants of EntityTypeName/EntityDisplayName for the
// per-frame row and filter paths: the returned text lives in the scene or buf.
const char* TypeLabel(const SE::SceneRuntime& scene, const Selection& s, char* buf, size_t size)
{
    switch (s.kind)
    {
    case Kind::World:           return "World";
    case Kind::Camera:          return "Camera";
    case Kind::Sun:             return "Directional Light";
    case Kind::PointLight:      return "Point Light";
    case Kind::SpotLight:       return "Spot Light";
    case Kind::Mesh:            return "Static Mesh";
    case Kind::Object:          return IsPlane(scene, s) ? "Plane" : "Sphere";
    case Kind::Emitter:         return "Particle Emitter";
    case Kind::Empty:           return "Empty";
    case Kind::Decal:           return "Decal";
    case Kind::ReflectionProbe: return "Reflection Probe";
    case Kind::Actor:
        if (s.index >= 0 && s.index < static_cast<int>(scene.actors.size()))
            return ClassStem(scene.actors[s.index].def.actorClass, buf, size);
        return "Actor";
    case Kind::ActorPart:
        if (const auto* part = FindActorPart(scene, s))
            return PartTypeLabel(part->def.type);
        return "Component";
    default:                    return "";
    }
}

const char* DisplayLabel(SE::SceneRuntime& scene, const Selection& s, char* buf, size_t size)
{
    switch (s.kind)
    {
    case Kind::World:
        return scene.currentDesc.name.empty() ? "World" : scene.currentDesc.name.c_str();
    case Kind::Camera:
        return scene.currentDesc.camera.name.empty() ? "Camera"
                                                     : scene.currentDesc.camera.name.c_str();
    case Kind::Sun:
        return scene.currentDesc.sun.name.empty() ? "Sun" : scene.currentDesc.sun.name.c_str();
    case Kind::ActorPart:
        if (const auto* part = FindActorPart(scene, s))
            return part->def.name.empty() ? PartTypeLabel(part->def.type) : part->def.name.c_str();
        return "Component";
    default:
        break;
    }
    if (const std::string* name = EntityName(scene, s.kind, s.index); name && !name->empty())
        return name->c_str();
    char type[96];
    snprintf(buf, size, "%s %d", TypeLabel(scene, s, type, sizeof(type)), s.index + 1);
    return buf;
}

bool PassesFilter(SE::SceneRuntime& scene, const Selection& s)
{
    if (!s_filter.IsActive())
        return true;
    char nameBuf[128], typeBuf[96], text[256];
    snprintf(text, sizeof(text), "%s %s", DisplayLabel(scene, s, nameBuf, sizeof(nameBuf)),
             TypeLabel(scene, s, typeBuf, sizeof(typeBuf)));
    return s_filter.PassFilter(text);
}

void BuildRows(SE::SceneRuntime& scene)
{
    s_rows.clear();
    const bool filtering = s_filter.IsActive();
    s_rows.push_back({ { Kind::World, 0 }, Category::Level, false, 0 });
    if (!s_worldOpen && !filtering)
        return;

    if (s_categoryShown[static_cast<int>(Category::Level)])
        for (Kind kind : { Kind::Camera, Kind::Sun })
            if (PassesFilter(scene, { kind, 0 }))
                s_rows.push_back({ { kind, 0 }, Category::Level, false, 1 });

    for (int c = static_cast<int>(Category::Lighting); c < k_categoryCount; ++c)
    {
        s_folderCounts[c] = 0;
        if (!s_categoryShown[c])
            continue;
        const Category category = static_cast<Category>(c);
        const size_t folderRow = s_rows.size();
        s_rows.push_back({ {}, category, true, 1 });
        // A search shows every match regardless of collapsed folders.
        const bool open = s_folderOpen[c] || filtering;
        const CategoryKinds group = KindsOf(category);
        int count = 0;
        for (int k = 0; k < group.count; ++k)
        {
            const int n = EntityCount(scene, group.kinds[k]);
            for (int i = 0; i < n; ++i)
            {
                const Selection rowSel{ group.kinds[k], i };
                const bool matches = PassesFilter(scene, rowSel);
                bool anyPartMatches = false;
                if (group.kinds[k] == Kind::Actor && filtering)
                {
                    const int partCount = static_cast<int>(scene.actors[i].parts.size());
                    for (int p = 0; p < partCount; ++p)
                        if (PassesFilter(scene, { Kind::ActorPart, i, p }))
                        {
                            anyPartMatches = true;
                            break;
                        }
                }
                if (!matches && !anyPartMatches)
                    continue;
                ++count;
                if (!open)
                    continue;
                s_rows.push_back({ rowSel, category, false, 2 });
                if (group.kinds[k] == Kind::Actor)
                {
                    const int partCount = static_cast<int>(scene.actors[i].parts.size());
                    const bool actorOpen = (filtering && anyPartMatches) || IsActorOpen(scene, i);
                    if (actorOpen && partCount > 0)
                    {
                        for (int p = 0; p < partCount; ++p)
                        {
                            const Selection partSel{ Kind::ActorPart, i, p };
                            if (!filtering || matches || PassesFilter(scene, partSel))
                                s_rows.push_back({ partSel, category, false, 3 });
                        }
                    }
                }
            }
        }
        if (count == 0)
            s_rows.resize(folderRow);
        s_folderCounts[c] = count;
    }
}

int FindRow(const Selection& s)
{
    if (s.kind == Kind::None)
        return -1;
    for (int r = 0; r < static_cast<int>(s_rows.size()); ++r)
        if (!s_rows[r].isFolder && s_rows[r].entity == s)
            return r;
    return -1;
}

bool IsRangeSelectable(const Row& row)
{
    return !row.isFolder && row.entity.kind != Kind::World;
}

// Adds rows from..to (inclusive, either direction) so `to` ends primary.
void SelectRange(SelectionSet& sel, int from, int to)
{
    const int step = to >= from ? 1 : -1;
    for (int r = from;; r += step)
    {
        if (IsRangeSelectable(s_rows[r]))
            sel.Add(s_rows[r].entity);
        if (r == to)
            break;
    }
}

// Click = Set, Ctrl+click = Toggle, Shift+click = range from the anchor
// (Ctrl+Shift adds the range to the selection).
void HandleRowClick(SelectionSet& sel, const Selection& s, int row)
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyShift)
    {
        const int anchorRow = FindRow(s_anchor);
        if (anchorRow >= 0 && IsRangeSelectable(s_rows[row]))
        {
            if (!io.KeyCtrl)
                sel.Clear();
            SelectRange(sel, anchorRow, row);
            return;
        }
    }
    if (io.KeyCtrl)
        sel.Toggle(s);
    else
        sel.Set(s);
    s_anchor = s;
}

// Up/Down move the selection through the visible rows (Shift extends from
// the anchor) while the outliner has keyboard focus.
void HandleArrowKeys(SelectionSet& sel)
{
    if (s_rename.kind != Kind::None || ImGui::IsAnyItemActive() ||
        !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        return;
    const int dir = ImGui::IsKeyPressed(ImGuiKey_UpArrow)   ? -1
                  : ImGui::IsKeyPressed(ImGuiKey_DownArrow) ?  1 : 0;
    if (dir == 0)
        return;
    const int rowCount = static_cast<int>(s_rows.size());
    int r = FindRow(sel.Primary());
    if (r < 0)
        r = dir > 0 ? -1 : rowCount;
    for (r += dir; r >= 0 && r < rowCount; r += dir)
        if (!s_rows[r].isFolder)
            break;
    if (r < 0 || r >= rowCount)
        return;
    const Selection target = s_rows[r].entity;
    const int anchorRow = FindRow(s_anchor);
    if (ImGui::GetIO().KeyShift && anchorRow >= 0 && IsRangeSelectable(s_rows[r]))
    {
        sel.Clear();
        SelectRange(sel, anchorRow, r);
    }
    else
    {
        sel.Set(target);
        s_anchor = target;
    }
    s_scrollTarget = target;
}

// Icon glyph centered inside a square cell (vertical centering is done here
// instead of relying on the merged font's baseline).
void DrawIconCell(const char* glyph, ImU32 color, float cell)
{
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy({ cell, cell });
    const ImVec2 sz = ImGui::CalcTextSize(glyph);
    ImGui::GetWindowDrawList()->AddText(
        { pos.x + (cell - sz.x) * 0.5f, pos.y + (cell - sz.y) * 0.5f }, color, glyph);
}

// Text vertically centered in a row of height rowH.
void RowText(const char* text, ImU32 color, float rowH)
{
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddText(
        { pos.x, pos.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f }, color, text);
    ImGui::Dummy({ ImGui::CalcTextSize(text).x, rowH });
}

// Eye toggle cell; returns true when clicked.
bool EyeButton(bool visible, float size)
{
    const bool clicked = ImGui::InvisibleButton("##eye", { size, size });
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    const bool hovered = !disabled && ImGui::IsItemHovered();
    const ImU32 raw = visible ? IM_COL32(210, 210, 210, hovered ? 255 : 200)
                              : IM_COL32(130, 130, 130, hovered ? 255 : 170);
    const ImU32 col = ImGui::GetColorU32(raw);
    const char* glyph = visible ? ICON_MD_VISIBILITY : ICON_MD_VISIBILITY_OFF;
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 sz = ImGui::CalcTextSize(glyph);
    ImGui::GetWindowDrawList()->AddText(
        { mn.x + (size - sz.x) * 0.5f, mn.y + (size - sz.y) * 0.5f }, col, glyph);
    if (hovered)
        ImGui::SetTooltip("%s", visible ? "Hide in editor" : "Show in editor");
    return clicked;
}

// Disclosure arrow for the World row and folders; returns true when clicked.
bool ArrowButton(bool open, float size)
{
    const bool clicked = ImGui::InvisibleButton("##arrow", { size, size });
    const ImU32 col = ImGui::IsItemHovered() ? IM_COL32(240, 240, 240, 255)
                                             : IM_COL32(170, 170, 170, 255);
    const char* glyph = open ? ICON_MD_EXPAND_MORE : ICON_MD_CHEVRON_RIGHT;
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 sz = ImGui::CalcTextSize(glyph);
    ImGui::GetWindowDrawList()->AddText(
        { mn.x + (size - sz.x) * 0.5f, mn.y + (size - sz.y) * 0.5f }, col, glyph);
    return clicked;
}

// Inline InputText shown in place of the row label while renaming. Enter or
// focus loss queues the new name for the caller to apply undoably; Escape
// cancels.
void DrawRenameInput(RenameCommit& commit)
{
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (s_rename.takeFocus)
    {
        ImGui::SetKeyboardFocusHere();
        s_rename.takeFocus = false;
    }
    const bool entered = ImGui::InputText("##rename", s_rename.buf, sizeof(s_rename.buf),
                                          ImGuiInputTextFlags_EnterReturnsTrue |
                                          ImGuiInputTextFlags_AutoSelectAll);
    if (!entered && !ImGui::IsItemDeactivated())
        return;
    if (!ImGui::IsKeyPressed(ImGuiKey_Escape) && s_rename.buf[0] != '\0')
        commit = { true, { s_rename.kind, s_rename.index }, s_rename.buf };
    s_rename = {};
}

// Visibility of every child of the folder that has an eye: any visible, and
// whether there is any toggle at all.
void FolderVisibility(const SE::SceneRuntime& scene, Category category, bool& hasToggle,
                      bool& anyVisible)
{
    hasToggle = anyVisible = false;
    const CategoryKinds group = KindsOf(category);
    for (int k = 0; k < group.count; ++k)
    {
        const int n = EntityCount(scene, group.kinds[k]);
        for (int i = 0; i < n; ++i)
        {
            const Selection s{ group.kinds[k], i };
            if (!HasVisibilityToggle(scene, s))
                continue;
            hasToggle = true;
            if (IsEntityVisible(scene, s))
            {
                anyVisible = true;
                return;
            }
        }
    }
}

void SetFolderVisible(SE::SceneRuntime& scene, Category category, bool visible)
{
    const CategoryKinds group = KindsOf(category);
    for (int k = 0; k < group.count; ++k)
    {
        const int n = EntityCount(scene, group.kinds[k]);
        for (int i = 0; i < n; ++i)
            if (HasVisibilityToggle(scene, { group.kinds[k], i }))
                SetEntityVisible(scene, { group.kinds[k], i }, visible);
    }
}

void DrawFolderRow(SE::SceneRuntime& scene, const Row& row, float rowH)
{
    const int c = static_cast<int>(row.folder);
    const bool filtering = s_filter.IsActive();
    const bool open = s_folderOpen[c] || filtering;
    const float indentW = ImGui::GetStyle().IndentSpacing * 0.75f;

    ImGui::TableSetColumnIndex(1);
    const float x0 = ImGui::GetCursorPosX();
    if (ImGui::Selectable("##folder", false,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                          { 0.0f, rowH }) && !filtering)
        s_folderOpen[c] = !s_folderOpen[c];
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
    {
        s_menuFolder = row.folder;
        s_openFolderMenu = true;
    }
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorPosX(x0 + row.depth * indentW);
    if (ArrowButton(open, rowH) && !filtering)
        s_folderOpen[c] = !s_folderOpen[c];
    ImGui::SameLine(0.0f, 0.0f);
    DrawIconCell(open ? ICON_MD_FOLDER_OPEN : ICON_MD_FOLDER, IM_COL32(220, 185, 110, 255), rowH);
    ImGui::SameLine(0.0f, 4.0f);
    RowText(k_categoryNames[c], ImGui::GetColorU32(ImGuiCol_Text), rowH);
    ImGui::SameLine(0.0f, 6.0f);
    char count[16];
    snprintf(count, sizeof(count), "(%d)", s_folderCounts[c]);
    RowText(count, ImGui::GetColorU32(ImGuiCol_TextDisabled), rowH);

    bool hasToggle = false, anyVisible = false;
    FolderVisibility(scene, row.folder, hasToggle, anyVisible);
    ImGui::TableSetColumnIndex(0);
    if (hasToggle)
    {
        ImGui::BeginDisabled(s_readOnly);
        if (EyeButton(anyVisible, rowH))
            SetFolderVisible(scene, row.folder, !anyVisible);
        ImGui::EndDisabled();
    }

    ImGui::TableSetColumnIndex(2);
    RowText("Folder", ImGui::GetColorU32(ImGuiCol_TextDisabled), rowH);
}

// Entity row (or the World root). Selection changes apply immediately; a
// finished inline rename is returned through commit.
void DrawEntityRow(SE::SceneRuntime& scene, SelectionSet& sel, const Row& row, int rowIndex,
                   float rowH, bool& focusRequest, RenameCommit& commit)
{
    const Selection s = row.entity;
    const float indentW = ImGui::GetStyle().IndentSpacing * 0.75f;
    const bool selected = sel.Contains(s);
    const bool spawned = IsSpawnedActor(scene, s);
    const char* glyph = EntityIcon(scene, s);
    const ImU32 glyphColor = EntityColor(scene, s);

    ImGui::TableSetColumnIndex(1);
    const float x0 = ImGui::GetCursorPosX();
    char nameBuf[128];
    const bool renaming = s_rename.kind == s.kind && s_rename.index == s.index && s.kind != Kind::ActorPart;
    if (renaming)
    {
        ImGui::SetCursorPosX(x0 + row.depth * indentW + rowH);
        DrawIconCell(glyph, glyphColor, rowH);
        ImGui::SameLine(0.0f, 4.0f);
        DrawRenameInput(commit);
    }
    else
    {
        if (ImGui::Selectable("##row", selected,
                              ImGuiSelectableFlags_SpanAllColumns |
                              ImGuiSelectableFlags_AllowOverlap |
                              ImGuiSelectableFlags_AllowDoubleClick, { 0.0f, rowH }))
            HandleRowClick(sel, s, rowIndex);
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            focusRequest = true;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
        {
            if (!sel.Contains(s))
            {
                sel.Set(s);
                s_anchor = s;
            }
            s_openEntityMenu = true;
        }
        if (spawned && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("Spawned at runtime by a script (not saved, read-only)");

        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorPosX(x0 + row.depth * indentW);
        const bool hasParts = s.kind == Kind::Actor && s.index >= 0 &&
                              s.index < static_cast<int>(scene.actors.size()) &&
                              !scene.actors[s.index].parts.empty();
        if (s.kind == Kind::World)
        {
            if (ArrowButton(s_worldOpen || s_filter.IsActive(), rowH))
                s_worldOpen = !s_worldOpen;
        }
        else if (hasParts)
        {
            const bool open = IsActorOpen(scene, s.index) || s_filter.IsActive();
            if (ArrowButton(open, rowH) && !s_filter.IsActive())
                SetActorOpen(scene, s.index, !open);
        }
        else
            ImGui::Dummy({ rowH, rowH });
        ImGui::SameLine(0.0f, 0.0f);
        DrawIconCell(glyph, glyphColor, rowH);
        ImGui::SameLine(0.0f, 4.0f);
        const ImU32 textCol = spawned  ? ImGui::GetColorU32(ImGuiCol_TextDisabled)
                            : selected ? IM_COL32_WHITE
                                       : ImGui::GetColorU32(ImGuiCol_Text);
        RowText(DisplayLabel(scene, s, nameBuf, sizeof(nameBuf)), textCol, rowH);
    }

    ImGui::TableSetColumnIndex(0);
    if (HasVisibilityToggle(scene, s))
    {
        ImGui::BeginDisabled(s_readOnly);
        const bool visible = IsEntityVisible(scene, s);
        if (EyeButton(visible, rowH))
        {
            // UE: the eye of a selected row applies to the whole selection.
            if (selected)
            {
                for (const Selection& item : sel.Items())
                    if (HasVisibilityToggle(scene, item))
                        SetEntityVisible(scene, item, !visible);
            }
            else
                SetEntityVisible(scene, s, !visible);
        }
        ImGui::EndDisabled();
    }

    ImGui::TableSetColumnIndex(2);
    char typeBuf[96];
    RowText(TypeLabel(scene, s, typeBuf, sizeof(typeBuf)),
            ImGui::GetColorU32(ImGuiCol_TextDisabled), rowH);
}

bool KindMenuItem(Kind kind, const char* label, bool enabled = true)
{
    return Widgets::MenuItem(Widgets::KindIcon(kind), label, nullptr, false, enabled,
                             Widgets::KindColor(kind));
}

// "+ Add" toolbar button: spawns a new entity at spawnPos, selects it and
// records it on the undo stack.
void DrawAddMenu(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                 const DirectX::XMFLOAT3& spawnPos, ScriptCatalog& scripts)
{
    using ObjType = SE::SceneDescriptor::SceneObject::Type;
    ImGui::BeginDisabled(s_readOnly);
    if (Widgets::IconTextButton(ICON_MD_ADD, "Add", "Add an entity at the view"))
    {
        scripts.RescanScriptFiles();
        ImGui::OpenPopup("##add_entity");
    }
    ImGui::EndDisabled();
    if (!Widgets::BeginPopup("##add_entity"))
        return;
    Selection spawned;
    const char* label = "Add";
    Widgets::MenuSection("General");
    if (KindMenuItem(Kind::Empty, "Empty") && scene.AddEmpty(spawnPos))
    {
        spawned.Set(Kind::Empty, static_cast<int>(scene.emptyEntities.size()) - 1);
        label = "Add Empty";
    }
    Widgets::MenuSection("Shapes");
    if (KindMenuItem(Kind::Object, "Sphere") && scene.AddSceneObject(ObjType::Sphere, spawnPos))
    {
        spawned.Set(Kind::Object, static_cast<int>(scene.sceneObjects.size()) - 1);
        label = "Add Sphere";
    }
    if (Widgets::MenuItem(ICON_MD_CROP_LANDSCAPE, "Plane", nullptr, false, true,
                          Widgets::KindColor(Kind::Object)) &&
        scene.AddSceneObject(ObjType::Plane, spawnPos))
    {
        spawned.Set(Kind::Object, static_cast<int>(scene.sceneObjects.size()) - 1);
        label = "Add Plane";
    }
    Widgets::MenuSection("Lights");
    if (KindMenuItem(Kind::PointLight, "Point Light", scene.lights.numLights < 8) &&
        scene.AddPointLight(spawnPos))
    {
        spawned.Set(Kind::PointLight, scene.lights.numLights - 1);
        label = "Add Point Light";
    }
    if (KindMenuItem(Kind::SpotLight, "Spot Light",
                     static_cast<int>(scene.spotLights.size()) < SE::SpotLight::k_maxSpotLights) &&
        scene.AddSpotLight(spawnPos))
    {
        spawned.Set(Kind::SpotLight, static_cast<int>(scene.spotLights.size()) - 1);
        label = "Add Spot Light";
    }
    Widgets::MenuSection("Reflection");
    if (KindMenuItem(Kind::ReflectionProbe, "Reflection Probe",
                     scene.ReflectionProbeDescs().size() < SE::k_maxReflectionProbes))
    {
        const int index = AddReflectionProbe(scene, spawnPos);
        if (index >= 0)
        {
            spawned.Set(Kind::ReflectionProbe, index);
            label = "Add Reflection Probe";
        }
    }
    Widgets::MenuSection("Effects");
    if (KindMenuItem(Kind::Emitter, "Particle Emitter") && scene.AddParticleEmitter(spawnPos))
    {
        spawned.Set(Kind::Emitter, static_cast<int>(scene.particleSystems.size()) - 1);
        label = "Add Particle Emitter";
    }
    if (KindMenuItem(Kind::Decal, "Decal") && scene.AddDecal(spawnPos))
    {
        spawned.Set(Kind::Decal, static_cast<int>(scene.decals.size()) - 1);
        label = "Add Decal";
    }
    Widgets::MenuSection("Actors");
    const std::vector<std::string> actorClasses = scripts.ActorClasses();
    for (const std::string& path : actorClasses)
    {
        ImGui::PushID(path.c_str());
        char stem[96];
        if (KindMenuItem(Kind::Actor, ClassStem(path, stem, sizeof(stem))))
        {
            const int index = scene.AddActor(path, spawnPos);
            if (index >= 0)
            {
                spawned.Set(Kind::Actor, index);
                label = "Add Actor";
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", path.c_str());
        ImGui::PopID();
    }
    if (actorClasses.empty())
        ImGui::TextDisabled("No fox.actor classes in Assets/Scripts");
    Widgets::EndPopup();
    if (spawned.kind == Kind::None)
        return;
    sel.Set(spawned);
    s_anchor = spawned;
    s_scrollTarget = spawned;
    PushSpawnUndo(scene, undo, sel, spawned, label);
}

void DrawFilterPopup()
{
    bool narrowed = false;
    for (bool shown : s_categoryShown)
        narrowed |= !shown;
    if (Widgets::IconButton("##filter", ICON_MD_FILTER_LIST, "Filter categories", narrowed))
        ImGui::OpenPopup("##outliner_filter");
    if (!Widgets::BeginPopup("##outliner_filter"))
        return;
    Widgets::MenuSection("Show");
    for (int c = 0; c < k_categoryCount; ++c)
        ImGui::Checkbox(k_categoryNames[c], &s_categoryShown[c]);
    Widgets::MenuSeparator();
    if (ImGui::Selectable("Show All", false, ImGuiSelectableFlags_NoAutoClosePopups))
        for (bool& shown : s_categoryShown)
            shown = true;
    Widgets::EndPopup();
}

// Context menu of the selected entities (opened by right-clicking a row).
void DrawEntityMenu(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                    const DirectX::XMFLOAT3& spawnPos, const DirectX::XMFLOAT3& cameraEye,
                    const DirectX::XMFLOAT3& cameraForward, bool& focusRequest)
{
    if (!Widgets::BeginPopup("##entity_ctx"))
        return;
    const Selection primary = sel.Primary();
    bool anyStructural = false, anyPositioned = false, anyToggle = false, anyVisible = false;
    TransformSnapshot snapshot;
    for (const Selection& item : sel.Items())
    {
        anyStructural |= IsStructural(scene, item);
        anyPositioned |= CaptureTransform(scene, item, snapshot);
        if (HasVisibilityToggle(scene, item))
        {
            anyToggle = true;
            anyVisible |= IsEntityVisible(scene, item);
        }
    }
    const bool edit = !s_readOnly;
    std::string* name = sel.Count() == 1 ? EntityName(scene, primary.kind, primary.index) : nullptr;
    const bool canRename = edit && name && !IsSpawnedActor(scene, primary);
    const bool groupKind = primary.kind != Kind::None && primary.kind != Kind::World &&
                           primary.kind != Kind::Camera && primary.kind != Kind::Sun &&
                           primary.kind != Kind::ActorPart;
    DirectX::XMFLOAT3 center;
    float radius = 0.0f;
    const bool canFocus = GetSelectionBounds(scene, sel, center, radius);

    if (Widgets::MenuItem(ICON_MD_DRAG_INDICATOR, "Rename", "F2", false, canRename))
        BeginRename(primary.kind, primary.index, *name);
    if (Widgets::MenuItem(ICON_MD_CONTENT_COPY, "Duplicate", "Ctrl+D", false, edit && anyStructural))
    {
        if (DuplicateSelection(scene, sel, undo))
        {
            s_anchor = sel.Primary();
            s_scrollTarget = sel.Primary();
        }
    }
    if (Widgets::MenuItem(ICON_MD_DELETE, "Delete", "Del", false, edit && anyStructural))
        DeleteSelection(scene, sel, undo);
    Widgets::MenuSeparator();
    if (Widgets::MenuItem(ICON_MD_CENTER_FOCUS_STRONG, "Focus", "F", false, canFocus))
        focusRequest = true;
    if (Widgets::MenuItem(ICON_MD_MY_LOCATION, "Bring to View", nullptr, false, edit && anyPositioned))
        BringSelectionToView(scene, sel, undo, spawnPos);
    if (Widgets::MenuItem(ICON_MD_VIDEOCAM, "Align with View", nullptr, false,
                          edit && CaptureTransform(scene, primary, snapshot)))
        AlignSelectionWithView(scene, primary, undo, cameraEye, cameraForward);
    Widgets::MenuSeparator();
    if (anyVisible || !anyToggle)
    {
        if (Widgets::MenuItem(ICON_MD_VISIBILITY_OFF, "Hide", "H", false, edit && anyToggle))
            HideSelection(scene, sel);
    }
    else if (Widgets::MenuItem(ICON_MD_VISIBILITY, "Show", nullptr, false, edit))
    {
        for (const Selection& item : sel.Items())
            if (HasVisibilityToggle(scene, item))
                SetEntityVisible(scene, item, true);
    }
    if (Widgets::MenuItem(ICON_MD_SELECT_ALL, "Select All of Type", nullptr, false, groupKind))
    {
        SelectAllOfKind(scene, sel, primary.kind);
        s_anchor = sel.Primary();
    }
    if (sel.Count() == 1 && primary.kind == Kind::ActorPart &&
        Widgets::MenuItem(ICON_MD_ARROW_UPWARD, "Select Parent Actor"))
    {
        sel.Set(Kind::Actor, primary.index);
        s_anchor = sel.Primary();
        s_scrollTarget = sel.Primary();
    }
    Widgets::EndPopup();
}

// Context menu of a category folder.
void DrawFolderMenu(SE::SceneRuntime& scene, SelectionSet& sel)
{
    if (!Widgets::BeginPopup("##folder_ctx"))
        return;
    const int c = static_cast<int>(s_menuFolder);
    if (Widgets::MenuItem(ICON_MD_SELECT_ALL, "Select All in Folder"))
    {
        sel.Clear();
        const CategoryKinds group = KindsOf(s_menuFolder);
        for (int k = 0; k < group.count; ++k)
        {
            const int n = EntityCount(scene, group.kinds[k]);
            for (int i = 0; i < n; ++i)
                if (PassesFilter(scene, { group.kinds[k], i }))
                    sel.Add({ group.kinds[k], i });
        }
        s_anchor = sel.Primary();
    }
    if (Widgets::MenuItem(s_folderOpen[c] ? ICON_MD_EXPAND_MORE : ICON_MD_CHEVRON_RIGHT,
                          s_folderOpen[c] ? "Collapse" : "Expand"))
        s_folderOpen[c] = !s_folderOpen[c];
    Widgets::EndPopup();
}

int TotalEntityCount(const SE::SceneRuntime& scene)
{
    int total = 0;
    for (int c = 0; c < k_categoryCount; ++c)
    {
        const CategoryKinds group = KindsOf(static_cast<Category>(c));
        for (int k = 0; k < group.count; ++k)
            total += EntityCount(scene, group.kinds[k]);
    }
    return total;
}

} // namespace

std::string* EntityName(SE::SceneRuntime& scene, Selection::Kind kind, int index)
{
    if (index < 0)
        return nullptr;
    switch (kind)
    {
    case Kind::Mesh:
        return index < (int)scene.loadedMeshes.size()
            ? &scene.loadedMeshes[index].def.name : nullptr;
    case Kind::PointLight:
        return index < (int)scene.pointLightDescs.size()
            ? &scene.pointLightDescs[index].name : nullptr;
    case Kind::SpotLight:
        return index < (int)scene.spotLightDescs.size()
            ? &scene.spotLightDescs[index].name : nullptr;
    case Kind::Object:
        return index < (int)scene.sceneObjects.size()
            ? &scene.sceneObjects[index].def.name : nullptr;
    case Kind::Emitter:
        return index < (int)scene.particleEmitterDescs.size()
            ? &scene.particleEmitterDescs[index].name : nullptr;
    case Kind::Empty:
        return index < (int)scene.emptyEntities.size()
            ? &scene.emptyEntities[index].def.name : nullptr;
    case Kind::Decal:
        return index < (int)scene.decals.size()
            ? &scene.decals[index].def.name : nullptr;
    case Kind::Actor:
        return index < (int)scene.actors.size()
            ? &scene.actors[index].def.name : nullptr;
    case Kind::ReflectionProbe: // probes store no name ("Reflection Probe N")
    default:
        return nullptr;
    }
}

std::string EntityDisplayName(SE::SceneRuntime& scene, const Selection& sel)
{
    char buf[160];
    return DisplayLabel(scene, sel, buf, sizeof(buf));
}

std::string EntityTypeName(SE::SceneRuntime& scene, const Selection& sel)
{
    char buf[96];
    return TypeLabel(scene, sel, buf, sizeof(buf));
}

const char* EntityIcon(const SE::SceneRuntime& scene, const Selection& sel)
{
    if (sel.kind == Kind::ActorPart)
    {
        if (const auto* part = FindActorPart(scene, sel))
        {
            using Type = SE::ActorComponentType;
            switch (part->def.type)
            {
            case Type::Mesh:            return Widgets::KindIcon(Kind::Mesh);
            case Type::PointLight:      return Widgets::KindIcon(Kind::PointLight);
            case Type::ParticleEmitter: return Widgets::KindIcon(Kind::Emitter);
            case Type::Box:             return ICON_MD_CROP_SQUARE;
            case Type::Sphere:          return ICON_MD_PANORAMA_FISH_EYE;
            }
        }
        return Widgets::KindIcon(Kind::ActorPart);
    }
    return IsPlane(scene, sel) ? ICON_MD_CROP_LANDSCAPE : Widgets::KindIcon(sel.kind);
}

ImU32 EntityColor(const SE::SceneRuntime& scene, const Selection& sel)
{
    if (sel.kind == Kind::ActorPart)
    {
        if (const auto* part = FindActorPart(scene, sel))
        {
            using Type = SE::ActorComponentType;
            switch (part->def.type)
            {
            case Type::Mesh:            return Widgets::KindColor(Kind::Mesh);
            case Type::PointLight:      return Widgets::KindColor(Kind::PointLight);
            case Type::ParticleEmitter: return Widgets::KindColor(Kind::Emitter);
            case Type::Box:
            case Type::Sphere:          return Widgets::KindColor(Kind::Object);
            }
        }
    }
    return Widgets::KindColor(sel.kind);
}

bool RenameEntity(SE::SceneRuntime& scene, UndoStack& undo, Selection target,
                  const std::string& name)
{
    std::string* current = EntityName(scene, target.kind, target.index);
    if (!current)
        return false;
    if (*current == name)
        return true;
    const std::string before = *current;
    const std::string after  = name;
    *current = after;
    auto set = [&scene, target](const std::string& value) {
        if (std::string* n = EntityName(scene, target.kind, target.index))
            *n = value;
    };
    undo.Push({ "Rename",
                [set, before] { set(before); },
                [set, after]  { set(after); } });
    return true;
}

void RequestRenameSelection(SE::SceneRuntime& scene, const Selection& sel)
{
    if (IsSpawnedActor(scene, sel))
        return;
    if (std::string* name = EntityName(scene, sel.kind, sel.index))
    {
        BeginRename(sel.kind, sel.index, *name);
        s_scrollTarget = sel;
    }
}

void DrawOutlinerPanel(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                       const DirectX::XMFLOAT3& spawnPos, const DirectX::XMFLOAT3& cameraEye,
                       const DirectX::XMFLOAT3& cameraForward, ScriptCatalog& scripts,
                       bool playing, bool& focusRequest)
{
    ImGui::Begin("Outliner");
    if (!scene.HasScene())
    {
        ImGui::TextDisabled("No scene loaded");
        ImGui::End();
        return;
    }

    s_readOnly = playing;
    if (playing)
        s_rename = {};

    // Defensive: keep the desc mirrors sized so names stay addressable.
    if ((int)scene.pointLightDescs.size() < scene.lights.numLights)
        scene.pointLightDescs.resize(scene.lights.numLights);
    if (scene.spotLightDescs.size() < scene.spotLights.size())
        scene.spotLightDescs.resize(scene.spotLights.size());

    // Selected elsewhere (viewport pick, hotkey): reveal the primary once.
    if (sel.Primary() != s_lastPrimary)
    {
        s_scrollTarget = sel.Primary();
        s_anchor = sel.Primary();
    }

    DrawAddMenu(scene, sel, undo, spawnPos, scripts);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x));
    if (ImGui::InputTextWithHint("##search", ICON_MD_SEARCH " Search...", s_filter.InputBuf,
                                  IM_ARRAYSIZE(s_filter.InputBuf)))
        s_filter.Build();
    ImGui::SameLine();
    DrawFilterPopup();

    if (s_scrollTarget.kind != Kind::None && s_scrollTarget.kind != Kind::World)
    {
        s_worldOpen = true;
        if (CategoryOf(s_scrollTarget.kind) != Category::Level)
            s_folderOpen[static_cast<int>(CategoryOf(s_scrollTarget.kind))] = true;
        if (s_scrollTarget.kind == Kind::ActorPart)
            SetActorOpen(scene, s_scrollTarget.index, true);
    }
    if (s_actorOpen.size() != scene.actors.size())
        s_actorOpen.resize(scene.actors.size(), 0);
    BuildRows(scene);
    HandleArrowKeys(sel);
    const int scrollRow = FindRow(s_scrollTarget);
    s_scrollTarget = {};

    const float rowH = (std::max)(ImGui::GetFrameHeight(), ImGui::GetTextLineHeight() + 4.0f);
    const float footerH = ImGui::GetTextLineHeightWithSpacing() + 2.0f;
    RenameCommit commit;
    if (ImGui::BeginTable("##outliner", 3,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                          ImGuiTableFlags_NoBordersInBody | ImGuiTableFlags_BordersOuterH,
                          { 0.0f, -footerH }))
    {
        ImGui::TableSetupColumn(ICON_MD_VISIBILITY "##vis", ImGuiTableColumnFlags_WidthFixed |
                                ImGuiTableColumnFlags_NoResize, rowH + 4.0f);
        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(s_rows.size()));
        if (scrollRow >= 0)
            clipper.IncludeItemByIndex(scrollRow);
        // The inline rename field must stay submitted to keep keyboard focus.
        if (const int renameRow = FindRow({ s_rename.kind, s_rename.index }); renameRow >= 0)
            clipper.IncludeItemByIndex(renameRow);
        while (clipper.Step())
        {
            for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; ++r)
            {
                const Row& row = s_rows[r];
                ImGui::TableNextRow(ImGuiTableRowFlags_None, rowH);
                if (row.isFolder)
                {
                    ImGui::PushID(1000 + static_cast<int>(row.folder));
                    DrawFolderRow(scene, row, rowH);
                }
                else
                {
                    // Kind + index (+ part), not the row number, so an inline
                    // rename keeps its ID while folders above it open or close.
                    ImGui::PushID(static_cast<int>(row.entity.kind));
                    ImGui::PushID(row.entity.index);
                    if (row.entity.kind == Kind::ActorPart)
                        ImGui::PushID(row.entity.part);
                    DrawEntityRow(scene, sel, row, r, rowH, focusRequest, commit);
                    if (row.entity.kind == Kind::ActorPart)
                        ImGui::PopID();
                    ImGui::PopID();
                }
                if (r == scrollRow)
                {
                    const ImVec2 mn = ImGui::GetItemRectMin();
                    const ImVec2 mx = ImGui::GetItemRectMax();
                    const bool fullyVisible =
                        ImGui::IsRectVisible(mn, { mn.x + 1.0f, mn.y + 1.0f }) &&
                        ImGui::IsRectVisible({ mx.x - 1.0f, mx.y - 1.0f }, mx);
                    if (!fullyVisible)
                        ImGui::SetScrollHereY(0.5f);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }

    char footer[64];
    snprintf(footer, sizeof(footer), "%d entities (%d selected)", TotalEntityCount(scene),
             static_cast<int>(sel.Count()));
    ImGui::TextDisabled("%s", footer);
    if (playing)
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.45f, 0.8f, 1.0f, 1.0f), ICON_MD_PLAY_ARROW " Playing (read-only)");
    }

    if (s_openEntityMenu)
    {
        ImGui::OpenPopup("##entity_ctx");
        s_openEntityMenu = false;
    }
    if (s_openFolderMenu)
    {
        ImGui::OpenPopup("##folder_ctx");
        s_openFolderMenu = false;
    }
    DrawEntityMenu(scene, sel, undo, spawnPos, cameraEye, cameraForward, focusRequest);
    DrawFolderMenu(scene, sel);
    ImGui::End();

    if (commit.pending && !playing)
        RenameEntity(scene, undo, commit.target, commit.name);
    s_lastPrimary = sel.Primary();
}

} // namespace Editor
