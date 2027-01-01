#pragma once
#include <vector>
#include "Sector4.h"

namespace Sector4 {

// Lap times of one car on the level's AI track, from its distance along the lap.
class LapClock
{
public:
    // `s` is the distance from the start line, `length` the lap's; dt in seconds of game time.
    void Update(float s, float length, float dt);
    // The car was put somewhere else: the lap under way does not count.
    void Teleport();

    int   Laps() const { return m_laps; }
    float Current() const { return m_running ? m_time : -1.0f; } // s, < 0: no timed lap yet
    float Last() const { return m_last; }
    float Best() const { return m_best; }
    // Seconds behind (> 0) or ahead of the best lap at this point; false without a best lap.
    bool  Delta(float& seconds) const;

private:
    static constexpr float k_station = 10.0f; // m between the times kept for the delta

    float              m_previous = -1.0f;
    float              m_s        = 0.0f;
    float              m_time     = 0.0f;
    float              m_last     = -1.0f;
    float              m_best     = -1.0f;
    int                m_laps     = 0;
    bool               m_running  = false;
    std::vector<float> m_current;   // time at each station of this lap
    std::vector<float> m_reference; // and of the best one
};

} // namespace Sector4
