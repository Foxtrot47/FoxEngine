#include "EditorContentBrowser.h"
#include "Engine/RHI/D3D11Interop.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <imgui.h>

#include "EditorEntityOps.h"
#include "EditorIcons.h"
#include "EditorTheme.h"
#include "EditorWidgets.h"
#include "Engine/Scene/SceneLoader.h"
#include "Engine/Scene/SceneRuntime.h"

namespace fs = std::filesystem;

namespace Editor {

namespace {

std::string LowerExt(const std::string& path)
{
    const size_t dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return (char)tolower(c); });
    return ext;
}

bool IsMeshExt(const std::string& ext)
{
    return ext == ".fbx" || ext == ".gltf" || ext == ".glb" || ext == ".obj";
}

bool IsTextureExt(const std::string& ext)
{
    return ext == ".dds" || ext == ".png" || ext == ".jpg" || ext == ".jpeg" ||
           ext == ".tga" || ext == ".hdr" || ext == ".bmp";
}

// Icon, accent colour and type caption per FileKind (by its integer value:
// Folder, Mesh, Texture, Scene, Preset, Other). hasStrip: the tile shows the
// coloured type strip under its thumbnail.
struct KindStyle
{
    const char* glyph;
    ImU32       color;
    const char* caption;
    bool        hasStrip;
};

KindStyle StyleFor(int kind)
{
    switch (kind)
    {
    case 0:  return { ICON_MD_FOLDER,            IM_COL32(220, 185, 110, 255), "Folder",          false };
    case 1:  return { ICON_MD_CATEGORY,          IM_COL32(110, 200, 140, 255), "Static Mesh",     true };
    case 2:  return { ICON_MD_IMAGE,             IM_COL32(200, 80, 80, 255),   "Texture",         true };
    case 3:  return { ICON_MD_PUBLIC,            IM_COL32(240, 150, 50, 255),  "Level",           true };
    case 4:  return { ICON_MD_GRAIN,             IM_COL32(190, 120, 255, 255), "Particle Preset", true };
    default: return { ICON_MD_INSERT_DRIVE_FILE, IM_COL32(160, 160, 165, 255), "File",            false };
    }
}

bool HasSubdirectory(const fs::path& dir)
{
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(dir, error))
        if (entry.is_directory(error)) return true;
    return false;
}

// Text clipped to maxWidth with a trailing "..." (into buf).
const char* Ellipsize(const char* text, float maxWidth, char* buf, size_t size)
{
    if (ImGui::CalcTextSize(text).x <= maxWidth)
        return text;
    const float dotsW = ImGui::CalcTextSize("...").x;
    size_t len = (std::min)(strlen(text), size - 4);
    while (len > 0 && ImGui::CalcTextSize(text, text + len).x + dotsW > maxWidth)
        --len;
    snprintf(buf, size, "%.*s...", static_cast<int>(len), text);
    return buf;
}

// Large kind glyph centered in a square of side `side` at pos.
void DrawKindGlyph(ImDrawList* dl, const KindStyle& style, ImVec2 pos, float side, float glyphSize)
{
    ImFont* font = LargeIconFont();
    const ImVec2 sz = font ? font->CalcTextSizeA(glyphSize, FLT_MAX, 0.0f, style.glyph)
                           : ImGui::CalcTextSize(style.glyph);
    const ImVec2 at = { pos.x + (side - sz.x) * 0.5f, pos.y + (side - sz.y) * 0.5f };
    if (font)
        dl->AddText(font, glyphSize, at, style.color, style.glyph);
    else
        dl->AddText(at, style.color, style.glyph);
}

} // namespace

ContentBrowser::FileKind ContentBrowser::ClassifyFile(const std::string& path)
{
    const std::string ext = LowerExt(path);
    if (IsMeshExt(ext))
        return FileKind::Mesh;
    if (IsTextureExt(ext))
        return FileKind::Texture;
    if (ext == ".json")
    {
        const std::string generic = fs::path(path).generic_string();
        if (generic.find("/Scenes/") != std::string::npos)
            return FileKind::Scene;
        if (generic.find("/Presets/") != std::string::npos)
            return FileKind::Preset;
    }
    return FileKind::Other;
}

void ContentBrowser::NavigateTo(const std::string& dir)
{
    m_pendingNavigate = dir;
}

void ContentBrowser::RefreshEntries()
{
    m_entries.clear();
    std::error_code error;
    for (const auto& item : fs::directory_iterator(m_currentDir, error))
    {
        Entry entry;
        entry.name = item.path().filename().string();
        entry.path = item.path().generic_string();
        entry.kind = item.is_directory(error) ? FileKind::Folder : ClassifyFile(entry.path);
        m_entries.push_back(std::move(entry));
    }
    std::stable_sort(m_entries.begin(), m_entries.end(),
        [](const Entry& a, const Entry& b) {
            const bool folderA = a.kind == FileKind::Folder;
            const bool folderB = b.kind == FileKind::Folder;
            if (folderA != folderB) return folderA;
            return a.name < b.name;
        });
    m_entriesDirty = false;
}

void ContentBrowser::DrawFolderTree(const fs::path& dir)
{
    std::error_code error;
    for (const auto& item : fs::directory_iterator(dir, error))
    {
        if (!item.is_directory(error))
            continue;
        const std::string path = item.path().generic_string();
        const bool hasChildren = HasSubdirectory(item.path());
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                                   ImGuiTreeNodeFlags_SpanAvailWidth;
        if (!hasChildren)   flags |= ImGuiTreeNodeFlags_Leaf;
        if (m_currentDir == path) flags |= ImGuiTreeNodeFlags_Selected;
        const std::string label =
            ICON_MD_FOLDER " " + item.path().filename().string();
        const bool open = ImGui::TreeNodeEx(label.c_str(), flags);
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
            NavigateTo(path);
        if (open)
        {
            if (hasChildren)
                DrawFolderTree(item.path());
            ImGui::TreePop();
        }
    }
}

void ContentBrowser::DrawBreadcrumb()
{
    // Up, then "[home] Assets > [folder] Bistro > [folder] Textures" with
    // clickable segments, then refresh.
    const size_t lastSlash = m_currentDir.find_last_of('/');
    ImGui::BeginDisabled(lastSlash == std::string::npos);
    if (Widgets::IconButton("##up", ICON_MD_ARROW_UPWARD, "Parent folder") &&
        lastSlash != std::string::npos)
        NavigateTo(m_currentDir.substr(0, lastSlash));
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, 6.0f);

    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, 4.0f);
    size_t begin = 0;
    bool first = true;
    char label[256];
    while (begin <= m_currentDir.size())
    {
        const size_t slash = m_currentDir.find('/', begin);
        const size_t end = slash == std::string::npos ? m_currentDir.size() : slash;
        const bool current = slash == std::string::npos;
        if (!first)
        {
            ImGui::SameLine(0.0f, 2.0f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled(ICON_MD_CHEVRON_RIGHT);
            ImGui::SameLine(0.0f, 2.0f);
        }
        snprintf(label, sizeof(label), "%s %.*s", first ? ICON_MD_HOME : ICON_MD_FOLDER,
                 static_cast<int>(end - begin), m_currentDir.c_str() + begin);
        first = false;
        ImGui::PushID(static_cast<int>(begin));
        if (!current)
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(ImGuiCol_TextDisabled));
        if (ImGui::Button(label) && !current)
            NavigateTo(m_currentDir.substr(0, end));
        if (!current)
            ImGui::PopStyleColor();
        ImGui::PopID();
        if (current)
            break;
        begin = slash + 1;
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::SameLine(0.0f, 12.0f);
    if (Widgets::IconButton("##refresh", ICON_MD_REFRESH, "Rescan this folder"))
        m_entriesDirty = true;
}

void ContentBrowser::DrawTileContextMenu(const Entry& entry, SE::SceneRuntime& scene,
                                         SE::AssetManager& assets, bool canModify)
{
    if (!Widgets::BeginPopupContextItem("##ctx"))
        return;
    m_selectedPath = entry.path;
    switch (entry.kind)
    {
    case FileKind::Mesh:
        if (Widgets::MenuItem(ICON_MD_ADD, "Add to Scene", nullptr, false, canModify))
            StartMeshAdd(entry.path, assets, nullptr);
        break;
    case FileKind::Scene:
        if (Widgets::MenuItem(ICON_MD_FOLDER_OPEN, "Open Scene", nullptr, false, !scene.IsLoading()))
            m_sceneOpenRequest = entry.path;
        break;
    case FileKind::Folder:
        if (Widgets::MenuItem(ICON_MD_FOLDER_OPEN, "Open"))
            NavigateTo(entry.path);
        break;
    default:
        break;
    }
    if (Widgets::MenuItem(ICON_MD_CONTENT_COPY, "Copy Path"))
        ImGui::SetClipboardText(entry.path.c_str());
    Widgets::EndPopup();
}

void ContentBrowser::DrawDragSource(const Entry& entry)
{
    if (entry.kind == FileKind::Folder || !ImGui::BeginDragDropSource())
        return;
    ImGui::SetDragDropPayload(k_assetPayload, entry.path.c_str(), entry.path.size() + 1);
    const KindStyle style = StyleFor(static_cast<int>(entry.kind));
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(style.color), "%s", style.glyph);
    ImGui::SameLine();
    ImGui::TextUnformatted(entry.name.c_str());
    ImGui::TextDisabled("%s", style.caption);
    ImGui::EndDragDropSource();
}

void ContentBrowser::DrawTile(const Entry& entry, float tileSize, float labelHeight,
                              SE::SceneRuntime& scene, SE::AssetManager& assets,
                              bool canModify)
{
    ImGui::PushID(entry.path.c_str());
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 tileMax = { pos.x + tileSize, pos.y + tileSize + labelHeight };
    ImGui::InvisibleButton("##tile", { tileSize, tileSize + labelHeight });
    const bool hovered = ImGui::IsItemHovered();
    if (ImGui::IsItemActivated())
        m_selectedPath = entry.path;
    const bool doubleClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    if (hovered && !ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        ImGui::SetTooltip("%s", entry.path.c_str());
    DrawDragSource(entry);
    DrawTileContextMenu(entry, scene, assets, canModify);
    if (doubleClicked)
    {
        switch (entry.kind)
        {
        case FileKind::Folder: NavigateTo(entry.path); break;
        case FileKind::Mesh:   if (canModify) StartMeshAdd(entry.path, assets, nullptr); break;
        case FileKind::Preset: break; // placed by dragging into the viewport
        case FileKind::Scene:  if (!scene.IsLoading()) m_sceneOpenRequest = entry.path; break;
        default: break;
        }
    }

    if (!ImGui::IsRectVisible(pos, tileMax))
    {
        ImGui::PopID();
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const KindStyle style = StyleFor(static_cast<int>(entry.kind));
    const bool selected = m_selectedPath == entry.path;
    const bool folder = entry.kind == FileKind::Folder;
    const float rounding = 4.0f;
    const ImVec2 thumbMax = { pos.x + tileSize, pos.y + tileSize };

    // Card: folders are bare icons (UE), files get a raised card whose
    // thumbnail sits on a darker well.
    if (!folder)
    {
        dl->AddRectFilled(pos, tileMax, hovered ? IM_COL32(62, 62, 68, 255)
                                                : IM_COL32(46, 46, 50, 255), rounding);
        dl->AddRectFilled(pos, thumbMax, IM_COL32(28, 28, 31, 255), rounding,
                          ImDrawFlags_RoundCornersTop);
    }
    else if (hovered || selected)
        dl->AddRectFilled(pos, tileMax, IM_COL32(255, 255, 255, selected ? 18 : 12), rounding);

    ID3D11ShaderResourceView* srv =
        entry.kind == FileKind::Texture ? m_thumbs.Get(entry.path) : nullptr;
    if (srv)
    {
        const float inset = 4.0f;
        dl->AddImage((ImTextureID)srv, { pos.x + inset, pos.y + inset },
                     { thumbMax.x - inset, thumbMax.y - inset });
    }
    else
        DrawKindGlyph(dl, style, pos, tileSize, folder ? tileSize * 0.62f : tileSize * 0.5f);

    if (style.hasStrip)
        dl->AddRectFilled({ pos.x, thumbMax.y - 3.0f }, { thumbMax.x, thumbMax.y }, style.color);

    // Importing marker on the mesh currently being added.
    if (entry.kind == FileKind::Mesh && entry.path == m_meshAdd.GetPath())
    {
        const SE::MeshAddState state = m_meshAdd.GetState();
        if (state == SE::MeshAddState::Preparing || state == SE::MeshAddState::Uploading)
        {
            const float pulse = 0.5f + 0.5f * (float)sin(ImGui::GetTime() * 6.0);
            dl->AddRect(pos, thumbMax, IM_COL32(120, 190, 255, (int)(120 + 135 * pulse)),
                        rounding, 0, 2.0f);
        }
    }

    // Name (ellipsized) and, for files, the type caption.
    const float padX = 5.0f;
    const float textW = tileSize - padX * 2.0f;
    char clipped[256];
    const char* name = Ellipsize(entry.name.c_str(), textW, clipped, sizeof(clipped));
    const float lineH = ImGui::GetTextLineHeight();
    if (folder)
    {
        const float nameW = ImGui::CalcTextSize(name).x;
        dl->AddText({ pos.x + (tileSize - nameW) * 0.5f, pos.y + tileSize + 3.0f },
                    ImGui::GetColorU32(ImGuiCol_Text), name);
    }
    else
    {
        dl->AddText({ pos.x + padX, pos.y + tileSize + 4.0f },
                    ImGui::GetColorU32(ImGuiCol_Text), name);
        dl->AddText({ pos.x + padX, pos.y + tileSize + 4.0f + lineH },
                    ImGui::GetColorU32(ImGuiCol_TextDisabled),
                    Ellipsize(style.caption, textW, clipped, sizeof(clipped)));
    }

    if (selected)
        dl->AddRect({ pos.x - 1.0f, pos.y - 1.0f }, { tileMax.x + 1.0f, tileMax.y + 1.0f },
                    Widgets::k_accentColor, rounding + 1.0f, 0, 2.0f);
    else if (hovered && !folder)
        dl->AddRect(pos, tileMax, IM_COL32(255, 255, 255, 40), rounding);

    ImGui::PopID();
}

void ContentBrowser::DrawGrid(SE::SceneRuntime& scene, SE::AssetManager& assets,
                              bool canModify)
{
    const float tileSize = m_tileSize;
    const float pad = 10.0f;
    const float labelHeight = ImGui::GetTextLineHeight() * 2.0f + 10.0f;
    // Wrap against the visible clip edge rather than a precomputed column
    // count so tiles never straddle the right border.
    const float clipRight = ImGui::GetWindowDrawList()->GetClipRectMax().x;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6.0f); // top margin below breadcrumb
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4.0f);
    bool first = true;
    for (const auto& entry : m_entries)
    {
        if (!m_filter.PassFilter(entry.name.c_str())) continue;
        if (m_kindFilter != 0 && entry.kind != FileKind::Folder &&
            static_cast<int>(entry.kind) != m_kindFilter) continue;
        if (!first && ImGui::GetItemRectMax().x + pad + tileSize <= clipRight)
            ImGui::SameLine(0.0f, pad);
        else if (!first)
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4.0f);
        DrawTile(entry, tileSize, labelHeight, scene, assets, canModify);
        first = false;
    }
    // Clicking empty grid space clears the asset selection.
    if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        m_selectedPath.clear();
}

bool ContentBrowser::StartMeshAdd(const std::string& path, SE::AssetManager& assets,
                                  const DirectX::XMFLOAT3* placeAt)
{
    const SE::MeshAddState state = m_meshAdd.GetState();
    if (state == SE::MeshAddState::Preparing || state == SE::MeshAddState::Uploading)
    {
        m_statusError = "Wait for the current mesh import to finish";
        return false; // one import at a time
    }
    m_statusError.clear();
    m_meshPlaceAtPos = placeAt != nullptr;
    if (placeAt)
        m_meshPlacePos = *placeAt;
    return m_meshAdd.Start(path, assets.CaptureSnapshot());
}

// Pumps async import work; a finished mesh is added (at its drop position,
// else spawnPos), selected and recorded on the undo stack.
void ContentBrowser::PumpMeshAdd(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                                 SE::AssetManager& assets, SE::Rhi::Device& device,
                                 const DirectX::XMFLOAT3& spawnPos)
{
    m_meshAdd.PumpUploads(device, assets);
    if (auto result = m_meshAdd.TakeResult())
    {
        const DirectX::XMFLOAT3 position = m_meshPlaceAtPos ? m_meshPlacePos : spawnPos;
        m_meshPlaceAtPos = false;
        const int index = scene.AddLoadedMesh(result->path, std::move(result->mesh),
                                              std::move(result->materials), position);
        if (index >= 0)
        {
            const Selection added{ Selection::Kind::Mesh, index };
            sel.Set(added);
            PushSpawnUndo(scene, undo, sel, added, "Add Mesh");
        }
    }
    if (m_meshAdd.GetState() == SE::MeshAddState::Failed && m_statusError.empty())
        m_statusError = m_meshAdd.GetError();
}

bool ContentBrowser::AddPresetEmitter(const std::string& path, const DirectX::XMFLOAT3& position,
                                      SE::SceneRuntime& scene, SelectionSet& sel,
                                      UndoStack& undo, SE::AssetManager& assets,
                                      SE::Rhi::Device& device, SE::ShaderLibrary& shaders)
{
    SE::SceneDescriptor::ParticleEmitterDesc preset;
    if (!SE::SceneLoader::LoadParticlePreset(path, preset))
    {
        m_statusError = "Cannot load particle preset " + path;
        return false;
    }
    preset.position = { position.x, position.y, position.z };
    preset.sourceEntityID = 0;
    if (preset.name.empty())
        preset.name = fs::path(path).stem().string();
    if (!scene.AddParticleEmitter(position))
    {
        m_statusError = "Cannot create a particle emitter";
        return false;
    }

    const int index = static_cast<int>(scene.particleSystems.size()) - 1;
    SE::ParticleSystem& ps = *scene.particleSystems[index];
    const int oldMax = ps.config.maxParticles;
    SE::SceneRuntime::ApplyParticleDescToSystem(preset, ps);
    scene.particleEmitterDescs[index] = preset;
    if (!preset.texture.empty())
        ps.SetTexture(assets.FindTexture(preset.texture));
    if (oldMax != ps.config.maxParticles)
        ps.Init(device, shaders);

    // Show the preset in the emitter's Details preset picker.
    const std::string generic = fs::path(path).generic_string();
    for (int p = 0; p < static_cast<int>(scene.particlePresetFiles.size()); ++p)
        if (fs::path(scene.particlePresetFiles[p]).generic_string() == generic)
        {
            if (index < static_cast<int>(scene.selectedParticlePreset.size()))
                scene.selectedParticlePreset[index] = p;
            break;
        }

    const Selection added{ Selection::Kind::Emitter, index };
    sel.Set(added);
    PushSpawnUndo(scene, undo, sel, added, "Add Particle Emitter");
    m_statusError.clear();
    return true;
}

bool ContentBrowser::PlaceAsset(const std::string& path, const DirectX::XMFLOAT3& position,
                                SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                                SE::AssetManager& assets, SE::Rhi::Device& device,
                                SE::ShaderLibrary& shaders)
{
    const bool canModify = scene.HasScene() && !scene.IsLoading() && !m_readOnly;
    switch (ClassifyFile(path))
    {
    case FileKind::Mesh:
        return canModify && StartMeshAdd(path, assets, &position);
    case FileKind::Preset:
        return canModify && AddPresetEmitter(path, position, scene, sel, undo, assets,
                                             device, shaders);
    case FileKind::Scene:
        if (scene.IsLoading())
            return false;
        m_sceneOpenRequest = path;
        return true;
    default:
        return false;
    }
}

void ContentBrowser::DrawStatusLine()
{
    const SE::MeshAddState state = m_meshAdd.GetState();
    if (state == SE::MeshAddState::Preparing || state == SE::MeshAddState::Uploading)
    {
        const int dots = 1 + (int)(ImGui::GetTime() * 2.0) % 3;
        ImGui::Text("Importing %s%.*s", m_meshAdd.GetPath().c_str(), dots, "...");
    }
    else if (!m_statusError.empty())
        ImGui::TextColored({ 1.0f, 0.35f, 0.35f, 1.0f }, ICON_MD_ERROR_OUTLINE " %s",
                           m_statusError.c_str());
    else if (!m_selectedPath.empty())
        ImGui::TextDisabled("%s", m_selectedPath.c_str());
    else
        ImGui::TextDisabled("%d items", static_cast<int>(m_entries.size()));
}

void ContentBrowser::DrawFilters()
{
    ImGui::SetNextItemWidth((std::max)(120.0f, ImGui::GetContentRegionAvail().x - 245.0f));
    if (ImGui::InputTextWithHint("##search", ICON_MD_SEARCH " Search this folder...",
                                  m_filter.InputBuf, IM_ARRAYSIZE(m_filter.InputBuf)))
        m_filter.Build();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(115.0f);
    ImGui::Combo("##type", &m_kindFilter, "All assets\0Meshes\0Textures\0Scenes\0Presets\0Other\0");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    Widgets::SliderFloat("##size", &m_tileSize, 56.0f, 144.0f, "Size %.0f");
    Widgets::Tooltip("Thumbnail size");
}

void ContentBrowser::Draw(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                          SE::AssetManager& assets, SE::Rhi::Device& device,
                          ID3D11DeviceContext* ctx,
                          const DirectX::XMFLOAT3& spawnPos, bool readOnly)
{
    m_readOnly = readOnly;
    m_thumbs.Update(device, ctx);
    // A finished import waits for edit mode instead of landing in the play scene.
    if (!readOnly)
        PumpMeshAdd(scene, sel, undo, assets, device, spawnPos);

    ImGui::Begin("Content Browser");
    if (!m_pendingNavigate.empty())
    {
        m_currentDir = m_pendingNavigate;
        m_pendingNavigate.clear();
        m_entriesDirty = true;
        m_selectedPath.clear();
    }
    if (m_entriesDirty)
        RefreshEntries();

    const bool canModify = scene.HasScene() && !scene.IsLoading() && !readOnly;
    const float statusHeight = ImGui::GetTextLineHeightWithSpacing() + 4.0f;

    if (ImGui::BeginChild("##folders", { 190.0f, 0.0f }, ImGuiChildFlags_ResizeX))
    {
        ImGuiTreeNodeFlags rootFlags = ImGuiTreeNodeFlags_OpenOnArrow |
                                       ImGuiTreeNodeFlags_SpanAvailWidth |
                                       ImGuiTreeNodeFlags_DefaultOpen;
        if (m_currentDir == "Assets")
            rootFlags |= ImGuiTreeNodeFlags_Selected;
        const bool open = ImGui::TreeNodeEx(ICON_MD_HOME " Assets", rootFlags);
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
            NavigateTo("Assets");
        if (open)
        {
            DrawFolderTree("Assets");
            ImGui::TreePop();
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginGroup();
    DrawBreadcrumb();
    DrawFilters();
    if (ImGui::BeginChild("##grid", { 0.0f, -statusHeight }))
        DrawGrid(scene, assets, canModify);
    ImGui::EndChild();
    DrawStatusLine();
    ImGui::EndGroup();

    ImGui::End();
}

} // namespace Editor
