#include "EditorSystemMonitor.h"

#include <algorithm>

namespace Editor {

namespace {

constexpr double k_sampleIntervalSec      = 0.5;
constexpr double k_initialSampleDelaySec  = 0.15;

} // namespace

void SystemMonitor::Update(uint64_t adapterLuid, float frameMs, float gpuFrameMs)
{
    const auto now = std::chrono::steady_clock::now();
    double elapsedSec = 0.0;
    if (m_hasBaseline)
    {
        elapsedSec = std::chrono::duration<double>(now - m_lastSampleTime).count();
        if (elapsedSec < (m_hasDelta ? k_sampleIntervalSec : k_initialSampleDelaySec))
            return;
        m_hasDelta = true;
    }
    m_hasBaseline = true;
    m_lastSampleTime = now;

    if (!m_probe->Sample(adapterLuid, elapsedSec, m_data) && frameMs > 0.0f)
    {
        const float busyPct = std::clamp(100.0f * gpuFrameMs / frameMs, 0.0f, 100.0f);
        m_data.gpuPercent = busyPct;
        m_data.processGpuPercent = busyPct;
        m_data.gpuAvailable = true;
        m_data.gpuFromAdapter = false;
    }
}

} // namespace Editor
