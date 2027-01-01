#include "Track/RacingLinePlanner.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <functional>
#include <thread>
#include "AI/TrackNav.h"
#include "AI/VehicleEnvelope.h"
#include "Engine/Core/Logger.h"
#include "Engine/Physics/Vehicle/VehicleDesc.h"

namespace fs = std::filesystem;

namespace Sector4 {

struct RacingLineJob
{
    std::function<void()> work;
    std::thread thread; // not joinable while the job waits for its turn
    std::atomic<bool> cancel { false };
    std::atomic<bool> done { false };
    std::shared_ptr<const RacingLineSet> result;
    std::string error;
    bool envelopeCached = false;
    bool linesCached = false;

    void Start()
    {
        thread = std::thread([this] {
            work();
            done = true;
        });
    }

    ~RacingLineJob()
    {
        cancel = true;
        if (thread.joinable())
            thread.join();
    }
};

namespace {

// A name for cache files.
std::string Slug(const std::string& text, const char* fallback)
{
    std::string out;
    for (char c : text)
        out += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    return out.empty() ? fallback : out;
}

// Runs on the worker: envelope (cached per definition), then the lines
// (cached per definition and track).
void ComputeJob(RacingLineJob& job, const TrackNav& track, const SurfaceTable& surfaces,
                const std::string& vehiclePath, const std::string& trackSlug)
{
    const TrackPath& main = track.Main();
    VehicleDesc desc;
    if (!LoadVehicleDesc(vehiclePath, desc, &job.error))
        return;
    const std::string vehicleSlug = Slug(fs::path(vehiclePath).parent_path().filename().string(), "Vehicle");
    const std::string vehicleKey = VehicleDefinitionKey(vehiclePath);
    const std::string envelopePath = (fs::path("Cache/AI/Vehicles") / (vehicleSlug + ".cache")).string();
    VehicleEnvelope envelope;
    job.envelopeCached = LoadVehicleEnvelope(envelopePath, vehicleKey, envelope);
    if (!job.envelopeCached)
    {
        if (!MeasureVehicleEnvelope(desc, envelope, &job.error, &job.cancel))
            return;
        SaveVehicleEnvelope(envelopePath, envelope, vehicleKey);
    }
    if (job.cancel)
        return;

    const RacingLineOptions options;
    const std::string key = RacingLineKey(main, surfaces, vehicleKey, options);
    const std::string linesPath = (fs::path("Cache/AI") / trackSlug / (vehicleSlug + ".cache")).string();
    auto set = std::make_shared<RacingLineSet>();
    job.linesCached = LoadRacingLines(linesPath, key, main.Stations().size(), *set);
    if (!job.linesCached)
    {
        if (!ComputeRacingLines(track, surfaces, desc, envelope, options, *set, &job.error, &job.cancel))
            return;
        set->key = key;
        SaveRacingLines(linesPath, *set);
    }
    set->envelope = std::move(envelope);
    job.result = std::move(set);
}

} // namespace

RacingLinePlanner::RacingLinePlanner() = default;

RacingLinePlanner::~RacingLinePlanner()
{
    for (auto& [path, entry] : m_entries) // all at once: each job's destructor joins its thread
        if (entry.job)
            entry.job->cancel = true;
}

RacingLinePlanner::State RacingLinePlanner::Request(const std::string& vehiclePath, bool wait)
{
    Poll(wait);
    if (const auto it = m_entries.find(vehiclePath); it != m_entries.end())
        return GetState(vehiclePath);
    Entry& entry = m_entries[vehiclePath];
    if (!m_track)
    {
        entry.error = "the level has no AI track (settings.game.track)";
        return State::Failed;
    }
    auto job = std::make_shared<RacingLineJob>();
    RacingLineJob* raw = job.get();
    const std::string trackSlug = Slug(m_track->Name(), "Track");
    job->work = [raw, track = m_track, surfaces = m_surfaces, vehiclePath, trackSlug] {
        ComputeJob(*raw, *track, *surfaces, vehiclePath, trackSlug);
    };
    entry.job = std::move(job);
    StartJobs();
    return State::Computing;
}

// Each job keeps a core busy for seconds, and a grid of different cars asks for dozens.
void RacingLinePlanner::StartJobs()
{
    const unsigned limit = (std::max)(1u, std::thread::hardware_concurrency() / 2);
    unsigned running = 0;
    for (const auto& [path, entry] : m_entries)
        running += entry.job && entry.job->thread.joinable();
    for (auto& [path, entry] : m_entries)
        if (running < limit && entry.job && !entry.job->thread.joinable())
        {
            entry.job->Start();
            ++running;
        }
}

RacingLinePlanner::State RacingLinePlanner::GetState(const std::string& vehiclePath) const
{
    const auto it = m_entries.find(vehiclePath);
    if (it == m_entries.end())
        return State::None;
    if (it->second.set)
        return State::Ready;
    if (it->second.job)
        return State::Computing;
    return State::Failed;
}

std::shared_ptr<const RacingLineSet> RacingLinePlanner::Get(const std::string& vehiclePath) const
{
    const auto it = m_entries.find(vehiclePath);
    return it == m_entries.end() ? nullptr : it->second.set;
}

std::string RacingLinePlanner::GetError(const std::string& vehiclePath) const
{
    const auto it = m_entries.find(vehiclePath);
    return it == m_entries.end() ? std::string() : it->second.error;
}

std::vector<std::pair<std::string, std::shared_ptr<const RacingLineSet>>> RacingLinePlanner::GetAll() const
{
    std::vector<std::pair<std::string, std::shared_ptr<const RacingLineSet>>> out;
    for (const auto& [path, entry] : m_entries)
        if (entry.set)
            out.push_back({ path, entry.set });
    return out;
}

void RacingLinePlanner::Poll(bool wait)
{
    for (auto& [path, entry] : m_entries)
    {
        if (!entry.job || (!entry.job->done && !wait))
            continue;
        RacingLineJob& job = *entry.job;
        if (!job.thread.joinable())
            job.Start();
        job.thread.join();
        if (job.result)
        {
            entry.set = job.result;
            const RacingLine* optimal = entry.set->Optimal();
            SE_LOG_INFO("Racing lines for '%s' on '%s'%s: optimal lap %.2f s (%s envelope%s)", path.c_str(),
                        m_track ? m_track->Name().c_str() : "?", job.linesCached ? " from Cache/AI" : "",
                        optimal ? optimal->lapTime : 0.0f, job.envelopeCached ? "cached" : "measured",
                        job.linesCached ? "" : (", solved in " + std::to_string(entry.set->computeSeconds) + " s").c_str());
            for (const KerbClass& k : entry.set->kerbs)
                SE_LOG_INFO("  kerb %s %.2f m high (%d station sides): %s (load x%.2f, shake %.0f N, airborne %.2f s)",
                            SurfaceName(k.surface).c_str(), k.height, k.stations, KerbUseName(k.response.use),
                            k.response.maxLoadRatio, k.response.loadShake, k.response.airborne);
        }
        else
        {
            entry.error = job.error.empty() ? "racing line computation failed" : job.error;
            SE_LOG_WARN("Racing lines for '%s' failed: %s", path.c_str(), entry.error.c_str());
        }
        entry.job.reset();
    }
    StartJobs();
}

void RacingLinePlanner::SetLevel(std::shared_ptr<const TrackNav> track, std::shared_ptr<const SurfaceTable> surfaces)
{
    m_track = std::move(track);
    m_surfaces = std::move(surfaces);
    for (auto& [path, entry] : m_entries)
        if (entry.job)
            entry.job->cancel = true;
    for (auto it = m_entries.begin(); it != m_entries.end();)
    {
        const bool keep = m_track && it->second.set &&
            it->second.set->key == RacingLineKey(m_track->Main(), *m_surfaces, VehicleDefinitionKey(it->first), RacingLineOptions {});
        it = keep ? std::next(it) : m_entries.erase(it); // joins the worker
    }
}

} // namespace Sector4
