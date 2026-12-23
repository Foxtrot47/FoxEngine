#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;

namespace Editor {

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

// Operating system counters. Fields a platform cannot read keep their defaults.
class SystemProbe
{
public:
    virtual ~SystemProbe() = default;
    // elapsedSec is the time since the previous sample, 0 for the first.
    // Returns whether the platform measures GPU load.
    virtual bool Sample(ID3D11Device* device, double elapsedSec, SystemTelemetry& data) = 0;
};
std::unique_ptr<SystemProbe> CreateSystemProbe(); // EditorSystemProbeWindows.cpp, EditorSystemProbeLinux.cpp

// Samples the probe twice a second.
class SystemMonitor
{
public:
    void Update(ID3D11Device* device, float frameMs, float gpuFrameMs);
    const SystemTelemetry& Data() const { return m_data; }

private:
    std::unique_ptr<SystemProbe> m_probe = CreateSystemProbe();
    SystemTelemetry m_data;
    bool            m_hasBaseline = false;
    bool            m_hasDelta = false;
    std::chrono::steady_clock::time_point m_lastSampleTime;
};

} // namespace Editor
