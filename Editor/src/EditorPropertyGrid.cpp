#include "EditorPropertyGrid.h"
#include "EditorContentBrowser.h"
#include "EditorIcons.h"
#include "EditorWidgets.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace Editor::PropertyGrid {

namespace {

constexpr float k_levelIndent = 12.0f;
constexpr float k_rowIndent   = 14.0f;

// Category bands are darker than the panel (WindowBg 0x1F1F1F).
constexpr ImVec4 k_bandTop        = { 0.082f, 0.082f, 0.082f, 1.0f };
constexpr ImVec4 k_bandTopHovered = { 0.125f, 0.125f, 0.125f, 1.0f };
constexpr ImVec4 k_bandSub        = { 0.100f, 0.100f, 0.100f, 1.0f };
constexpr ImVec4 k_bandSubHovered = { 0.140f, 0.140f, 0.140f, 1.0f };
constexpr ImVec4 k_bandLine       = { 0.165f, 0.165f, 0.165f, 1.0f };
// UE's reset-to-default arrow.
constexpr ImVec4 k_resetColor        = { 0.86f, 0.66f, 0.14f, 1.0f };
constexpr ImVec4 k_resetColorHovered = { 1.00f, 0.82f, 0.30f, 1.0f };

struct Frame
{
    std::string     name;
    std::string     tooltip;
    CategoryOptions options;
    ImGuiID         id      = 0;
    bool            open    = true;
    bool            matches = false; // the category's name/keywords match the search
    bool            emitted = false; // header drawn this frame
    int             pressed = -1;
};

struct Grid
{
    const ImGuiTextFilter* filter = nullptr;
    bool    filtering = false;
    ImGuiID baseId    = 0;
    std::vector<Frame> frames; // reused across frames
    int     depth     = 0;
    bool    tableOpen    = false;
    bool    tableVisible = false;
    // Value cell of the current row.
    bool    inRow = false;
    float   cellX = 0.0f, cellW = 0.0f, rowY = 0.0f;
};

Grid         s_grid;
ImGuiStorage s_openStates; // category open state by id, kept for the session
bool         s_scaleLocked = false;

struct FilePickerPopupState
{
    ImGuiTextFilter          filter;
    std::vector<std::string> files;
    bool                     showAll = false;
};
FilePickerPopupState s_filePicker;

std::string ToLowerAscii(std::string text)
{
    for (char& ch : text)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

std::string NormalizeGeneric(std::string path)
{
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

bool MatchesExtensions(const std::string& path, const std::vector<std::string>& extensions)
{
    if (extensions.empty())
        return true;
    const std::string lowerPath = ToLowerAscii(NormalizeGeneric(path));
    const size_t slash = lowerPath.find_last_of('/');
    const std::string fileName = slash == std::string::npos ? lowerPath : lowerPath.substr(slash + 1);
    for (const std::string& rawExt : extensions)
    {
        if (rawExt.empty())
            continue;
        const std::string ext = ToLowerAscii(rawExt);
        if (ext.front() == '.')
        {
            if (lowerPath.size() >= ext.size() &&
                lowerPath.compare(lowerPath.size() - ext.size(), ext.size(), ext) == 0)
                return true;
        }
        else if (fileName == ext)
        {
            return true;
        }
    }
    return false;
}

std::wstring Utf8ToWide(const std::string& utf8)
{
    if (utf8.empty())
        return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (len <= 1)
        return {};
    std::wstring wide(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), len);
    wide.pop_back();
    return wide;
}

void ScanAssetsDirectory(std::vector<std::string>& out)
{
    out.clear();
    std::error_code ec;
    const fs::path root = "Assets";
    if (!fs::is_directory(root, ec))
        return;
    for (auto it = fs::recursive_directory_iterator(root, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (it->is_regular_file(ec))
            out.push_back(NormalizeGeneric(it->path().generic_u8string()));
    }
    std::sort(out.begin(), out.end());
}

std::string ToProjectRelativePath(const std::wstring& selectedWide, const fs::path& projectRoot)
{
    std::error_code ec;
    const fs::path selectedPath(selectedWide);
    const fs::path canonRoot = fs::weakly_canonical(projectRoot, ec);
    if (ec)
        return NormalizeGeneric(selectedPath.generic_u8string());
    const fs::path canonSelected = fs::weakly_canonical(selectedPath, ec);
    if (ec)
        return NormalizeGeneric(selectedPath.generic_u8string());
    const fs::path rel = canonSelected.lexically_relative(canonRoot);
    if (!rel.empty() && !rel.is_absolute())
    {
        const std::string relStr = NormalizeGeneric(rel.generic_u8string());
        if (relStr != ".." && relStr.rfind("../", 0) != 0)
            return relStr;
    }
    return NormalizeGeneric(canonSelected.generic_u8string());
}

// Opens the Windows Explorer Open File dialog on a dedicated STA thread so
// callers on the engine's MTA thread stay COM-compatible and CWD-safe.
std::string BrowseFileDialog(const std::string& currentPath, const std::vector<std::string>& extensions)
{
    std::error_code ec;
    const fs::path cwd = fs::current_path(ec);
    const fs::path current = currentPath.empty() ? fs::path() : fs::u8path(NormalizeGeneric(currentPath));

    fs::path dir = fs::is_directory(current, ec) ? current : current.parent_path();
    while (!dir.empty() && !fs::is_directory(dir, ec))
        dir = dir.parent_path();
    if (dir.empty())
    {
        const fs::path assetsDir = "Assets";
        dir = fs::is_directory(assetsDir, ec) ? assetsDir : cwd;
    }
    const std::wstring initialDirW = dir.empty() ? std::wstring() : fs::absolute(dir, ec).wstring();
    const std::wstring initialFileW = fs::is_regular_file(current, ec)
        ? current.filename().wstring() : std::wstring();

    std::wstring patternW;
    for (const std::string& ext : extensions)
    {
        if (ext.empty())
            continue;
        if (!patternW.empty())
            patternW += L';';
        if (ext.front() == '.')
            patternW += L'*';
        patternW += Utf8ToWide(ext);
    }

    const HWND owner = GetActiveWindow();
    const HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::wstring pickedW;

    auto runDialog = [&]() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        IFileOpenDialog* dialog = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dialog))))
        {
            DWORD opts = 0;
            if (SUCCEEDED(dialog->GetOptions(&opts)))
                dialog->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST |
                                   FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
            COMDLG_FILTERSPEC specs[2] = {};
            UINT specCount = 0;
            if (!patternW.empty())
            {
                specs[specCount++] = { L"Matching Files", patternW.c_str() };
                specs[specCount++] = { L"All Files (*.*)", L"*.*" };
            }
            else
            {
                specs[specCount++] = { L"All Files (*.*)", L"*.*" };
            }
            dialog->SetFileTypes(specCount, specs);
            dialog->SetFileTypeIndex(1);

            if (!initialDirW.empty())
            {
                IShellItem* folder = nullptr;
                if (SUCCEEDED(SHCreateItemFromParsingName(initialDirW.c_str(), nullptr,
                                                         IID_PPV_ARGS(&folder))))
                {
                    dialog->SetFolder(folder);
                    folder->Release();
                }
            }
            if (!initialFileW.empty())
                dialog->SetFileName(initialFileW.c_str());

            if (SUCCEEDED(dialog->Show(owner)))
            {
                IShellItem* item = nullptr;
                if (SUCCEEDED(dialog->GetResult(&item)))
                {
                    PWSTR rawPath = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) && rawPath)
                    {
                        pickedW = rawPath;
                        CoTaskMemFree(rawPath);
                    }
                    item->Release();
                }
            }
            dialog->Release();
        }
        if (SUCCEEDED(com))
            CoUninitialize();
        if (done)
            SetEvent(done);
    };

    if (done)
    {
        std::thread worker(runDialog);
        for (;;)
        {
            const DWORD wait = MsgWaitForMultipleObjects(1, &done, FALSE, INFINITE, QS_ALLINPUT);
            if (wait == WAIT_OBJECT_0)
                break;
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                if (msg.message == WM_QUIT)
                {
                    PostQuitMessage(static_cast<int>(msg.wParam));
                    WaitForSingleObject(done, INFINITE);
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (WaitForSingleObject(done, 0) == WAIT_OBJECT_0)
                break;
        }
        worker.join();
        CloseHandle(done);
    }
    else
    {
        runDialog();
    }

    if (!cwd.empty())
        fs::current_path(cwd, ec);
    return pickedW.empty() ? std::string() : ToProjectRelativePath(pickedW, cwd);
}

bool Pass(const char* text)
{
    return text && s_grid.filter->PassFilter(text);
}

bool AncestorsOpen(int depth)
{
    for (int d = 0; d < depth; ++d)
        if (!s_grid.frames[d].open)
            return false;
    return true;
}

bool AnyCategoryMatches()
{
    for (int d = 0; d < s_grid.depth; ++d)
        if (s_grid.frames[d].matches)
            return true;
    return false;
}

bool RowVisible(const char* label, const char* keywords)
{
    if (!AncestorsOpen(s_grid.depth))
        return false;
    if (!s_grid.filtering)
        return true;
    return AnyCategoryMatches() || Pass(label) || Pass(keywords);
}

void CloseTable()
{
    if (!s_grid.tableOpen)
        return;
    if (s_grid.tableVisible)
    {
        ImGui::PopID();
        ImGui::EndTable();
    }
    s_grid.tableOpen    = false;
    s_grid.tableVisible = false;
}

bool EnsureTable()
{
    if (s_grid.tableOpen)
        return s_grid.tableVisible;
    s_grid.tableOpen = true;
    const ImGuiTableFlags flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV |
                                  ImGuiTableFlags_PadOuterX | ImGuiTableFlags_RowBg;
    // Every segment of the grid is an instance of the same table, so the
    // label column keeps one width across categories.
    const float labelWidth = (std::max)(110.0f, ImGui::GetContentRegionAvail().x * 0.4f);
    s_grid.tableVisible = ImGui::BeginTable("##grid", 2, flags);
    if (!s_grid.tableVisible)
        return false;
    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, labelWidth);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
    // Table instances push their instance index; rows use the category's id
    // instead so widget ids do not shift when categories above collapse.
    ImGui::PushOverrideID(s_grid.depth > 0 ? s_grid.frames[s_grid.depth - 1].id : s_grid.baseId);
    return true;
}

void DrawHeader(Frame& f, int level)
{
    ImGui::PushOverrideID(f.id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float fh = ImGui::GetFrameHeight();
    const float h  = fh + 2.0f;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float  w   = (std::max)(ImGui::GetContentRegionAvail().x, 1.0f);

    ImGui::SetNextItemAllowOverlap();
    const bool clicked = ImGui::InvisibleButton("##header", { w, h });
    const bool hovered = ImGui::IsItemHovered();
    if (clicked && !s_grid.filtering)
    {
        f.open = !f.open;
        s_openStates.SetBool(f.id, f.open);
    }
    if (hovered && !f.tooltip.empty())
        ImGui::SetTooltip("%s", f.tooltip.c_str());

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4& band = level == 0 ? (hovered ? k_bandTopHovered : k_bandTop)
                                    : (hovered ? k_bandSubHovered : k_bandSub);
    dl->AddRectFilled(pos, { pos.x + w, pos.y + h }, ImGui::GetColorU32(band));
    dl->AddLine(pos, { pos.x + w, pos.y }, ImGui::GetColorU32(k_bandLine));

    const int   buttons = f.options.buttonIcons ? f.options.buttonCount : 0;
    const float buttonsW = buttons * (fh + 2.0f);
    const float textY = pos.y + (h - ImGui::GetFontSize()) * 0.5f;
    const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
    float x = pos.x + style.FramePadding.x + level * k_levelIndent;
    dl->PushClipRect(pos, { pos.x + w - buttonsW - 2.0f, pos.y + h }, true);
    const char* arrow = f.open ? ICON_MD_EXPAND_MORE : ICON_MD_CHEVRON_RIGHT;
    dl->AddText({ x, textY }, ImGui::GetColorU32(ImGuiCol_TextDisabled), arrow);
    x += ImGui::CalcTextSize(arrow).x + 4.0f;
    if (f.options.icon)
    {
        dl->AddText({ x, textY }, text, f.options.icon);
        x += ImGui::CalcTextSize(f.options.icon).x + 6.0f;
    }
    // No bold face is loaded: overprint one pixel to the right.
    dl->AddText({ x, textY }, text, f.name.c_str());
    dl->AddText({ x + 1.0f, textY }, text, f.name.c_str());
    dl->PopClipRect();

    for (int b = 0; b < buttons; ++b)
    {
        ImGui::SameLine();
        ImGui::SetCursorScreenPos({ pos.x + w - (buttons - b) * (fh + 2.0f), pos.y + 1.0f });
        char id[16];
        snprintf(id, sizeof(id), "##hb%d", b);
        const char* tip = f.options.buttonTooltips ? f.options.buttonTooltips[b] : nullptr;
        if (Widgets::IconButton(id, f.options.buttonIcons[b], tip))
            f.pressed = b;
    }
    ImGui::PopID();
}

// Draws the headers of every category of the current path not shown yet
// (search defers a header until something in it matches).
void EmitPending()
{
    for (int d = 0; d < s_grid.depth; ++d)
    {
        Frame& f = s_grid.frames[d];
        if (f.emitted)
            continue;
        CloseTable();
        DrawHeader(f, d);
        f.emitted = true;
    }
}

float CurrentValueWidth()
{
    return s_grid.inRow ? ValueWidth() : ImGui::GetContentRegionAvail().x;
}

bool FloatsDiffer(const float* a, const float* b, int n)
{
    for (int i = 0; i < n; ++i)
        if (a[i] != b[i])
            return true;
    return false;
}

bool BeginRowImpl(const char* label, const char* tooltip, bool* lockState)
{
    if (!RowVisible(label, nullptr))
        return false;
    EmitPending();
    if (!EnsureTable())
        return false;
    ImGui::TableNextRow();
    ImGui::PushID(label);
    ImGui::TableSetColumnIndex(0);
    const ImVec2 cellStart = ImGui::GetCursorScreenPos();
    const float  cellAvail = ImGui::GetContentRegionAvail().x;
    const float  fh        = ImGui::GetFrameHeight();
    const float  lockReserve = lockState ? (fh + ImGui::GetStyle().ItemInnerSpacing.x) : 0.0f;

    const int level = (std::max)(0, s_grid.depth - 1);
    const float indent = (s_grid.depth > 0 ? k_rowIndent : 0.0f) + level * k_levelIndent;
    if (indent > 0.0f)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
    const float labelAvail = (std::max)(1.0f, ImGui::GetContentRegionAvail().x - lockReserve);
    const bool clipped = ImGui::CalcTextSize(label).x > labelAvail;
    if (lockState)
        ImGui::PushClipRect(cellStart, { cellStart.x + cellAvail - lockReserve, cellStart.y + fh }, true);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (lockState)
        ImGui::PopClipRect();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    {
        if (tooltip && tooltip[0] != '\0')
            ImGui::SetTooltip("%s", tooltip);
        else if (clipped)
            ImGui::SetTooltip("%s", label);
    }
    if (lockState)
    {
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorScreenPos({ cellStart.x + cellAvail - fh, cellStart.y });
        if (Widgets::IconButton("##lock", *lockState ? ICON_MD_LOCK : ICON_MD_LOCK_OPEN,
                                *lockState ? "Uniform scale on: unlock axes" : "Lock uniform scale",
                                *lockState))
            *lockState = !*lockState;
    }

    ImGui::TableSetColumnIndex(1);
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    s_grid.cellX = cursor.x;
    s_grid.rowY  = cursor.y;
    s_grid.cellW = ImGui::GetContentRegionAvail().x;
    s_grid.inRow = true;
    return true;
}

} // namespace

void Begin(const char* id, const ImGuiTextFilter* filter)
{
    ImGui::PushID(id);
    s_grid.filter       = filter;
    s_grid.filtering    = filter && filter->IsActive();
    s_grid.baseId       = ImGui::GetID("##rows");
    s_grid.depth        = 0;
    s_grid.tableOpen    = false;
    s_grid.tableVisible = false;
    s_grid.inRow        = false;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, { 8.0f, 3.0f });
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { ImGui::GetStyle().ItemSpacing.x, 2.0f });
}

void End()
{
    IM_ASSERT(s_grid.depth == 0 && "PropertyGrid: BeginCategory without EndCategory");
    CloseTable();
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    s_grid.filter = nullptr;
    s_grid.filtering = false;
}

bool Filtering()
{
    return s_grid.filtering;
}

bool BeginCategory(const char* name, const CategoryOptions& options)
{
    if (s_grid.depth == static_cast<int>(s_grid.frames.size()))
        s_grid.frames.emplace_back();
    Frame& f = s_grid.frames[s_grid.depth];
    const ImGuiID parent = s_grid.depth > 0 ? s_grid.frames[s_grid.depth - 1].id : s_grid.baseId;
    f.id = ImHashStr(name, 0, ImHashData(&options.idSuffix, sizeof(options.idSuffix), parent));
    f.name.assign(name);
    f.tooltip.assign(options.tooltip ? options.tooltip : "");
    f.options = options;
    f.matches = s_grid.filtering && (Pass(name) || Pass(options.keywords));
    f.open    = s_grid.filtering || s_openStates.GetBool(f.id, options.defaultOpen);
    f.emitted = false;
    f.pressed = -1;

    const bool parentsOpen = AncestorsOpen(s_grid.depth);
    ++s_grid.depth;
    if (!parentsOpen)
    {
        f.open = false;
        return false;
    }
    // While searching, an unmatched category's header waits for its first matching row.
    if (!s_grid.filtering || AnyCategoryMatches())
        EmitPending();
    return f.open;
}

int EndCategory()
{
    IM_ASSERT(s_grid.depth > 0 && "PropertyGrid: EndCategory without BeginCategory");
    CloseTable();
    --s_grid.depth;
    return s_grid.frames[s_grid.depth].pressed;
}

bool BeginRow(const char* label, const char* tooltip)
{
    return BeginRowImpl(label, tooltip, nullptr);
}

void EndRow()
{
    ImGui::PopID();
    s_grid.inRow = false;
}

float ValueWidth()
{
    const float slot = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x;
    return (std::max)(1.0f, s_grid.cellW - slot);
}

bool ResetButton(bool show)
{
    if (!show)
        return false;
    const float slot = ImGui::GetFrameHeight();
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorScreenPos({ s_grid.cellX + s_grid.cellW - slot, s_grid.rowY });
    const bool pressed = ImGui::InvisibleButton("##reset", { slot, slot });
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 glyph = ImGui::CalcTextSize(ICON_MD_RESTORE);
    ImGui::GetWindowDrawList()->AddText(
        { mn.x + (slot - glyph.x) * 0.5f, mn.y + (slot - glyph.y) * 0.5f },
        ImGui::GetColorU32(hovered ? k_resetColorHovered : k_resetColor), ICON_MD_RESTORE);
    Widgets::Tooltip("Reset to Default");
    if (pressed)
        ImGui::MarkItemEdited(ImGui::GetItemID());
    return pressed;
}

bool FullWidth(const char* keywords)
{
    if (!RowVisible(nullptr, keywords))
        return false;
    EmitPending();
    CloseTable();
    return true;
}

bool VectorInput(const char* id, float* v, int n, float speed, float vMin, float vMax,
                 const char* format, float width)
{
    static constexpr ImU32 k_axisColors[4] = {
        IM_COL32(214, 62, 62, 255),
        IM_COL32(72, 178, 72, 255),
        IM_COL32(58, 128, 232, 255),
        IM_COL32(160, 120, 220, 255),
    };
    n = (std::clamp)(n, 1, 4);
    if (width <= 0.0f)
        width = CurrentValueWidth();
    const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    const float totalGap = gap * static_cast<float>(n - 1);
    const float baseW = std::floor((std::max)(1.0f, (width - totalGap) / static_cast<float>(n)));
    float rem = (std::max)(0.0f, (width - totalGap) - baseW * static_cast<float>(n));

    bool changed = false;
    ImGui::BeginGroup();
    ImGui::PushID(id);
    for (int i = 0; i < n; ++i)
    {
        if (i > 0)
            ImGui::SameLine(0.0f, gap);
        const float itemW = baseW + (rem > 0.5f ? (rem -= 1.0f, 1.0f) : 0.0f);
        ImGui::PushID(i);
        if (Widgets::DragFloat("##v", &v[i], speed, vMin, vMax, format, 0, itemW, k_axisColors[i]))
            changed = true;
        ImGui::PopID();
    }
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}

bool ScaleInput(const char* id, float* v, float speed, float vMin)
{
    ImGui::PushID(id);
    const float old[3] = { v[0], v[1], v[2] };
    const float vMax = vMin != 0.0f ? FLT_MAX : 0.0f;
    const bool changed = VectorInput("##xyz", v, 3, speed, vMin, vMax, "%.3f");
    if (changed && s_scaleLocked)
    {
        for (int i = 0; i < 3; ++i)
        {
            if (v[i] == old[i])
                continue;
            const float ratio = old[i] != 0.0f ? v[i] / old[i] : 0.0f;
            for (int j = 0; j < 3; ++j)
            {
                if (j == i)
                    continue;
                v[j] = old[i] != 0.0f ? old[j] * ratio : v[i];
                if (vMin != 0.0f)
                    v[j] = (std::max)(v[j], vMin);
            }
            break;
        }
    }
    ImGui::PopID();
    return changed;
}

bool ColorInput(const char* id, float* rgba, int n, bool hdr)
{
    const ImGuiColorEditFlags flags = hdr ? (ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)
                                          : ImGuiColorEditFlags_None;
    ImGui::SetNextItemWidth(CurrentValueWidth());
    return n == 4 ? ImGui::ColorEdit4(id, rgba, flags) : ImGui::ColorEdit3(id, rgba, flags);
}

bool FileInput(const char* id, std::string& path,
               const std::vector<std::string>& extensions,
               const char* tooltip, float width)
{
    const float totalW = width > 0.0f ? width : CurrentValueWidth();
    const float fh = ImGui::GetFrameHeight();
    const float gap = 4.0f;
    const float btnW = fh;
    const float inputW = (std::max)(40.0f, totalW - (btnW + gap) * 2.0f);

    bool changed = false;
    bool openBrowseDialog = false;

    ImGui::PushID(id);
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path.c_str());
    ImGui::SetNextItemWidth(inputW);
    if (ImGui::InputText("##path", buf, sizeof(buf)))
    {
        path = buf;
        changed = true;
    }
    const ImGuiID inputId = ImGui::GetItemID();

    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort))
    {
        if (!path.empty() && tooltip && tooltip[0] != '\0')
            ImGui::SetTooltip("%s\n\n%s", path.c_str(), tooltip);
        else if (!path.empty())
            ImGui::SetTooltip("%s", path.c_str());
        else if (tooltip && tooltip[0] != '\0')
            ImGui::SetTooltip("%s", tooltip);
    }

    if (const ImGuiPayload* active = ImGui::GetDragDropPayload();
        active && active->IsDataType(Editor::k_assetPayload) && active->Data)
    {
        const char* candidate = static_cast<const char*>(active->Data);
        if (*candidate && MatchesExtensions(candidate, extensions) &&
            ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* accepted = ImGui::AcceptDragDropPayload(Editor::k_assetPayload))
            {
                path = NormalizeGeneric(static_cast<const char*>(accepted->Data));
                changed = true;
                ImGui::MarkItemEdited(inputId);
            }
            ImGui::EndDragDropTarget();
        }
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::SameLine(0.0f, gap);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 0.0f, style.FramePadding.y });
    if (ImGui::Button(ICON_MD_ARROW_DROP_DOWN "##pick", { btnW, 0.0f }))
    {
        s_filePicker.filter.Clear();
        s_filePicker.showAll = extensions.empty();
        ScanAssetsDirectory(s_filePicker.files);
        ImGui::OpenPopup("##file_picker");
    }
    Widgets::Tooltip("Pick file from Assets");

    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button(ICON_MD_FOLDER_OPEN "##browse", { btnW, 0.0f }))
        openBrowseDialog = true;
    Widgets::Tooltip("Browse file...");
    ImGui::PopStyleVar();

    if (Widgets::BeginPopup("##file_picker"))
    {
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        const float popupW = 380.0f;
        const float allW = !extensions.empty() ? 52.0f : 0.0f;
        ImGui::SetNextItemWidth(popupW - allW);
        if (ImGui::InputTextWithHint("##filter", ICON_MD_SEARCH "  Filter files...",
                                     s_filePicker.filter.InputBuf,
                                     IM_ARRAYSIZE(s_filePicker.filter.InputBuf)))
            s_filePicker.filter.Build();
        if (!extensions.empty())
        {
            ImGui::SameLine();
            ImGui::Checkbox("All", &s_filePicker.showAll);
            Widgets::Tooltip("Show all files under Assets/");
        }

        if (ImGui::BeginChild("##files", { popupW, 220.0f }))
        {
            bool any = false;
            const std::string normalizedCurrent = NormalizeGeneric(path);
            for (const std::string& candidate : s_filePicker.files)
            {
                if (!s_filePicker.showAll && !MatchesExtensions(candidate, extensions))
                    continue;
                if (!s_filePicker.filter.PassFilter(candidate.c_str()))
                    continue;
                any = true;
                if (ImGui::Selectable(candidate.c_str(), candidate == normalizedCurrent))
                {
                    path = candidate;
                    changed = true;
                    ImGui::MarkItemEdited(inputId);
                    ImGui::CloseCurrentPopup();
                }
            }
            if (!any)
                ImGui::TextDisabled("No matching files in Assets/");
        }
        ImGui::EndChild();

        Widgets::MenuSeparator();
        if (ImGui::Button(ICON_MD_FOLDER_OPEN "  Browse on Disk..."))
        {
            openBrowseDialog = true;
            ImGui::CloseCurrentPopup();
        }
        if (!path.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button(ICON_MD_CLOSE "  Clear"))
            {
                path.clear();
                changed = true;
                ImGui::MarkItemEdited(inputId);
                ImGui::CloseCurrentPopup();
            }
        }
        Widgets::EndPopup();
    }

    if (openBrowseDialog)
    {
        const std::string picked = BrowseFileDialog(path, extensions);
        if (!picked.empty())
        {
            path = picked;
            changed = true;
            ImGui::MarkItemEdited(inputId);
        }
    }

    ImGui::PopID();
    return changed;
}

bool Float(const char* label, float& v, float def, float speed, float vMin, float vMax,
           const char* format, ImGuiSliderFlags flags, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    ImGui::SetNextItemWidth(ValueWidth());
    bool changed = Widgets::DragFloat("##v", &v, speed, vMin, vMax, format, flags);
    if (ResetButton(v != def))
    {
        v = def;
        changed = true;
    }
    EndRow();
    return changed;
}

bool Slider(const char* label, float& v, float def, float vMin, float vMax,
            const char* format, ImGuiSliderFlags flags, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    ImGui::SetNextItemWidth(ValueWidth());
    bool changed = Widgets::SliderFloat("##v", &v, vMin, vMax, format, flags);
    if (ResetButton(v != def))
    {
        v = def;
        changed = true;
    }
    EndRow();
    return changed;
}

bool Int(const char* label, int& v, int def, float speed, int vMin, int vMax, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    ImGui::SetNextItemWidth(ValueWidth());
    bool changed = Widgets::DragInt("##v", &v, speed, vMin, vMax);
    if (ResetButton(v != def))
    {
        v = def;
        changed = true;
    }
    EndRow();
    return changed;
}

bool SliderInt(const char* label, int& v, int def, int vMin, int vMax, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    ImGui::SetNextItemWidth(ValueWidth());
    bool changed = Widgets::SliderInt("##v", &v, vMin, vMax);
    if (ResetButton(v != def))
    {
        v = def;
        changed = true;
    }
    EndRow();
    return changed;
}

bool Bool(const char* label, bool& v, bool def, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    bool changed = ImGui::Checkbox("##v", &v);
    if (ResetButton(v != def))
    {
        v = def;
        changed = true;
    }
    EndRow();
    return changed;
}

bool Combo(const char* label, int& v, int def, const char* const items[], int count,
           const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    ImGui::SetNextItemWidth(ValueWidth());
    bool changed = ImGui::Combo("##v", &v, items, count);
    if (ResetButton(v != def))
    {
        v = def;
        changed = true;
    }
    EndRow();
    return changed;
}

bool Color(const char* label, float* rgba, int n, const float* def, bool hdr, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    bool changed = ColorInput("##v", rgba, n, hdr);
    if (ResetButton(FloatsDiffer(rgba, def, n)))
    {
        std::copy(def, def + n, rgba);
        changed = true;
    }
    EndRow();
    return changed;
}

bool Vector(const char* label, float* v, int n, const float* def, float speed, float vMin,
            float vMax, const char* format, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    bool changed = VectorInput("##v", v, n, speed, vMin, vMax, format);
    if (ResetButton(FloatsDiffer(v, def, n)))
    {
        std::copy(def, def + n, v);
        changed = true;
    }
    EndRow();
    return changed;
}

bool Scale(const char* label, float* v, const float* def, float speed, float vMin,
           const char* tooltip)
{
    if (!BeginRowImpl(label, tooltip, &s_scaleLocked))
        return false;
    bool changed = ScaleInput("##v", v, speed, vMin);
    if (ResetButton(FloatsDiffer(v, def, 3)))
    {
        std::copy(def, def + 3, v);
        changed = true;
    }
    EndRow();
    return changed;
}

void Text(const char* label, const char* value, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(value);
    if (ImGui::GetItemRectSize().x > s_grid.cellW)
        Widgets::Tooltip(value);
    EndRow();
}

void TextF(const char* label, const char* format, ...)
{
    char buffer[512];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    Text(label, buffer);
}

void Path(const char* label, const std::string& path)
{
    if (!BeginRow(label))
        return;
    ImGui::AlignTextToFramePadding();
    const char* text = path.empty() ? "None" : path.c_str();
    const float avail = s_grid.cellW;
    if (path.empty() || ImGui::CalcTextSize(text).x <= avail)
        ImGui::TextUnformatted(text);
    else
    {
        // Drop leading characters (whole UTF-8 sequences) until "..." + rest fits.
        const float dots = ImGui::CalcTextSize("...").x;
        const char* start = text;
        const char* end = text + path.size();
        while (start < end && ImGui::CalcTextSize(start, end).x + dots > avail)
        {
            ++start;
            while (start < end && (static_cast<unsigned char>(*start) & 0xC0) == 0x80)
                ++start;
        }
        ImGui::TextUnformatted("...");
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextUnformatted(start, end);
    }
    if (!path.empty())
        Widgets::Tooltip(text);
    EndRow();
}

bool Button(const char* label, const char* text, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    const bool pressed = ImGui::Button(text, { ValueWidth(), 0.0f });
    EndRow();
    return pressed;
}

bool EditButton(const char* label, const char* text, const char* tooltip)
{
    if (!BeginRow(label, tooltip))
        return false;
    const bool pressed = ImGui::Button(text, { ValueWidth(), 0.0f });
    if (pressed)
        ImGui::MarkItemEdited(ImGui::GetItemID());
    EndRow();
    return pressed;
}

} // namespace Editor::PropertyGrid
