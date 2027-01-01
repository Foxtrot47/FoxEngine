#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "Sector4.h"
#include "AI/RacingLine.h"

namespace Sector4 {

class TrackNav;
struct RacingLineJob; // RacingLinePlanner.cpp

// Racing lines of vehicle definitions on the level's track: loaded from Cache/AI or computed on worker
// threads (the car's envelope, its kerb classes, then the lines), cached for the next run.
class RacingLinePlanner
{
public:
    enum class State { None, Computing, Ready, Failed };

    RacingLinePlanner();
    ~RacingLinePlanner();
    RacingLinePlanner(const RacingLinePlanner&) = delete;
    RacingLinePlanner& operator=(const RacingLinePlanner&) = delete;

    // A new level: stops the work in flight and drops finished sets that were planned for another track,
    // so an unchanged one keeps its lines (editor play sessions). Requests without a track fail.
    void SetLevel(std::shared_ptr<const TrackNav> track, std::shared_ptr<const SurfaceTable> surfaces);

    // wait: block until the running plans are finished, for repeatable captures.
    State Request(const std::string& vehiclePath, bool wait);
    void  Poll(bool wait);
    State GetState(const std::string& vehiclePath) const;
    std::shared_ptr<const RacingLineSet> Get(const std::string& vehiclePath) const;
    std::string GetError(const std::string& vehiclePath) const;
    // Every ready set (overlay, tools).
    std::vector<std::pair<std::string, std::shared_ptr<const RacingLineSet>>> GetAll() const;

private:
    struct Entry
    {
        std::shared_ptr<RacingLineJob> job; // while computing
        std::shared_ptr<const RacingLineSet> set;
        std::string error;
    };
    void StartJobs();

    std::shared_ptr<const TrackNav> m_track;
    std::shared_ptr<const SurfaceTable> m_surfaces;
    std::unordered_map<std::string, Entry> m_entries; // by vehicle definition path
};

} // namespace Sector4
