#include "EditorStatusBar.h"
#include "EditorConsole.h"
#include "EditorIcons.h"
#include "EditorSystemMonitor.h"
#include "EditorWidgets.h"
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace Editor {

namespace {

constexpr ImU32 k_warningColor   = IM_COL32(255, 215, 80, 255);
constexpr ImU32 k_errorColor     = IM_COL32(255, 105, 105, 255);
constexpr ImU32 k_statValueColor = IM_COL32(190, 190, 190, 255);
constexpr float k_separatorWidth = 13.0f; // 6px + 1px line + 6px in Widgets::ToolbarSeparator

void FormatBytesSingle(uint64_t bytes, char* buf, size_t bufSize)
{
    constexpr double k_mib = 1024.0 * 1024.0;
    constexpr double k_gib = 1024.0 * 1024.0 * 1024.0;
    if (bytes >= static_cast<uint64_t>(k_gib))
        snprintf(buf, bufSize, "%.2f GB", static_cast<double>(bytes) / k_gib);
    else
        snprintf(buf, bufSize, "%.0f MB", static_cast<double>(bytes) / k_mib);
}

void FormatUsagePair(uint64_t used, uint64_t total, char* buf, size_t bufSize)
{
    if (total == 0)
    {
        FormatBytesSingle(used, buf, bufSize);
        return;
    }
    constexpr double k_mib = 1024.0 * 1024.0;
    constexpr double k_gib = 1024.0 * 1024.0 * 1024.0;
    if (total >= static_cast<uint64_t>(k_gib))
    {
        const double usedGb  = static_cast<double>(used) / k_gib;
        const double totalGb = static_cast<double>(total) / k_gib;
        if (totalGb >= 10.0 && std::fabs(totalGb - std::round(totalGb)) < 0.05)
            snprintf(buf, bufSize, "%.1f/%.0f GB", usedGb, std::round(totalGb));
        else
            snprintf(buf, bufSize, "%.1f/%.1f GB", usedGb, totalGb);
    }
    else
    {
        snprintf(buf, bufSize, "%.0f/%.0f MB",
                 static_cast<double>(used) / k_mib,
                 static_cast<double>(total) / k_mib);
    }
}

ImU32 UsageColor(float percent)
{
    if (percent >= 95.0f) return k_errorColor;
    if (percent >= 85.0f) return k_warningColor;
    return k_statValueColor;
}

float RatioPercent(uint64_t used, uint64_t total)
{
    if (total == 0)
        return 0.0f;
    return std::clamp(static_cast<float>(100.0 * static_cast<double>(used) / static_cast<double>(total)),
                      0.0f, 100.0f);
}

struct StatChip
{
    const char* label = "";
    char        value[40] = {};
    ImU32       valueColor = k_statValueColor;
    char        tooltip[256] = {};
};

float MeasureChipWidth(const StatChip& chip)
{
    float w = ImGui::CalcTextSize(chip.value).x;
    if (chip.label[0] != '\0')
        w += ImGui::CalcTextSize(chip.label).x;
    return w;
}

void DrawChip(const StatChip& chip)
{
    ImGui::BeginGroup();
    ImGui::AlignTextToFramePadding();
    if (chip.label[0] != '\0')
    {
        ImGui::TextDisabled("%s", chip.label);
        ImGui::SameLine(0.0f, 0.0f);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, chip.valueColor);
    ImGui::TextUnformatted(chip.value);
    ImGui::PopStyleColor();
    ImGui::EndGroup();
    Widgets::Tooltip(chip.tooltip);
}

} // namespace

StatusBar::StatusBar() = default;
StatusBar::~StatusBar() = default;

void StatusBar::Draw(const StatusBarInfo& info)
{
    if (!m_monitor)
        m_monitor = std::make_unique<SystemMonitor>();
    m_monitor->Update(info.adapterLuid, info.frameMs, info.gpuFrameMs);
    const SystemTelemetry& tel = m_monitor->Data();

    const ImGuiStyle& style = ImGui::GetStyle();
    const float height = ImGui::GetFrameHeight() + 6.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 8.0f, 3.0f });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(18, 18, 18, 255));
    const bool open = ImGui::BeginViewportSideBar("##FoxStatusBar", ImGui::GetMainViewport(),
        ImGuiDir_Down, height,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (!open)
    {
        ImGui::End();
        return;
    }

    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled(ICON_MD_DESCRIPTION);
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::TextUnformatted(info.sceneFile[0] != '\0' ? info.sceneFile : "No scene");
    if (info.dirty)
    {
        ImGui::SameLine(0.0f, 2.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, k_warningColor);
        ImGui::TextUnformatted("*");
        ImGui::PopStyleColor();
        Widgets::Tooltip("Unsaved changes (Ctrl+S saves)");
    }

    Widgets::ToolbarSeparator();
    if (info.playColor != 0)
        ImGui::PushStyleColor(ImGuiCol_Text, info.playColor);
    ImGui::TextUnformatted(info.playState);
    if (info.playColor != 0)
        ImGui::PopStyleColor();

    // Prepare right-side telemetry chips so the log line clips cleanly before them.
    StatChip chips[5];
    // 0: CPU
    chips[0].label = "CPU ";
    snprintf(chips[0].value, sizeof(chips[0].value), "%.0f%%", tel.cpuPercent);
    chips[0].valueColor = UsageColor(tel.cpuPercent);
    snprintf(chips[0].tooltip, sizeof(chips[0].tooltip),
             "CPU Usage\nSystem: %.1f%%\nEditor: %.1f%%",
             tel.cpuPercent, tel.processCpuPercent);

    // 1: RAM
    chips[1].label = "RAM ";
    FormatUsagePair(tel.ramUsedBytes, tel.ramTotalBytes, chips[1].value, sizeof(chips[1].value));
    chips[1].valueColor = UsageColor(RatioPercent(tel.ramUsedBytes, tel.ramTotalBytes));
    {
        char procWs[32], procPriv[32], sysUsed[32], sysTotal[32];
        FormatBytesSingle(tel.processRamBytes, procWs, sizeof(procWs));
        FormatBytesSingle(tel.processPrivateRamBytes, procPriv, sizeof(procPriv));
        FormatBytesSingle(tel.ramUsedBytes, sysUsed, sizeof(sysUsed));
        FormatBytesSingle(tel.ramTotalBytes, sysTotal, sizeof(sysTotal));
        snprintf(chips[1].tooltip, sizeof(chips[1].tooltip),
                 "Memory (RAM)\nSystem: %s / %s (%.0f%%)\nEditor Working Set: %s\nEditor Private: %s",
                 sysUsed, sysTotal, RatioPercent(tel.ramUsedBytes, tel.ramTotalBytes), procWs, procPriv);
    }

    // 2: GPU
    chips[2].label = "GPU ";
    if (tel.gpuAvailable)
    {
        snprintf(chips[2].value, sizeof(chips[2].value), "%.0f%%", tel.gpuPercent);
        chips[2].valueColor = UsageColor(tel.gpuPercent);
        const char* adapter = tel.adapterName.empty() ? "GPU" : tel.adapterName.c_str();
        if (tel.gpuFromAdapter)
        {
            snprintf(chips[2].tooltip, sizeof(chips[2].tooltip),
                     "%s\nSystem GPU: %.1f%%\nEditor GPU: %.1f%%\nGPU Frame: %.2f ms",
                     adapter, tel.gpuPercent, tel.processGpuPercent, info.gpuFrameMs);
        }
        else
        {
            snprintf(chips[2].tooltip, sizeof(chips[2].tooltip),
                     "%s\nEditor GPU (frame): %.1f%% (%.2f / %.2f ms)",
                     adapter, tel.gpuPercent, info.gpuFrameMs, info.frameMs);
        }
    }
    else
    {
        snprintf(chips[2].value, sizeof(chips[2].value), "--");
        chips[2].valueColor = ImGui::GetColorU32(ImGuiCol_TextDisabled);
        snprintf(chips[2].tooltip, sizeof(chips[2].tooltip), "GPU utilization unavailable");
    }

    // 3: GPU VRAM
    chips[3].label = "VRAM ";
    if (tel.vramAvailable)
    {
        FormatUsagePair(tel.vramUsedBytes, tel.vramTotalBytes, chips[3].value, sizeof(chips[3].value));
        chips[3].valueColor = UsageColor(RatioPercent(tel.vramUsedBytes, tel.vramTotalBytes));
        const char* adapter = tel.adapterName.empty() ? "GPU" : tel.adapterName.c_str();
        char usedStr[32], totalStr[32], procStr[32], budgetStr[32];
        FormatBytesSingle(tel.vramUsedBytes, usedStr, sizeof(usedStr));
        FormatBytesSingle(tel.vramTotalBytes, totalStr, sizeof(totalStr));
        FormatBytesSingle(tel.processVramBytes, procStr, sizeof(procStr));
        FormatBytesSingle(tel.processVramBudgetBytes, budgetStr, sizeof(budgetStr));
        if (tel.adapterVramAvailable)
        {
            snprintf(chips[3].tooltip, sizeof(chips[3].tooltip),
                     "GPU Memory (VRAM) - %s\nSystem Used: %s / %s\nEditor Used: %s (Budget: %s)",
                     adapter, usedStr, totalStr, procStr, budgetStr);
        }
        else
        {
            snprintf(chips[3].tooltip, sizeof(chips[3].tooltip),
                     "GPU Memory (VRAM) - %s\nEditor Used: %s / %s (Budget: %s)",
                     adapter, procStr, totalStr, budgetStr);
        }
    }
    else
    {
        snprintf(chips[3].value, sizeof(chips[3].value), "--");
        chips[3].valueColor = ImGui::GetColorU32(ImGuiCol_TextDisabled);
        snprintf(chips[3].tooltip, sizeof(chips[3].tooltip), "GPU VRAM info unavailable");
    }

    // 4: FPS
    chips[4].label = "";
    snprintf(chips[4].value, sizeof(chips[4].value), "%.0f FPS", info.fps);
    chips[4].valueColor = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    snprintf(chips[4].tooltip, sizeof(chips[4].tooltip),
             "Frame Rate: %.1f FPS (%.2f ms)", info.fps, info.frameMs);

    const float progressWidth = 120.0f;
    float rightWidth = k_separatorWidth * 4.0f;
    for (const StatChip& chip : chips)
        rightWidth += MeasureChipWidth(chip);
    if (info.loading)
        rightWidth += ImGui::CalcTextSize(info.loadPhase).x + progressWidth + style.ItemSpacing.x + k_separatorWidth;
    const float rightStart = ImGui::GetWindowWidth() - style.WindowPadding.x - rightWidth;

    SE::LogLevel level = SE::LogLevel::Info;
    const bool hasLog = info.console->CopyLastMessage(m_lastLog, level);
    if (hasLog)
    {
        Widgets::ToolbarSeparator();
        ImU32 color = ImGui::GetColorU32(ImGuiCol_TextDisabled);
        const char* icon = ICON_MD_INFO_OUTLINE;
        switch (level)
        {
        case SE::LogLevel::Error:
        case SE::LogLevel::Fatal:
            color = k_errorColor;
            icon  = ICON_MD_ERROR;
            break;
        case SE::LogLevel::Warning:
            color = k_warningColor;
            icon  = ICON_MD_WARNING;
            break;
        default:
            break;
        }
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float clipRight = ImGui::GetWindowPos().x + rightStart - style.ItemSpacing.x * 2.0f;
        if (clipRight > pos.x)
        {
            ImGui::PushClipRect(pos, { clipRight, pos.y + height }, true);
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextUnformatted(icon);
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::TextUnformatted(m_lastLog.c_str());
            ImGui::PopStyleColor();
            ImGui::PopClipRect();
        }
    }

    ImGui::SameLine();
    // The log line is clipped before rightStart; without it keep the cursor
    // past the play state on a very narrow window.
    ImGui::SetCursorPosX(hasLog ? rightStart : (std::max)(ImGui::GetCursorPosX(), rightStart));
    if (info.loading)
    {
        ImGui::TextDisabled("%s", info.loadPhase);
        ImGui::SameLine();
        ImGui::ProgressBar(std::clamp(info.loadProgress, 0.0f, 1.0f),
                           { progressWidth, ImGui::GetTextLineHeight() * 0.6f }, "");
        Widgets::ToolbarSeparator();
    }
    for (size_t i = 0; i < std::size(chips); ++i)
    {
        if (i > 0)
            Widgets::ToolbarSeparator();
        DrawChip(chips[i]);
    }
    ImGui::End();
}

} // namespace Editor
