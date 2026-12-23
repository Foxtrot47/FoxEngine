#pragma once
#include "Engine/RHI/D3D11Interop.h"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>
#include <imgui.h>
#include <DirectXMath.h>

#include "EditorSelection.h"
#include "EditorThumbnails.h"
#include "Engine/Scene/MeshAddOperation.h"

namespace SE {
class AssetManager;
class SceneRuntime;
class ShaderLibrary;
}

namespace Editor {

class UndoStack;

// ImGui drag-and-drop payload of a Content Browser tile: the asset's
// project-relative generic path, NUL-terminated.
inline constexpr const char* k_assetPayload = "FOX_ASSET";

// Asset browser panel: folder tree of Assets/ on the left, thumbnail grid on
// the right. Meshes are added to the scene via double-click or context menu
// (async import, undoable once added). Scene files are not opened directly:
// the request is handed to the app so it can guard unsaved changes.
class ContentBrowser
{
public:
    // Draws the panel and pumps async thumbnail/import work. readOnly (play
    // mode) blocks adding meshes to the scene. Tiles are drag sources of
    // k_assetPayload.
    void Draw(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
              SE::AssetManager& assets, SE::Rhi::Device& device, ID3D11DeviceContext* ctx,
              const DirectX::XMFLOAT3& spawnPos, bool readOnly);

    // Viewport drop of a dragged asset tile at a world position: meshes are
    // imported asynchronously and placed there (undoable once added),
    // particle presets become an emitter there, scenes are queued as an open
    // request. Returns false for asset kinds that cannot be placed.
    bool PlaceAsset(const std::string& path, const DirectX::XMFLOAT3& position,
                    SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                    SE::AssetManager& assets, SE::Rhi::Device& device, SE::ShaderLibrary& shaders);

    // Scene path the user asked to open since the last call, or empty.
    std::string TakeSceneOpenRequest() { return std::exchange(m_sceneOpenRequest, {}); }
    // Rescans the current folder next frame (e.g. after Save As).
    void RequestRefresh() { m_entriesDirty = true; }

private:
    enum class FileKind { Folder, Mesh, Texture, Scene, Preset, Other };
    struct Entry
    {
        std::string name;
        std::string path; // generic (forward-slash) path
        FileKind kind = FileKind::Other;
    };

    static FileKind ClassifyFile(const std::string& path);
    void RefreshEntries();
    void DrawFolderTree(const std::filesystem::path& dir);
    void DrawBreadcrumb();
    void DrawFilters();
    void DrawGrid(SE::SceneRuntime& scene, SE::AssetManager& assets, bool canModify);
    void DrawTile(const Entry& entry, float tileSize, float labelHeight,
                  SE::SceneRuntime& scene, SE::AssetManager& assets, bool canModify);
    void DrawTileContextMenu(const Entry& entry, SE::SceneRuntime& scene,
                             SE::AssetManager& assets, bool canModify);
    void DrawDragSource(const Entry& entry);
    void PumpMeshAdd(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                     SE::AssetManager& assets, SE::Rhi::Device& device,
                     const DirectX::XMFLOAT3& spawnPos);
    // Adds an emitter configured from the preset at position, selected and undoable.
    bool AddPresetEmitter(const std::string& path, const DirectX::XMFLOAT3& position,
                          SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                          SE::AssetManager& assets, SE::Rhi::Device& device,
                          SE::ShaderLibrary& shaders);
    void DrawStatusLine();
    void NavigateTo(const std::string& dir);
    // placeAt null: the mesh lands at the spawn position current when it finishes.
    bool StartMeshAdd(const std::string& path, SE::AssetManager& assets,
                      const DirectX::XMFLOAT3* placeAt);

    std::string m_currentDir = "Assets";
    std::vector<Entry> m_entries;
    bool m_entriesDirty = true;
    std::string m_selectedPath;
    std::string m_pendingNavigate;
    std::string m_sceneOpenRequest;
    std::string m_statusError;
    ImGuiTextFilter m_filter;
    int m_kindFilter = 0;
    float m_tileSize = 84.0f;
    bool m_readOnly = false; // last Draw's play state; PlaceAsset runs outside Draw
    ThumbnailCache m_thumbs;
    SE::MeshAddOperation m_meshAdd;
    DirectX::XMFLOAT3 m_meshPlacePos = {};
    bool m_meshPlaceAtPos = false;
};

} // namespace Editor
