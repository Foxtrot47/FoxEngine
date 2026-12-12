#include "EditorStatusBar.h"
#include "EditorConsole.h"
#include "EditorIcons.h"
#include "EditorWidgets.h"
#include <imgui_internal.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#include <psapi.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <d3dkmthk.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace Editor {

namespace {

constexpr ImU32 k_warningColor   = IM_COL32(255, 215, 80, 255);
constexpr ImU32 k_errorColor     = IM_COL32(255, 105, 105, 255);
constexpr ImU32 k_statValueColor = IM_COL32(190, 190, 190, 255);
constexpr float k_separatorWidth = 13.0f; // 6px + 1px line + 6px in Widgets::ToolbarSeparator

constexpr double k_sampleIntervalSec      = 0.5;
constexpr double k_initialSampleDelaySec  = 0.15;

uint64_t FileTimeToU64(const FILETIME& ft)
{
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

std::string WideToUtf8(const wchar_t* wide)
{
    if (!wide || wide[0] == L'\0')
        return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1)
        return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), len, nullptr, nullptr);
    out.pop_back();
    return out;
}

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

struct SystemTelemetry
{
    float       cpuPercent = 0.0f;
    float       processCpuPercent = 0.0f;
    uint64_t    ramUsedBytes = 0;
    uint64_t    ramTotalBytes = 0;
    uint64_t    processRamBytes = 0;
    uint64_t    processPrivateRamBytes = 0;

    float       gpuPercent = 0.0f;
    float       processGpuPercent = 0.0f;
    bool        gpuAvailable = false;
    bool        gpuFromAdapter = false;

    uint64_t    vramUsedBytes = 0;
    uint64_t    vramTotalBytes = 0;
    uint64_t    processVramBytes = 0;
    uint64_t    processVramBudgetBytes = 0;
    bool        vramAvailable = false;
    bool        adapterVramAvailable = false;
    std::string adapterName;
};

class SystemMonitor
{
public:
    void Update(ID3D11Device* device, float frameMs, float gpuFrameMs)
    {
        if (device && !m_dxgiInitialized)
            InitDxgi(device);

        const auto now = std::chrono::steady_clock::now();
        if (!m_hasBaseline)
        {
            SampleCpu(0.0);
            SampleRam();
            SampleGpuAndVram(0.0, frameMs, gpuFrameMs);
            m_lastSampleTime = now;
            m_hasBaseline = true;
            return;
        }

        const double elapsedSec = std::chrono::duration<double>(now - m_lastSampleTime).count();
        const double interval = m_hasDelta ? k_sampleIntervalSec : k_initialSampleDelaySec;
        if (elapsedSec < interval)
            return;

        SampleCpu(elapsedSec);
        SampleRam();
        SampleGpuAndVram(elapsedSec, frameMs, gpuFrameMs);
        m_lastSampleTime = now;
        m_hasDelta = true;
    }

    const SystemTelemetry& Data() const { return m_data; }

private:
    void InitDxgi(ID3D11Device* device)
    {
        m_dxgiInitialized = true;

        Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) ||
            FAILED(dxgiDevice->GetAdapter(&adapter)))
            return;

        DXGI_ADAPTER_DESC desc = {};
        if (SUCCEEDED(adapter->GetDesc(&desc)))
        {
            m_adapterLuid = desc.AdapterLuid;
            m_data.vramTotalBytes = desc.DedicatedVideoMemory;
            m_data.adapterName = WideToUtf8(desc.Description);
        }
        adapter.As(&m_adapter3);

        if (const HMODULE gdi32 = GetModuleHandleW(L"gdi32.dll"))
        {
            m_d3dkmtQuery = reinterpret_cast<PFND3DKMT_QUERYSTATISTICS>(
                GetProcAddress(gdi32, "D3DKMTQueryStatistics"));
        }
        if (!m_d3dkmtQuery)
            return;

        D3DKMT_QUERYSTATISTICS qs = {};
        qs.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
        qs.AdapterLuid = m_adapterLuid;
        if (m_d3dkmtQuery(&qs) >= 0)
        {
            constexpr ULONG k_maxEntries = 64;
            m_nodeCount = (std::min)(qs.QueryResult.AdapterInformation.NodeCount, k_maxEntries);
            const ULONG segmentCount = (std::min)(qs.QueryResult.AdapterInformation.NbSegments, k_maxEntries);
            m_prevGlobalNodeRun.assign(m_nodeCount, 0);
            m_prevProcNodeRun.assign(m_nodeCount, 0);
            m_nodeHasBaseline.assign(m_nodeCount, 0);

            m_localSegments.clear();
            for (ULONG seg = 0; seg < segmentCount; ++seg)
            {
                D3DKMT_QUERYSTATISTICS segQs = {};
                segQs.Type = D3DKMT_QUERYSTATISTICS_SEGMENT;
                segQs.AdapterLuid = m_adapterLuid;
                segQs.QuerySegment.SegmentId = seg;
                if (m_d3dkmtQuery(&segQs) >= 0)
                {
                    const auto& info = segQs.QueryResult.SegmentInformation;
                    if (info.Aperture == 0 && !info.SegmentProperties.SystemMemory && info.CommitLimit > 0)
                        m_localSegments.push_back(seg);
                }
            }
        }
    }

    void SampleCpu(double elapsedSec)
    {
        if (m_numLogicalProcs == 0)
        {
            SYSTEM_INFO sysInfo = {};
            GetSystemInfo(&sysInfo);
            m_numLogicalProcs = (std::max)(sysInfo.dwNumberOfProcessors, 1ul);
        }

        FILETIME idleFt = {}, kernelFt = {}, userFt = {};
        if (GetSystemTimes(&idleFt, &kernelFt, &userFt))
        {
            const uint64_t idle   = FileTimeToU64(idleFt);
            const uint64_t kernel = FileTimeToU64(kernelFt);
            const uint64_t user   = FileTimeToU64(userFt);
            if (m_hasCpuBaseline)
            {
                const uint64_t idleDelta   = idle - m_prevIdle;
                const uint64_t kernelDelta = kernel - m_prevKernel;
                const uint64_t userDelta   = user - m_prevUser;
                const uint64_t totalDelta  = kernelDelta + userDelta;
                if (totalDelta > 0 && totalDelta >= idleDelta)
                {
                    const double busy = static_cast<double>(totalDelta - idleDelta);
                    m_data.cpuPercent = std::clamp(
                        static_cast<float>(100.0 * busy / static_cast<double>(totalDelta)),
                        0.0f, 100.0f);
                }
            }
            m_prevIdle = idle;
            m_prevKernel = kernel;
            m_prevUser = user;
        }

        FILETIME createFt = {}, exitFt = {}, procKernelFt = {}, procUserFt = {};
        if (GetProcessTimes(GetCurrentProcess(), &createFt, &exitFt, &procKernelFt, &procUserFt))
        {
            const uint64_t procTotal = FileTimeToU64(procKernelFt) + FileTimeToU64(procUserFt);
            if (m_hasCpuBaseline && elapsedSec > 0.0)
            {
                const uint64_t procDelta = procTotal - m_prevProcCpu;
                const double wall100ns = elapsedSec * 10000000.0 * static_cast<double>(m_numLogicalProcs);
                m_data.processCpuPercent = std::clamp(
                    static_cast<float>(100.0 * static_cast<double>(procDelta) / wall100ns),
                    0.0f, 100.0f);
            }
            m_prevProcCpu = procTotal;
        }
        m_hasCpuBaseline = true;
    }

    void SampleRam()
    {
        MEMORYSTATUSEX ms = {};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms))
        {
            m_data.ramTotalBytes = ms.ullTotalPhys;
            m_data.ramUsedBytes = ms.ullTotalPhys >= ms.ullAvailPhys
                ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
        }

        PROCESS_MEMORY_COUNTERS_EX pmc = {};
        pmc.cb = sizeof(pmc);
        if (GetProcessMemoryInfo(GetCurrentProcess(),
                                 reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        {
            m_data.processRamBytes = pmc.WorkingSetSize;
            m_data.processPrivateRamBytes = pmc.PrivateUsage;
        }
    }

    void SampleGpuAndVram(double elapsedSec, float frameMs, float gpuFrameMs)
    {
        if (m_adapter3)
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO vmi = {};
            if (SUCCEEDED(m_adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi)))
            {
                m_data.processVramBytes = vmi.CurrentUsage;
                m_data.processVramBudgetBytes = vmi.Budget;
                if (m_data.vramTotalBytes == 0)
                    m_data.vramTotalBytes = vmi.Budget;
                m_data.vramAvailable = true;
            }
        }

        m_data.adapterVramAvailable = false;
        if (m_d3dkmtQuery && !m_localSegments.empty())
        {
            uint64_t totalResident = 0;
            bool anyOk = false;
            for (ULONG seg : m_localSegments)
            {
                D3DKMT_QUERYSTATISTICS segQs = {};
                segQs.Type = D3DKMT_QUERYSTATISTICS_SEGMENT;
                segQs.AdapterLuid = m_adapterLuid;
                segQs.QuerySegment.SegmentId = seg;
                if (m_d3dkmtQuery(&segQs) >= 0)
                {
                    totalResident += segQs.QueryResult.SegmentInformation.BytesResident;
                    anyOk = true;
                }
            }
            if (anyOk && totalResident > 0)
            {
                m_data.vramUsedBytes = totalResident;
                m_data.vramAvailable = true;
                m_data.adapterVramAvailable = true;
            }
        }
        if (!m_data.adapterVramAvailable && m_data.vramAvailable)
            m_data.vramUsedBytes = m_data.processVramBytes;

        bool d3dkmtGpuOk = false;
        if (m_d3dkmtQuery && m_nodeCount > 0)
        {
            const HANDLE proc = GetCurrentProcess();
            const double wall100ns = elapsedSec * 10000000.0;
            double maxGlobalPct = 0.0;
            double maxProcPct = 0.0;
            bool anyDelta = false;

            for (ULONG node = 0; node < m_nodeCount; ++node)
            {
                D3DKMT_QUERYSTATISTICS nodeQs = {};
                nodeQs.Type = D3DKMT_QUERYSTATISTICS_NODE;
                nodeQs.AdapterLuid = m_adapterLuid;
                nodeQs.QueryNode.NodeId = node;
                if (m_d3dkmtQuery(&nodeQs) < 0)
                    continue;
                d3dkmtGpuOk = true;

                const uint64_t globalRun = static_cast<uint64_t>(
                    nodeQs.QueryResult.NodeInformation.GlobalInformation.RunningTime.QuadPart);

                uint64_t procRun = 0;
                D3DKMT_QUERYSTATISTICS procQs = {};
                procQs.Type = D3DKMT_QUERYSTATISTICS_PROCESS_NODE;
                procQs.AdapterLuid = m_adapterLuid;
                procQs.hProcess = proc;
                procQs.QueryProcessNode.NodeId = node;
                const bool procOk = m_d3dkmtQuery(&procQs) >= 0;
                if (procOk)
                {
                    procRun = static_cast<uint64_t>(
                        procQs.QueryResult.ProcessNodeInformation.RunningTime.QuadPart);
                }

                if (m_nodeHasBaseline[node] && wall100ns > 0.0)
                {
                    if (globalRun >= m_prevGlobalNodeRun[node])
                    {
                        const double pct = 100.0 * static_cast<double>(globalRun - m_prevGlobalNodeRun[node]) / wall100ns;
                        maxGlobalPct = (std::max)(maxGlobalPct, pct);
                    }
                    if (procOk && procRun >= m_prevProcNodeRun[node])
                    {
                        const double pct = 100.0 * static_cast<double>(procRun - m_prevProcNodeRun[node]) / wall100ns;
                        maxProcPct = (std::max)(maxProcPct, pct);
                    }
                    anyDelta = true;
                }
                m_prevGlobalNodeRun[node] = globalRun;
                m_prevProcNodeRun[node] = procRun;
                m_nodeHasBaseline[node] = 1;
            }

            if (anyDelta)
            {
                m_data.gpuPercent = std::clamp(static_cast<float>(maxGlobalPct), 0.0f, 100.0f);
                m_data.processGpuPercent = std::clamp(static_cast<float>(maxProcPct), 0.0f, 100.0f);
                m_data.gpuAvailable = true;
                m_data.gpuFromAdapter = true;
            }
        }

        if (!d3dkmtGpuOk && frameMs > 0.0f)
        {
            const float busyPct = std::clamp(100.0f * gpuFrameMs / frameMs, 0.0f, 100.0f);
            m_data.gpuPercent = busyPct;
            m_data.processGpuPercent = busyPct;
            m_data.gpuAvailable = true;
            m_data.gpuFromAdapter = false;
        }
    }

    SystemTelemetry m_data;
    bool            m_hasBaseline = false;
    bool            m_hasDelta = false;
    std::chrono::steady_clock::time_point m_lastSampleTime;

    DWORD           m_numLogicalProcs = 0;
    bool            m_hasCpuBaseline = false;
    uint64_t        m_prevIdle = 0;
    uint64_t        m_prevKernel = 0;
    uint64_t        m_prevUser = 0;
    uint64_t        m_prevProcCpu = 0;

    bool                                  m_dxgiInitialized = false;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> m_adapter3;
    LUID                                  m_adapterLuid = {};
    PFND3DKMT_QUERYSTATISTICS             m_d3dkmtQuery = nullptr;
    ULONG                                 m_nodeCount = 0;
    std::vector<ULONG>                    m_localSegments;
    std::vector<uint64_t>                 m_prevGlobalNodeRun;
    std::vector<uint64_t>                 m_prevProcNodeRun;
    std::vector<uint8_t>                  m_nodeHasBaseline;
};

StatusBar::StatusBar() = default;
StatusBar::~StatusBar() = default;

void StatusBar::Draw(const StatusBarInfo& info)
{
    if (!m_monitor)
        m_monitor = std::make_unique<SystemMonitor>();
    m_monitor->Update(info.device, info.frameMs, info.gpuFrameMs);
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
