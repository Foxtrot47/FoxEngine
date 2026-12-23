#include "EditorSystemMonitor.h"
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace Editor;

namespace {
void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}
} // namespace

int main()
{
    using Clock = std::chrono::steady_clock;
    SystemMonitor monitor;
    monitor.Update(nullptr, 10.0f, 5.0f);
    const SystemTelemetry& data = monitor.Data();
    Require(data.ramTotalBytes > (uint64_t(1) << 28) && data.ramUsedBytes > 0 && data.ramUsedBytes < data.ramTotalBytes,
            "system memory is read");
    Require(data.processRamBytes > 0 && data.processRamBytes < data.ramTotalBytes, "process memory is read");
    Require(data.gpuAvailable && data.gpuPercent == 50.0f && !data.gpuFromAdapter,
            "without a device GPU load comes from the frame times");
    Require(data.processCpuPercent == 0.0f, "the first sample has no CPU load to compare with");

    // One busy thread.
    volatile uint64_t spin = 0;
    for (const auto start = Clock::now(); Clock::now() - start < std::chrono::milliseconds(600);)
        spin = spin + 1;
    monitor.Update(nullptr, 0.0f, 0.0f);
    const float oneThread = 100.0f / static_cast<float>(std::thread::hardware_concurrency());
    Require(data.processCpuPercent > oneThread * 0.4f && data.processCpuPercent < oneThread * 1.6f,
            "a busy thread shows as one processor of load");
    Require(data.cpuPercent > 0.0f && data.cpuPercent <= 100.0f, "system CPU load is read");
    Require(data.gpuPercent == 50.0f, "a tick without frame times keeps the last GPU load");
    std::puts("EditorSystemMonitorTests passed");
    return 0;
}
