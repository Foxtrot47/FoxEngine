#include "CaptureSession.h"

#include <windows.h>
#include <dxgi.h>
#include <DirectXTex.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include "Engine/Assets/ImageFile.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Scene/SceneRuntime.h"

using json = nlohmann::json;

namespace {

std::string AdapterName(ID3D11Device* device)
{
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc = {};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&desc)))
        return "unknown";
    char name[256] = {};
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr, nullptr);
    return name;
}

bool Check(HRESULT hr, const char* what, std::string& error)
{
    if (SUCCEEDED(hr))
        return true;
    char text[128];
    snprintf(text, sizeof(text), "%s failed (HRESULT 0x%08lx)", what, static_cast<unsigned long>(hr));
    error = text;
    return false;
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
            if (!scene.ambientOcclusion.empty() && scene.ambientOcclusion != "SSAO" &&
                scene.ambientOcclusion != "GTAO")
            {
                error = spec.string() + ": ambientOcclusion must be SSAO or GTAO";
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
            const std::string& technique = m_scenes[m_scene].ambientOcclusion;
            if (!technique.empty())
                scene.aoTechnique = technique == "SSAO" ? SE::SceneRuntime::AOTechnique::SSAO : SE::SceneRuntime::AOTechnique::GTAO;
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
    if (m_frame < m_settleFrames)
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
    if (WriteManifest())
        m_finished = true;
    return false;
}

bool CaptureSession::WriteShot(SE::Renderer& renderer, SE::SceneRuntime& scene)
{
    using namespace DirectX;
    const Scene& current = m_scenes[m_scene];
    const std::string name = current.name + "_" + current.shots[m_shot].name;
    std::string error;

    ScratchImage display;
    if (!Check(CaptureTexture(renderer.GetDevice(), renderer.GetContext(), renderer.GetBackBuffer(), display),
               "reading the back buffer", error))
    {
        Fail(name + ": " + error);
        return false;
    }
    const Image& image = *display.GetImage(0, 0, 0);
    if (image.width != m_width || image.height != m_height)
    {
        Fail(name + ": the window is " + std::to_string(image.width) + "x" + std::to_string(image.height) +
             "; it must stay at the capture size and not be minimized");
        return false;
    }
    for (size_t y = 0; y < image.height; ++y)
        for (size_t x = 0; x < image.width; ++x)
            image.pixels[y * image.rowPitch + x * 4 + 3] = 255;

    ScratchImage hdr;
    const bool written =
        Check(SE::SavePng((m_output / (name + ".png")).string(), image.pixels, m_width, m_height, image.rowPitch)
                  ? S_OK : E_FAIL, "writing the PNG", error) &&
        Check(CaptureTexture(renderer.GetDevice(), renderer.GetContext(), SE::D3D11(scene.GetSceneColor().GetTexture()), hdr),
              "reading the HDR image", error) &&
        Check(SaveToDDSFile(*hdr.GetImage(0, 0, 0), DDS_FLAGS_NONE,
                            (m_output / (name + ".dds")).c_str()), "writing the DDS", error);
    if (!written)
    {
        Fail(name + ": " + error);
        return false;
    }

    json gpu = json::object();
    for (const auto& [scope, ms] : scene.GetGpuTimings())
        gpu[scope] = ms;
    const SE::CameraComponent& camera = *scene.camera;
    const auto vec = [](const DirectX::XMFLOAT3& v) { return json::array({ v.x, v.y, v.z }); };
    m_images.push_back({ { "name", name }, { "scene", current.path }, { "maxFlip", current.maxFlip },
                         { "eye", vec(camera.eye) }, { "target", vec(camera.target) },
                         { "up", vec(camera.up) }, { "fov", camera.fovDeg },
                         { "preExposure", scene.GetPreExposure() },
                         { "gpuFrameMs", scene.GetGpuFrameMs() }, { "gpuMs", std::move(gpu) } });
    if (m_images.size() == 1)
        m_images[0]["adapter"] = AdapterName(renderer.GetDevice());
    SE_LOG_INFO("Capture: wrote %s", name.c_str());
    return true;
}

bool CaptureSession::WriteManifest()
{
    json root = { { "format", "FoxCaptureResult" }, { "version", 1 }, { "backend", "d3d11" },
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
