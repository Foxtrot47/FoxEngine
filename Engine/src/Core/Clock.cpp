#include "Engine/Core/Clock.h"

namespace SE {

void Clock::Initialize()
{
    m_startTime = std::chrono::steady_clock::now();
    m_lastTime  = m_startTime;
}

void Clock::Tick()
{
    const auto  now = std::chrono::steady_clock::now();
    const float raw = std::chrono::duration<float>(now - m_lastTime).count();

    m_lastTime   = now;
    if (m_fixedDelta > 0.0f)
    {
        m_deltaTime  = m_fixedDelta;
        m_totalTime += m_fixedDelta;
    }
    else
    {
        m_deltaTime  = raw < k_MaxDelta ? raw : k_MaxDelta;
        m_totalTime  = std::chrono::duration<double>(now - m_startTime).count();
    }
    m_accumulator += m_deltaTime;
    ++m_frameCount;
}

bool Clock::ShouldFixedUpdate()
{
    if (m_accumulator >= m_fixedTimeStep)
    {
        m_accumulator -= m_fixedTimeStep;
        return true;
    }
    return false;
}

} // namespace SE
