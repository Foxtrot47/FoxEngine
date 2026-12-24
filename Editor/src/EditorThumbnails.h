#pragma once
#include "Engine/RHI/Rhi.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "Engine/Renderer/Texture2D.h"

namespace Editor {

// Async thumbnail loader for the content browser: a worker thread decodes and
// downscales image files to small RGBA bitmaps, Update() turns finished
// bitmaps into GPU textures on the main thread.
class ThumbnailCache
{
public:
    ThumbnailCache() = default;
    ~ThumbnailCache();
    ThumbnailCache(const ThumbnailCache&) = delete;
    ThumbnailCache& operator=(const ThumbnailCache&) = delete;

    // Returns the thumbnail's ImTextureID, or 0 while it loads or when decoding
    // failed. The first call for a path queues it on the worker thread.
    uint64_t Get(const std::string& path);
    void Update(SE::Rhi::Device& device);

private:
    struct CpuThumb
    {
        std::string path;
        std::vector<uint8_t> rgba;
        uint32_t width = 0;
        uint32_t height = 0;
        bool ok = false;
    };

    void WorkerLoop();

    struct Thumb
    {
        SE::Texture2D texture;
        uint64_t      id = 0; // 0 = failed
    };
    std::unordered_map<std::string, Thumb> m_textures;
    std::unordered_map<std::string, bool> m_requested; // true once GPU-resident or failed

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::string> m_queue;
    std::vector<CpuThumb> m_finished;
    std::thread m_worker;
    std::atomic<bool> m_stop { false };
};

} // namespace Editor
