#ifdef __linux__
#include "EditorSystemMonitor.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace Editor {

namespace {

// CPU and memory from /proc.
class LinuxProbe final : public SystemProbe
{
public:
    bool Sample(ID3D11Device*, double elapsedSec, SystemTelemetry& data) override
    {
        SampleCpu(elapsedSec, data);
        SampleRam(data);
        return false;
    }

private:
    void SampleCpu(double elapsedSec, SystemTelemetry& data)
    {
        // Ticks: user nice system idle iowait irq softirq steal (guest time is already in user).
        std::ifstream stat("/proc/stat");
        std::string name;
        uint64_t field[8] = {};
        stat >> name;
        for (uint64_t& value : field)
            stat >> value;
        if (stat)
        {
            uint64_t total = 0;
            for (const uint64_t value : field)
                total += value;
            const uint64_t idle = field[3] + field[4];
            if (m_total != 0 && total > m_total)
                data.cpuPercent = Percent(1.0 - static_cast<double>(idle - (std::min)(idle, m_idle)) /
                                                    static_cast<double>(total - m_total));
            m_total = total;
            m_idle = idle;
        }

        // The process name (field 2) may contain spaces; fields are counted from its closing bracket.
        std::ifstream self("/proc/self/stat");
        std::string line;
        std::getline(self, line);
        const size_t end = line.rfind(')');
        if (end == std::string::npos)
            return;
        std::istringstream fields(line.substr(end + 1));
        std::string skipped;
        for (int i = 3; i < 14; ++i)
            fields >> skipped;
        uint64_t user = 0, system = 0;
        if (!(fields >> user >> system))
            return;
        const uint64_t process = user + system;
        const double capacity = elapsedSec * static_cast<double>(sysconf(_SC_CLK_TCK)) *
                                static_cast<double>(sysconf(_SC_NPROCESSORS_ONLN));
        if (capacity > 0.0 && m_hasProcess && process >= m_process)
            data.processCpuPercent = Percent(static_cast<double>(process - m_process) / capacity);
        m_process = process;
        m_hasProcess = true;
    }

    static void SampleRam(SystemTelemetry& data)
    {
        std::ifstream info("/proc/meminfo");
        std::string key, unit;
        uint64_t kib = 0, total = 0, available = 0;
        while (info >> key >> kib && std::getline(info, unit))
        {
            if (key == "MemTotal:")
                total = kib * 1024;
            else if (key == "MemAvailable:")
                available = kib * 1024;
        }
        if (total != 0 && available != 0)
        {
            data.ramTotalBytes = total;
            data.ramUsedBytes = total - (std::min)(available, total);
        }

        // Pages: size, resident, shared.
        std::ifstream statm("/proc/self/statm");
        uint64_t size = 0, resident = 0, shared = 0;
        if (statm >> size >> resident >> shared)
        {
            const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
            data.processRamBytes = resident * page;
            data.processPrivateRamBytes = (resident - (std::min)(shared, resident)) * page;
        }
    }

    static float Percent(double ratio) { return static_cast<float>(std::clamp(ratio, 0.0, 1.0) * 100.0); }

    uint64_t m_total = 0;
    uint64_t m_idle = 0;
    uint64_t m_process = 0;
    bool     m_hasProcess = false;
};

} // namespace

std::unique_ptr<SystemProbe> CreateSystemProbe() { return std::make_unique<LinuxProbe>(); }

} // namespace Editor
#endif
