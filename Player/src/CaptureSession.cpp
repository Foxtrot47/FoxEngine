#include "CaptureSession.h"

#include <DirectXTex.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include "Engine/Assets/ImageFile.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Scene/SceneRuntime.h"

using json = nlohmann::json;

namespace {

// Row by row access to a texture read back from the GPU.
struct Pixels
{
    SE::Rhi::ReadbackPtr readback;
    const uint8_t*       data = nullptr;
};

Pixels Read(SE::Rhi::Device& device, SE::Rhi::Texture& texture, SE::Rhi::State state)
{
    Pixels pixels = { SE::Rhi::ReadNow(device, texture, state) };
    if (pixels.readback)
        pixels.data = static_cast<const uint8_t*>(pixels.readback->Data(true));
    return pixels;
}

} // namespace

bool CaptureSession::Load(const std::filesystem::path& spec, const std::filesystem::path& outputDirectory,
                          std::string& error)
{
    std::ifstream file(spec);
    if (!file)
    {
        error = "cannot read " + spec.string();
        return false;
    }
    try
    {
        const json root = json::parse(file, nullptr, true, /*ignore_comments=*/true);
        if (root.value("format", "") != "FoxCapture" || root.value("version", 0) != 1)
        {
            error = spec.string() + ": expected format FoxCapture, version 1";
            return false;
        }
        m_width = root.value("width", m_width);
        m_height = root.value("height", m_height);
        m_rayTracing = root.value("rayTracing", m_rayTracing);
        m_settleFrames = root.value("settleFrames", m_settleFrames);
        const int simulateFrames = root.value("simulateFrames", 60);
        const float maxFlip = root.value("maxFlip", 0.0f);
        std::set<std::string> names;
        for (const json& entry : root.at("scenes"))
        {
            Scene scene;
            scene.path = entry.at("scene").get<std::string>();
            if (scene.path.find('/') == std::string::npos)
                scene.path = "Assets/Scenes/" + scene.path;
            scene.name = entry.value("name", std::filesystem::path(scene.path).stem().string());
            scene.lua = entry.value("lua", "");
            scene.ambientOcclusion = entry.value("ambientOcclusion", "");
            scene.reflections = entry.value("reflections", "");
            if (!scene.reflections.empty() && scene.reflections != "rays" && scene.reflections != "reference")
            {
                error = spec.string() + ": reflections must be rays or reference";
                return false;
            }
            if (entry.contains("globalIllumination"))
                scene.globalIllumination = entry["globalIllumination"].get<bool>();
            const std::string rays = entry.value("rays", "");
            using RayView = SE::SceneRuntime::RayView;
            if (!rays.empty() && rays != "scene" && rays != "reference")
            {
                error = spec.string() + ": rays must be scene or reference";
                return false;
            }
            scene.rays = rays.empty() ? RayView::Off : rays == "scene" ? RayView::Scene : RayView::Reference;
            scene.bounces = entry.value("bounces", 8u);
            scene.settleFrames = entry.value("settleFrames", m_settleFrames);
            if (!scene.ambientOcclusion.empty() && scene.ambientOcclusion != "SSAO" && scene.ambientOcclusion != "GTAO" &&
                scene.ambientOcclusion != "RTAO" && scene.ambientOcclusion != "reference")
            {
                error = spec.string() + ": ambientOcclusion must be SSAO, GTAO, RTAO or reference";
                return false;
            }
            scene.simulateFrames = entry.value("simulateFrames", simulateFrames);
            scene.freeze = entry.value("freeze", true);
            scene.maxFlip = entry.value("maxFlip", maxFlip);
            for (const json& value : entry.at("shots"))
            {
                Shot shot;
                shot.name = value.at("name").get<std::string>();
                if (value.contains("eye"))
                {
                    const auto eye = value["eye"].get<std::array<float, 3>>();
                    shot.eye = DirectX::XMFLOAT3(eye[0], eye[1], eye[2]);
                }
                shot.yaw = value.value("yaw", 0.0f);
                shot.pitch = value.value("pitch", 0.0f);
                if (value.contains("fov"))
                    shot.fov = value["fov"].get<float>();
                const std::string id = scene.name + "_" + shot.name;
                if (!names.insert(id).second)
                {
                    error = spec.string() + ": duplicate shot " + id;
                    return false;
                }
                scene.shots.push_back(std::move(shot));
            }
            if (scene.shots.empty() || scene.simulateFrames < 2)
            {
                error = spec.string() + ": " + scene.path + " needs a shot and simulateFrames >= 2";
                return false;
            }
            m_scenes.push_back(std::move(scene));
        }
    }
    catch (const json::exception& e)
    {
        error = spec.string() + ": " + e.what();
        return false;
    }
    if (m_scenes.empty() || m_settleFrames < 1 || m_width == 0 || m_height == 0)
    {
        error = spec.string() + ": needs a scene, settleFrames >= 1 and a size";
        return false;
    }

    m_output = outputDirectory;
    std::error_code ec;
    std::filesystem::create_directories(m_output, ec);
    // A manifest marks a complete capture; an aborted run must not leave an old one.
    std::filesystem::remove(m_output / "capture.json", ec);
    if (!std::filesystem::is_directory(m_output, ec))
    {
        error = "cannot create " + m_output.string();
        return false;
    }
    return true;
}

void CaptureSession::Fail(const std::string& message)
{
    m_error = message;
    m_finished = true;
    SE_LOG_ERROR("Capture: %s", message.c_str());
}

void CaptureSession::OnSceneReady()
{
    m_phase = Phase::Simulate;
    m_shot = 0;
    m_frame = 0;
}

std::string CaptureSession::DueSetupScript() const
{
    return m_phase == Phase::Simulate && m_frame == 1 ? m_scenes[m_scene].lua : std::string();
}

void CaptureSession::BeforeRender(SE::SceneRuntime& scene)
{
    using namespace DirectX;
    // A new scene renders one frame before it reports ready; its camera is not ours yet.
    if (m_phase == Phase::Loading)
        return;
    SE::CameraComponent& camera = *scene.camera;
    if (m_phase == Phase::Simulate)
    {
        if (m_frame == 0)
        {
            scene.RestartFrameSequence();
            scene.rayView = m_scenes[m_scene].rays;
            scene.pathTracer.bounces = m_scenes[m_scene].bounces;
            if (scene.rayView != SE::SceneRuntime::RayView::Off && !scene.RayTracingSupported())
                Fail(m_scenes[m_scene].name + " shows rays, which this GPU cannot trace");
            const std::string& technique = m_scenes[m_scene].ambientOcclusion;
            const bool reference = technique == "reference";
            if (technique == "SSAO" || technique == "GTAO")
                scene.aoTechnique = technique == "SSAO" ? SE::SceneRuntime::AOTechnique::SSAO : SE::SceneRuntime::AOTechnique::GTAO;
            if (!technique.empty())
                scene.rayTracing.ambientOcclusion = reference || technique == "RTAO";
            scene.rtao.denoise = !reference;
            if (reference)
                scene.rtao.samples = 256;
            const std::string& reflections = m_scenes[m_scene].reflections;
            if (!reflections.empty())
                scene.rayTracing.reflections = true;
            if (m_scenes[m_scene].globalIllumination)
                scene.rayTracing.globalIllumination = *m_scenes[m_scene].globalIllumination;
            if (reference || technique == "RTAO" || !reflections.empty() || m_scenes[m_scene].globalIllumination.value_or(false))
                scene.rayTracing.enabled = true;
            if (m_scenes[m_scene].globalIllumination.value_or(false) && !scene.globalIllumination.IsSupported())
                Fail(m_scenes[m_scene].name + " needs ray-traced global illumination, which this GPU lacks");
            scene.rayReflections.denoise = reflections != "reference";
            scene.rayReflections.samples = reflections == "reference" ? 128 : 1;
            if (!reflections.empty() && !scene.rayReflections.IsSupported())
                Fail(m_scenes[m_scene].name + " needs ray-traced reflections, which this build or GPU lacks");
            if ((reference || technique == "RTAO") && !scene.rtao.IsSupported())
                Fail(m_scenes[m_scene].name + " needs ray-traced ambient occlusion, which this build or GPU lacks");
        }
        m_sceneCamera = { camera.eye, camera.target, camera.up, camera.fovDeg };
        return;
    }

    // Scripts still run (with dt 0) and may write the camera, so place it every frame.
    const Shot& shot = m_scenes[m_scene].shots[m_shot];
    if (m_scenes[m_scene].freeze)
    {
        camera.eye = m_sceneCamera.eye;
        camera.target = m_sceneCamera.target;
        camera.up = m_sceneCamera.up;
        camera.fovDeg = m_sceneCamera.fovDeg;
    }
    if (shot.fov)
        camera.fovDeg = *shot.fov;
    if (shot.eye)
    {
        const float yaw = XMConvertToRadians(shot.yaw);
        const float pitch = XMConvertToRadians(shot.pitch);
        camera.eye = *shot.eye;
        camera.target = { shot.eye->x + std::sin(yaw) * std::cos(pitch), shot.eye->y + std::sin(pitch),
                          shot.eye->z + std::cos(yaw) * std::cos(pitch) };
        camera.up = { 0.0f, 1.0f, 0.0f };
    }
    if (m_frame == 0)
        scene.RestartFrameSequence();
}

bool CaptureSession::AfterFrame(SE::Renderer& renderer, SE::SceneRuntime& scene)
{
    if (m_finished)
        return false;
    if (m_phase == Phase::Loading)
        return true;

    ++m_frame;
    if (m_phase == Phase::Simulate)
    {
        if (m_frame >= m_scenes[m_scene].simulateFrames)
        {
            m_phase = Phase::Settle;
            m_frame = 0;
        }
        return true;
    }
    if (m_frame < m_scenes[m_scene].settleFrames)
        return true;

    if (!WriteShot(renderer, scene))
        return false;
    m_frame = 0;
    if (++m_shot < m_scenes[m_scene].shots.size())
        return true;
    if (++m_scene < m_scenes.size())
    {
        m_phase = Phase::Loading;
        scene.RequestSceneLoad(m_scenes[m_scene].path);
        return true;
    }
    // Debug builds run the validation layer; images can look right in spite of what it found.
    renderer.GetRhi().WaitIdle();
    if (renderer.GetRhi().ValidationMessages() > 0)
        Fail("the validation layer reported errors, see the log");
    else if (WriteManifest())
        m_finished = true;
    return false;
}

bool CaptureSession::WriteShot(SE::Renderer& renderer, SE::SceneRuntime& scene)
{
    using namespace DirectX;
    const Scene& current = m_scenes[m_scene];
    const std::string name = current.name + "_" + current.shots[m_shot].name;
    SE::Rhi::Device& device = renderer.GetRhi();
    SE::Rhi::Texture& backBuffer = *device.BackBuffer();
    if (backBuffer.Desc().width != m_width || backBuffer.Desc().height != m_height)
    {
        Fail(name + ": the window is " + std::to_string(backBuffer.Desc().width) + "x" +
             std::to_string(backBuffer.Desc().height) + "; it must stay at the capture size and not be minimized");
        return false;
    }
    SE::RenderTarget& sceneColor = scene.GetSceneColor();
    sceneColor.To(device.Commands(), SE::Rhi::State::ShaderRead);
    const Pixels display = Read(device, backBuffer, SE::Rhi::State::RenderTarget);
    const Pixels hdr = Read(device, *sceneColor.GetTexture(), SE::Rhi::State::ShaderRead);
    if (!display.data || !hdr.data)
    {
        Fail(name + ": reading the images back failed");
        return false;
    }

    std::vector<uint8_t> rgba(size_t(m_width) * m_height * 4);
    for (size_t y = 0; y < m_height; ++y)
        SE::Rhi::CopyOpaqueRgba(rgba.data() + y * m_width * 4, display.data + y * display.readback->RowPitch(), m_width,
                                backBuffer.Desc().format);
    if (!SE::SavePng((m_output / (name + ".png")).string(), rgba.data(), m_width, m_height, size_t(m_width) * 4))
    {
        Fail(name + ": writing the PNG failed");
        return false;
    }

    Image image = {};
    image.width      = sceneColor.GetWidth();
    image.height     = sceneColor.GetHeight();
    image.format     = DXGI_FORMAT_R16G16B16A16_FLOAT;
    image.rowPitch   = hdr.readback->RowPitch();
    image.slicePitch = image.rowPitch * image.height;
    image.pixels     = const_cast<uint8_t*>(hdr.data);
    if (FAILED(SaveToDDSFile(image, DDS_FLAGS_NONE, (m_output / (name + ".dds")).wstring().c_str())))
    {
        Fail(name + ": writing the DDS failed");
        return false;
    }

    json gpu = json::object();
    for (const auto& [scope, ms] : scene.GetGpuTimings())
        gpu[scope] = ms;
    constexpr double k_megabyte = 1024.0 * 1024.0;
    const SE::Rhi::MemoryStats stats = device.Memory();
    json memory = { { "used", stats.used / k_megabyte }, { "foreign", stats.foreign / k_megabyte },
                    { "unused", stats.unused / k_megabyte }, { "system", stats.system / k_megabyte } };
    for (size_t i = 0; i < SE::Rhi::k_memoryKinds; ++i)
        memory[SE::Rhi::ToString(static_cast<SE::Rhi::MemoryKind>(i))] = stats.kinds[i] / k_megabyte;
    json resources = json::array();
    for (const SE::Rhi::MemoryUse& use : device.MemoryUses())
        if (use.bytes > k_megabyte)
            resources.push_back({ { "kind", SE::Rhi::ToString(use.kind) }, { "name", use.name },
                                  { "mb", use.bytes / k_megabyte }, { "count", use.count } });
    memory["resources"] = std::move(resources);
    const SE::CameraComponent& camera = *scene.camera;
    const auto vec = [](const DirectX::XMFLOAT3& v) { return json::array({ v.x, v.y, v.z }); };
    m_images.push_back({ { "name", name }, { "scene", current.path }, { "maxFlip", current.maxFlip },
                         { "eye", vec(camera.eye) }, { "target", vec(camera.target) },
                         { "up", vec(camera.up) }, { "fov", camera.fovDeg },
                         { "preExposure", scene.GetPreExposure() },
                         { "gpuFrameMs", scene.GetGpuFrameMs() }, { "gpuMs", std::move(gpu) },
                         { "memoryMb", std::move(memory) } });
    if (m_images.size() == 1)
        m_images[0]["adapter"] = device.AdapterName();
    SE_LOG_INFO("Capture: wrote %s", name.c_str());
    return true;
}

bool CaptureSession::WriteManifest()
{
    json root = { { "format", "FoxCaptureResult" }, { "version", 1 },
                  { "adapter", m_images[0]["adapter"] }, { "width", m_width }, { "height", m_height },
                  { "settleFrames", m_settleFrames } };
    m_images[0].erase("adapter");
    root["images"] = m_images;
    std::ofstream file(m_output / "capture.json", std::ios::binary);
    file << root.dump(2) << '\n';
    if (!file.flush())
    {
        Fail("cannot write " + (m_output / "capture.json").string());
        return false;
    }
    return true;
}
