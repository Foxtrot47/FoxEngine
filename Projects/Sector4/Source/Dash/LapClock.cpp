#include "Dash/LapClock.h"
#include <algorithm>

namespace Sector4 {

void LapClock::Update(float s, float length, float dt)
{
    const float previous = m_previous;
    m_previous = s;
    m_s = s;
    if (m_running)
        m_time += dt;
    if (previous < 0.0f || length <= 0.0f)
        return;
    if (previous > 0.75f * length && s < 0.25f * length)
    {
        if (m_running)
        {
            ++m_laps;
            m_last = m_time;
            if (m_best < 0.0f || m_time < m_best)
            {
                m_best = m_time;
                m_reference = m_current;
            }
        }
        m_running = true;
        m_time = 0.0f;
        m_current.clear();
    }
    else if (previous < 0.25f * length && s > 0.75f * length)
    {
        m_running = false; // back over the line: this lap does not count
        m_current.clear();
    }
    if (m_running)
        while (static_cast<float>(m_current.size()) * k_station <= s)
            m_current.push_back(m_time);
}

void LapClock::Teleport()
{
    m_previous = -1.0f;
    m_running = false;
    m_current.clear();
}

bool LapClock::Delta(float& seconds) const
{
    const float at = m_s / k_station;
    const size_t i = static_cast<size_t>((std::max)(at, 0.0f));
    if (!m_running || i + 1 >= m_reference.size())
        return false;
    const float fraction = at - static_cast<float>(i);
    seconds = m_time - (m_reference[i] + (m_reference[i + 1] - m_reference[i]) * fraction);
    return true;
}

} // namespace Sector4
