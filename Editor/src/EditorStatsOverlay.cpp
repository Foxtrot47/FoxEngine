#include "EditorStatsOverlay.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Scene/SceneRuntime.h"
#include "Engine/Scripting/ScriptSystem.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace Editor {
namespace {

constexpr ImU32 k_labelColor = IM_COL32(170, 170, 170, 255);
constexpr ImU32 k_valueColor = IM_COL32(230, 230, 230, 255);
constexpr ImU32 k_scopeColor = IM_COL32(150, 190, 235, 255);

ImU32 TimeColor(float ms)
{
    if (ms <= 16.7f) return IM_COL32(110, 215, 110, 255);
    if (ms <= 33.4f) return IM_COL32(240, 205, 80, 255);
    return IM_COL32(240, 95, 85, 255);
}

// Fixed-capacity rows: the overlay draws every frame without allocating.
class Rows
{
public:
    struct Row
    {
        char  label[40];
        char  value[48];
        ImU32 labelColor;
        ImU32 valueColor;
    };

    void Add(const char* label, ImU32 labelColor, ImU32 valueColor, const char* format, ...)
    {
        if (m_count == k_capacity)
            return;
        Row& row = m_rows[m_count++];
        snprintf(row.label, sizeof(row.label), "%s", label);
        va_list args;
        va_start(args, format);
        vsnprintf(row.value, sizeof(row.value), format, args);
        va_end(args);
        row.labelColor = labelColor;
        row.valueColor = valueColor;
    }

    int Count() const { return m_count; }
    const Row& operator[](int i) const { return m_rows[i]; }

private:
    static constexpr int k_capacity = 60;
    Row m_rows[k_capacity];
    int m_count = 0;
};

} // namespace

void DrawStatsOverlay(const SE::SceneRuntime& scene, const SE::AssetManager& assets,
                      const SE::ScriptUiStats* gameUi, float frameMs, uint32_t width, uint32_t height,
                      ImVec2 imageMin, ImVec2 imageMax)
{
    Rows rows;
    const float fps = frameMs > 0.0f ? 1000.0f / frameMs : 0.0f;
    rows.Add("Frame", k_labelColor, TimeColor(frameMs), "%.2f ms  (%.0f fps)", frameMs, fps);
    const float gpuMs = scene.GetGpuFrameMs();
    rows.Add("GPU", k_labelColor, TimeColor(gpuMs), "%.2f ms", gpuMs);
    for (const auto& [name, ms] : scene.GetGpuTimings())
    {
        char label[40];
        snprintf(label, sizeof(label), "  %s", name.c_str());
        rows.Add(label, k_scopeColor, k_scopeColor, "%.2f ms", ms);
    }
    constexpr double k_gigabyte = 1024.0 * 1024.0 * 1024.0;
    const SE::Rhi::MemoryStats memory = scene.GetGpuMemory();
    rows.Add("GPU memory", k_labelColor, k_valueColor, "%.2f of %.2f GB", memory.used / k_gigabyte, memory.budget / k_gigabyte);
    for (size_t i = 0; i < SE::Rhi::k_memoryKinds; ++i)
    {
        char label[40];
        snprintf(label, sizeof(label), "  %s", SE::Rhi::ToString(static_cast<SE::Rhi::MemoryKind>(i)));
        rows.Add(label, k_scopeColor, k_scopeColor, "%.2f GB", memory.kinds[i] / k_gigabyte);
    }
    rows.Add("  unused", k_scopeColor, k_scopeColor, "%.2f GB", memory.unused / k_gigabyte);
    rows.Add("  foreign", k_scopeColor, k_scopeColor, "%.2f GB", memory.foreign / k_gigabyte);
    rows.Add("Resolution", k_labelColor, k_valueColor, "%u x %u", width, height);
    const SE::ForwardPipeline& pipeline = scene.pipeline;
    rows.Add("Draw calls", k_labelColor, k_valueColor, "%u", pipeline.GetLastDrawCalls());
    rows.Add("Culled", k_labelColor, k_valueColor, "%u", pipeline.GetLastCulledCount());
    rows.Add("Occluded", k_labelColor, k_valueColor, "%u", pipeline.GetLastOccludedCount());
    rows.Add("Instanced", k_labelColor, k_valueColor, "%u draws / %u submeshes",
             pipeline.GetLastInstancedDraws(), pipeline.GetLastInstancedItems());
    rows.Add("Shadow draws", k_labelColor, k_valueColor, "%u", scene.GetShadowDrawCalls());
    rows.Add("Planar draws", k_labelColor, k_valueColor, "%u", scene.GetPlanarDrawCalls());
    rows.Add("Cached meshes", k_labelColor, k_valueColor, "%u", assets.CachedMeshCount());
    rows.Add("Cached textures", k_labelColor, k_valueColor, "%u", assets.CachedTextureCount());
    if (gameUi)
    {
        rows.Add("Game UI", k_labelColor, k_valueColor, "%.2f ms", gameUi->updateMs + gameUi->paintMs);
        rows.Add("UI elements", k_labelColor, k_valueColor, "%u (%u prims, %u draws)", gameUi->nodes,
                 gameUi->primitives, gameUi->drawCalls);
    }
    const SE::ToneMap::ExposureStats& exposure = scene.toneMap.GetExposureStats();
    if (exposure.valid)
        rows.Add("EV100", k_labelColor, k_valueColor, "%.2f  (comp %+.2f)",
                 exposure.adaptedEV100, exposure.compensationEV);

    float labelWidth = 0.0f, valueWidth = 0.0f;
    for (int i = 0; i < rows.Count(); ++i)
    {
        labelWidth = (std::max)(labelWidth, ImGui::CalcTextSize(rows[i].label).x);
        valueWidth = (std::max)(valueWidth, ImGui::CalcTextSize(rows[i].value).x);
    }
    const float padding = 8.0f;
    const float gap = 18.0f;
    const float lineHeight = ImGui::GetTextLineHeight() + 1.0f;
    const ImVec2 size = { padding * 2.0f + labelWidth + gap + valueWidth,
                          padding * 2.0f + lineHeight * static_cast<float>(rows.Count()) };
    const ImVec2 origin = { (std::max)(imageMin.x + 4.0f, imageMax.x - size.x - 10.0f),
                            imageMin.y + 10.0f };

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(imageMin, imageMax, true);
    dl->AddRectFilled(origin, { origin.x + size.x, origin.y + size.y }, IM_COL32(8, 8, 8, 175), 4.0f);
    dl->AddRect(origin, { origin.x + size.x, origin.y + size.y }, IM_COL32(255, 255, 255, 25), 4.0f);
    const float valueRight = origin.x + size.x - padding;
    for (int i = 0; i < rows.Count(); ++i)
    {
        const float y = origin.y + padding + lineHeight * static_cast<float>(i);
        dl->AddText({ origin.x + padding, y }, rows[i].labelColor, rows[i].label);
        const float w = ImGui::CalcTextSize(rows[i].value).x;
        dl->AddText({ valueRight - w, y }, rows[i].valueColor, rows[i].value);
    }
    dl->PopClipRect();
}

void DrawRealtimeOffBadge(ImVec2 imageMin, ImVec2 imageMax)
{
    constexpr const char* k_text = "Realtime Off  (Ctrl+R)";
    const ImVec2 textSize = ImGui::CalcTextSize(k_text);
    const ImVec2 pos = { imageMin.x + 10.0f, imageMin.y + 10.0f };
    const ImVec2 max = { pos.x + textSize.x + 16.0f, pos.y + textSize.y + 8.0f };
    if (max.x > imageMax.x || max.y > imageMax.y)
        return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, max, IM_COL32(120, 70, 10, 200), 4.0f);
    dl->AddText({ pos.x + 8.0f, pos.y + 4.0f }, IM_COL32(255, 225, 170, 255), k_text);
}

} // namespace Editor
