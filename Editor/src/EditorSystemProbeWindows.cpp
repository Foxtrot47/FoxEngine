#ifdef _WIN32
#include "EditorSystemMonitor.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winternl.h>
#include <psapi.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <d3dkmthk.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace Editor {

namespace {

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

class WindowsProbe final : public SystemProbe
{
public:
    bool Sample(uint64_t adapterLuid, double elapsedSec, SystemTelemetry& data) override
    {
        if (adapterLuid && !m_dxgiInitialized)
            InitDxgi(adapterLuid, data);
        SampleCpu(elapsedSec, data);
        SampleRam(data);
        return SampleGpuAndVram(elapsedSec, data);
    }

private:
    void InitDxgi(uint64_t adapterLuid, SystemTelemetry& data)
    {
        m_dxgiInitialized = true;

        LUID luid = {};
        std::memcpy(&luid, &adapterLuid, sizeof(luid));
        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
            FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))))
            return;

        DXGI_ADAPTER_DESC desc = {};
        if (SUCCEEDED(adapter->GetDesc(&desc)))
        {
            m_adapterLuid = desc.AdapterLuid;
            data.vramTotalBytes = desc.DedicatedVideoMemory;
            data.adapterName = WideToUtf8(desc.Description);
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

    void SampleCpu(double elapsedSec, SystemTelemetry& data)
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
                    data.cpuPercent = std::clamp(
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
                data.processCpuPercent = std::clamp(
                    static_cast<float>(100.0 * static_cast<double>(procDelta) / wall100ns),
                    0.0f, 100.0f);
            }
            m_prevProcCpu = procTotal;
        }
        m_hasCpuBaseline = true;
    }

    static void SampleRam(SystemTelemetry& data)
    {
        MEMORYSTATUSEX ms = {};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms))
        {
            data.ramTotalBytes = ms.ullTotalPhys;
            data.ramUsedBytes = ms.ullTotalPhys >= ms.ullAvailPhys
                ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
        }

        PROCESS_MEMORY_COUNTERS_EX pmc = {};
        pmc.cb = sizeof(pmc);
        if (GetProcessMemoryInfo(GetCurrentProcess(),
                                 reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        {
            data.processRamBytes = pmc.WorkingSetSize;
            data.processPrivateRamBytes = pmc.PrivateUsage;
        }
    }

    bool SampleGpuAndVram(double elapsedSec, SystemTelemetry& data)
    {
        if (m_adapter3)
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO vmi = {};
            if (SUCCEEDED(m_adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi)))
            {
                data.processVramBytes = vmi.CurrentUsage;
                data.processVramBudgetBytes = vmi.Budget;
                if (data.vramTotalBytes == 0)
                    data.vramTotalBytes = vmi.Budget;
                data.vramAvailable = true;
            }
        }

        data.adapterVramAvailable = false;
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
                data.vramUsedBytes = totalResident;
                data.vramAvailable = true;
                data.adapterVramAvailable = true;
            }
        }
        if (!data.adapterVramAvailable && data.vramAvailable)
            data.vramUsedBytes = data.processVramBytes;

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
                data.gpuPercent = std::clamp(static_cast<float>(maxGlobalPct), 0.0f, 100.0f);
                data.processGpuPercent = std::clamp(static_cast<float>(maxProcPct), 0.0f, 100.0f);
                data.gpuAvailable = true;
                data.gpuFromAdapter = true;
            }
        }
        return d3dkmtGpuOk;
    }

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

} // namespace

std::unique_ptr<SystemProbe> CreateSystemProbe() { return std::make_unique<WindowsProbe>(); }

} // namespace Editor
#endif
