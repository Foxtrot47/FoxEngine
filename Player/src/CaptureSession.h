#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <DirectXMath.h>
#include <nlohmann/json.hpp>
#include <Engine/Scene/SceneRuntime.h>

namespace SE { class Renderer; }

// `FoxPlayer --capture <spec.json>`: renders a fixed list of views with everything that
// normally varies between runs pinned down, so two runs of one build give identical
// images and two renderers can be compared. For each scene: load, simulate
// `simulateFrames` fixed steps, freeze time, then per shot restart the temporal state,
// render `settleFrames` frames and write
//   <scene>_<shot>.png  the display image
//   <scene>_<shot>.dds  the HDR image before tone mapping (pre-exposed, RGBA16F)
// plus capture.json with the settings, pre-exposure, GPU timings and graphics memory in MB.
//
// Spec: { "format": "FoxCapture", "version": 1, "width", "height", "simulateFrames",
//   "settleFrames", "maxFlip", "rayTracing": bool, "scenes": [ { "scene": "file.json", "name", "lua",
//   "ambientOcclusion": "SSAO"|"GTAO"|"RTAO"|"reference", "reflections": "rays"|"reference",
//   "globalIllumination": bool, "rays": "scene"|"reference",
//   "bounces", "maxFlip", "simulateFrames", "settleFrames",
//   "freeze", "shots": [ { "name", "eye": [x, y, z], "yaw", "pitch", "fov" } ] } ] }
// `"rayTracing": false` renders as on a GPU without it. Only the spec turns ray-traced effects on, not the project.
// `name` (default: the scene file's) prefixes the images, so a scene can appear more than
// once. The ambient occlusion "reference" is RTAO with many rays and no denoiser. `rays` shows a SceneRuntime::RayView; the reference
// adds PathTracer::k_samplesPerFrame samples in each of the scene's settleFrames. `lua` runs one frame into the simulation, once actors have started. A shot without
// `eye` keeps the camera the scene ended up with. `"freeze": false` keeps the simulation
// running through the shot, for motion blur; a shot without `eye` then follows the scene's
// camera. maxFlip is the mean FLIP error
// `FoxProject compare` accepts for the scene.
class CaptureSession
{
public:
    static constexpr float k_fixedDelta = 1.0f / 60.0f;

    bool Load(const std::filesystem::path& spec, const std::filesystem::path& outputDirectory,
              std::string& error);

    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }
    bool RayTracing() const { return m_rayTracing; }
    const std::string& FirstScene() const { return m_scenes.front().path; }

    // The requested scene is active: start its simulation.
    void OnSceneReady();
    // The scene's `lua`, in the one frame it is due; otherwise empty.
    std::string DueSetupScript() const;
    // Time step of this frame's script, physics and particle update.
    float SimulationDelta() const
    {
        const bool running = m_phase == Phase::Simulate || (m_phase == Phase::Settle && !m_scenes[m_scene].freeze);
        return running ? k_fixedDelta : 0.0f;
    }
    // Between the scene update and Render.
    void BeforeRender(SE::SceneRuntime& scene);
    // After the frame was drawn, before Present: writes images and advances. Returns
    // false when the session ended (see Succeeded).
    bool AfterFrame(SE::Renderer& renderer, SE::SceneRuntime& scene);
    void Fail(const std::string& message);

    bool Succeeded() const { return m_finished && m_error.empty(); }

private:
    enum class Phase { Loading, Simulate, Settle };

    struct Shot
    {
        std::string name;
        std::optional<DirectX::XMFLOAT3> eye;
        float yaw = 0.0f;
        float pitch = 0.0f;
        std::optional<float> fov;
    };
    struct Scene
    {
        std::string path;
        std::string name;
        std::string lua;
        std::string ambientOcclusion; // empty = the project's
        std::string reflections;
        std::optional<bool> globalIllumination;
        SE::SceneRuntime::RayView rays = SE::SceneRuntime::RayView::Off;
        uint32_t    bounces = 8;      // of the reference
        int         settleFrames = 0;
        int simulateFrames = 0;
        bool freeze = true;
        float maxFlip = 0.0f;
        std::vector<Shot> shots;
    };
    struct Camera
    {
        DirectX::XMFLOAT3 eye, target, up;
        float fovDeg = 60.0f;
    };

    bool WriteShot(SE::Renderer& renderer, SE::SceneRuntime& scene);
    bool WriteManifest();

    std::filesystem::path m_output;
    uint32_t m_width = 1280;
    uint32_t m_height = 720;
    bool m_rayTracing = true;
    int m_settleFrames = 64;
    std::vector<Scene> m_scenes;

    Phase m_phase = Phase::Loading;
    size_t m_scene = 0;
    size_t m_shot = 0;
    int m_frame = 0;
    Camera m_sceneCamera; // where the simulation left it
    nlohmann::json m_images = nlohmann::json::array();
    bool m_finished = false;
    std::string m_error;
};
