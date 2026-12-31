#include "EditorProjectSettings.h"
#include "EditorIcons.h"
#include "EditorPropertyGrid.h"

#include "Engine/Core/Logger.h"
#include "Engine/Core/Project.h"
#include "Engine/Scene/SceneRuntime.h"
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <vector>

namespace Editor {

namespace PG = PropertyGrid;

namespace {

using Graphics = SE::GraphicsSettings;

constexpr const char* k_projectFile = "project.json"; // the editor's cwd is the project root

// What the reset arrows restore: the engine defaults.
const Graphics& Defaults()
{
    static const Graphics d;
    return d;
}

bool SameSettings(const Graphics& a, const Graphics& b)
{
    return SE::GraphicsSettingsToJson(a) == SE::GraphicsSettingsToJson(b);
}

bool DrawShadowsCategory(Graphics::Shadows& shadows)
{
    const auto& d = Defaults().shadows;
    bool changed = false;
    if (PG::BeginCategory("Shadows", { ICON_MD_TONALITY, "Cascaded Contact Shadow" }))
    {
        changed |= PG::Float("Shadow Distance", shadows.distance, d.distance, 1.0f, 0.0f, 20000.0f,
                             "%.0f m", 0, "Range of the sun's cascaded shadows; 0 = camera far plane.");
        changed |= PG::Bool("Contact Shadows", shadows.contactShadows, d.contactShadows);
    }
    PG::EndCategory();
    return changed;
}

// The exposure compensation curve (EV100 -> EV): the engine default until customized.
bool DrawExposureCurve(std::vector<SE::ToneMap::CurvePoint>& curve)
{
    using Point = SE::ToneMap::CurvePoint;
    if (curve.empty())
    {
        if (!PG::Button("Compensation Curve", "Customize",
                        "Copy the engine default curve here to edit its points."))
            return false;
        curve = SE::ToneMap::DefaultExposureCurve();
        return true;
    }
    static bool s_resort = false;
    bool changed = false;
    const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    const float removeWidth = ImGui::GetFrameHeight();
    int removeIndex = -1;
    for (int i = 0; i < static_cast<int>(curve.size()); ++i)
    {
        char label[32];
        snprintf(label, sizeof(label), "Curve Point %d", i + 1);
        if (!PG::BeginRow(label, "Adapted EV100, then the exposure compensation (EV) applied there."))
            continue;
        Point& point = curve[i];
        float v[2] = { point[0], point[1] };
        if (PG::VectorInput("##point", v, 2, 0.05f, -20.0f, 30.0f, "%.2f",
                            PG::ValueWidth() - removeWidth - gap))
        {
            point = { v[0], v[1] };
            s_resort = true;
            changed = true;
        }
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button(ICON_MD_CLOSE "##remove", { removeWidth, 0.0f }) && curve.size() > 1)
            removeIndex = i;
        PG::EndRow();
    }
    if (removeIndex >= 0)
    {
        curve.erase(curve.begin() + removeIndex);
        changed = true;
    }
    // Ascending EV100 with a minimum gap, once no field is being dragged.
    if (s_resort && !ImGui::IsAnyItemActive())
    {
        std::sort(curve.begin(), curve.end(),
                  [](const Point& a, const Point& b) { return a[0] < b[0]; });
        for (size_t i = 1; i < curve.size(); ++i)
            curve[i][0] = (std::max)(curve[i][0], curve[i - 1][0] + 0.05f);
        s_resort = false;
        changed = true;
    }
    if (curve.size() < SE::ToneMap::k_maxCurvePoints &&
        PG::Button("Curve Points", ICON_MD_ADD "  Add Point", "Add a point above the last one."))
    {
        const Point last = curve.back();
        curve.push_back({ last[0] + 1.0f, last[1] });
        changed = true;
    }
    if (PG::Button("Curve Reset", "Use Engine Default"))
    {
        curve.clear();
        changed = true;
    }
    return changed;
}

// stats: the running scene's metering, null while no scene is loaded.
bool DrawToneMapCategory(Graphics::ToneMapping& tm, const SE::ToneMap::ExposureStats* stats)
{
    const auto& d = Defaults().toneMapping;
    bool changed = false;
    if (PG::BeginCategory("Tone Mapping", { ICON_MD_HDR_STRONG, "Exposure Auto Eye Adaptation" }))
    {
        int op = static_cast<int>(tm.op);
        const char* ops[] = { "Reinhard", "ACES" };
        if (PG::Combo("Operator", op, static_cast<int>(d.op), ops, IM_ARRAYSIZE(ops)))
        {
            tm.op = static_cast<Graphics::ToneMapping::Operator>(op);
            changed = true;
        }
        changed |= PG::Bool("Auto Exposure", tm.autoExposure, d.autoExposure);
        changed |= PG::Slider(tm.autoExposure ? "Exposure Bias" : "Exposure", tm.exposure, d.exposure,
                              0.01f, 10.0f, "%.2f");
        ImGui::BeginDisabled(!tm.autoExposure);
        changed |= PG::Slider("Min EV100", tm.minEV100, d.minEV100, -10.0f, 10.0f, "%.1f");
        if (PG::Slider("Max EV100", tm.maxEV100, d.maxEV100, 5.0f, 24.0f, "%.1f"))
        {
            tm.maxEV100 = (std::max)(tm.maxEV100, tm.minEV100);
            changed = true;
        }
        changed |= PG::Slider("Adapt Bright", tm.adaptSpeedUp, d.adaptSpeedUp, 0.1f, 10.0f, "%.1f");
        changed |= PG::Slider("Adapt Dark", tm.adaptSpeedDown, d.adaptSpeedDown, 0.1f, 10.0f, "%.1f");
        if (tm.autoExposure)
        {
            if (stats && stats->valid)
                PG::TextF("Metered", "EV100 %.1f, adapted %.1f, %+.1f EV",
                          stats->meteredEV100, stats->adaptedEV100, stats->compensationEV);
            changed |= DrawExposureCurve(tm.exposureCurve);
        }
        ImGui::EndDisabled();
        changed |= PG::Slider("Purkinje (Low Light)", tm.purkinje, d.purkinje, 0.0f, 1.0f, "%.2f");
    }
    PG::EndCategory();
    return changed;
}

bool DrawBloomCategory(Graphics::Bloom& bloom)
{
    const auto& d = Defaults().bloom;
    bool changed = false;
    if (PG::BeginCategory("Bloom", { ICON_MD_FLARE, "Glow" }))
    {
        changed |= PG::Bool("Enabled", bloom.enabled, d.enabled);
        ImGui::BeginDisabled(!bloom.enabled);
        changed |= PG::Slider("Threshold", bloom.threshold, d.threshold, 0.0f, 4.0f, "%.2f");
        changed |= PG::Slider("Intensity", bloom.intensity, d.intensity, 0.0f, 0.5f, "%.3f");
        changed |= PG::Slider("Scatter", bloom.scatter, d.scatter, 0.0f, 1.0f, "%.2f");
        ImGui::EndDisabled();
    }
    PG::EndCategory();
    return changed;
}

bool DrawMotionBlurCategory(Graphics::MotionBlur& mb)
{
    const auto& d = Defaults().motionBlur;
    bool changed = false;
    if (PG::BeginCategory("Motion Blur", { ICON_MD_SPEED }))
    {
        changed |= PG::Bool("Enabled", mb.enabled, d.enabled);
        ImGui::BeginDisabled(!mb.enabled);
        changed |= PG::Slider("Shutter Angle", mb.shutterAngle, d.shutterAngle, 1.0f, 360.0f, "%.0f deg");
        changed |= PG::Slider("Max Blur", mb.maxBlurPixels, d.maxBlurPixels, 1.0f, 128.0f, "%.0f px");
        changed |= PG::SliderInt("Samples", mb.samples, d.samples, 4, 32);
        ImGui::EndDisabled();
    }
    PG::EndCategory();
    return changed;
}

bool DrawRayTracingCategory(Graphics::RayTracing& rayTracing)
{
    bool changed = false;
    if (PG::BeginCategory("Ray Tracing", { ICON_MD_BLUR_ON }))
        changed = PG::Bool("Enabled", rayTracing.enabled, Defaults().rayTracing.enabled,
                           "Off: nothing is ray-traced. On: the effects whose own page says so.\n"
                           "GPUs that cannot trace rays ignore it.");
    PG::EndCategory();
    return changed;
}

// An effect's own switch, on its page; `master` is the one on the Ray Tracing page.
bool DrawRayTracedSwitch(bool& traced, bool def, bool master, const char* tooltip)
{
    ImGui::BeginDisabled(!master);
    const bool changed = PG::Bool("Ray Traced", traced, def, master ? tooltip : "Ray tracing is off, see the Ray Tracing page.");
    ImGui::EndDisabled();
    return changed;
}

bool DrawReflectionsCategory(Graphics& graphics)
{
    auto& reflections = graphics.reflections;
    auto& rayTracing = graphics.rayTracing;
    const auto& d = Defaults().reflections;
    bool changed = false;
    if (PG::BeginCategory("Reflections", { ICON_MD_PANORAMA_FISH_EYE, "RTR" }))
    {
        changed |= DrawRayTracedSwitch(rayTracing.reflections, Defaults().rayTracing.reflections, rayTracing.enabled,
                                       "On smooth surfaces, in place of the reflection probes and the planar mirror.");
        ImGui::BeginDisabled(!rayTracing.enabled || !rayTracing.reflections);
        changed |= PG::Slider("Max Roughness", reflections.maxRoughness, d.maxRoughness, 0.05f, 1.0f, "%.2f");
        changed |= PG::Bool("Half Rate", reflections.halfRate, d.halfRate, "Traces half the pixels each frame.");
        ImGui::EndDisabled();
    }
    PG::EndCategory();
    return changed;
}

bool DrawGlobalIlluminationCategory(Graphics& graphics)
{
    auto& gi = graphics.globalIllumination;
    auto& rayTracing = graphics.rayTracing;
    const auto& d = Defaults().globalIllumination;
    bool changed = false;
    if (PG::BeginCategory("Global Illumination", { ICON_MD_BRIGHTNESS_7, "RTGI indirect light" }))
    {
        changed |= DrawRayTracedSwitch(rayTracing.globalIllumination, Defaults().rayTracing.globalIllumination,
                                       rayTracing.enabled, "Light that bounces off surfaces, in place of the sky's alone.");
        ImGui::BeginDisabled(!rayTracing.enabled || !rayTracing.globalIllumination);
        changed |= PG::Slider("Probe Spacing", gi.probeSpacing, d.probeSpacing, 0.25f, 8.0f, "%.2f m");
        ImGui::EndDisabled();
    }
    PG::EndCategory();
    return changed;
}

bool DrawAoCategory(Graphics& graphics)
{
    auto& ao = graphics.ambientOcclusion;
    auto& rayTracing = graphics.rayTracing;
    const auto& d = Defaults().ambientOcclusion;
    using Technique = Graphics::AmbientOcclusion::Technique;
    bool changed = false;
    if (PG::BeginCategory("Ambient Occlusion", { ICON_MD_GRADIENT, "RTAO / GTAO / SSAO" }))
    {
        changed |= PG::Bool("Enabled", ao.enabled, d.enabled);
        ImGui::BeginDisabled(!ao.enabled);
        changed |= DrawRayTracedSwitch(rayTracing.ambientOcclusion, Defaults().rayTracing.ambientOcclusion, rayTracing.enabled,
                                       "RTAO in place of the technique, which GPUs without ray tracing keep using.");
        const bool traced = rayTracing.enabled && rayTracing.ambientOcclusion;
        ImGui::BeginDisabled(traced);
        int technique = static_cast<int>(ao.technique);
        const char* techniques[] = { "SSAO", "GTAO" };
        if (PG::Combo("Technique", technique, static_cast<int>(d.technique), techniques,
                      IM_ARRAYSIZE(techniques), "Used while ambient occlusion is not ray-traced."))
        {
            ao.technique = static_cast<Technique>(technique);
            changed = true;
        }
        ImGui::EndDisabled();
        if (traced)
        {
            auto& rtao = ao.rtao;
            const auto& dr = d.rtao;
            changed |= PG::Slider("Radius", rtao.radius, dr.radius, 0.05f, 10.0f, "%.2f m");
            changed |= PG::Slider("Power", rtao.power, dr.power, 0.5f, 4.0f, "%.2f");
            changed |= PG::SliderInt("Samples", rtao.samples, dr.samples, 1, 16, "Rays per pixel.");
            changed |= PG::Slider("Bounce Albedo", rtao.bounceAlbedo, dr.bounceAlbedo, 0.0f, 0.95f, "%.2f");
            changed |= PG::Bool("Half Rate", rtao.halfRate, dr.halfRate, "Traces half the pixels each frame.");
        }
        else if (ao.technique == Technique::SSAO)
        {
            auto& ssao = ao.ssao;
            const auto& ds = d.ssao;
            changed |= PG::Slider("Radius", ssao.radius, ds.radius, 0.01f, 5.0f, "%.2f");
            changed |= PG::Slider("Bias", ssao.bias, ds.bias, 0.001f, 0.1f, "%.3f");
            changed |= PG::Slider("Power", ssao.power, ds.power, 0.5f, 8.0f, "%.1f");
        }
        else
        {
            auto& gtao = ao.gtao;
            const auto& dg = d.gtao;
            changed |= PG::Slider("Radius", gtao.radius, dg.radius, 0.05f, 5.0f, "%.2f m");
            changed |= PG::Slider("Falloff", gtao.falloff, dg.falloff, 0.05f, 1.0f, "%.2f");
            changed |= PG::Slider("Power", gtao.power, dg.power, 0.5f, 4.0f, "%.2f");
            changed |= PG::SliderInt("Slices", gtao.slices, dg.slices, 1, 4);
            changed |= PG::SliderInt("Steps", gtao.steps, dg.steps, 2, 8);
            changed |= PG::Slider("Thin Occluders", gtao.thinOccluder, dg.thinOccluder, 0.0f, 0.7f, "%.2f");
            changed |= PG::SliderInt("Temporal Frames", gtao.temporalFrames, dg.temporalFrames, 1, 32,
                                     "History length of the temporal accumulation (1 = off).");
            changed |= PG::SliderInt("Denoise Passes", gtao.denoisePasses, dg.denoisePasses, 0, 3);
            changed |= PG::Slider("Bounce Albedo", gtao.bounceAlbedo, dg.bounceAlbedo, 0.0f, 0.95f, "%.2f");
        }
        ImGui::EndDisabled();
    }
    PG::EndCategory();
    return changed;
}

// FSR and the engine TAA are mutually exclusive temporal AA paths.
// scene: the running scene (resolution readout, TAA history), null while
// no scene is loaded.
bool DrawTemporalAACategory(Graphics::AntiAliasing& aa, SE::SceneRuntime* scene,
                            uint32_t outWidth, uint32_t outHeight)
{
    const auto& d = Defaults().antiAliasing;
    using Method = Graphics::AntiAliasing::Method;
    bool changed = false;
    if (PG::BeginCategory("Temporal AA / Upscaling", { ICON_MD_ASPECT_RATIO, "FSR TAA Anti Aliasing Sharpening" }))
    {
        int method = static_cast<int>(aa.method);
        const char* methods[] = { "Off", "FSR", "Engine TAA" };
        if (PG::Combo("Method", method, static_cast<int>(d.method), methods, IM_ARRAYSIZE(methods)))
        {
            aa.method = static_cast<Method>(method);
            changed = true;
        }
        if (aa.method == Method::FSR)
        {
            auto& fsr = aa.fsr;
            const auto& df = d.fsr;
            int quality = static_cast<int>(fsr.quality);
            const char* modes[] = { "Quality (1.5x)", "Balanced (1.7x)",
                                    "Performance (2.0x)", "Native AA (1.0x)" };
            if (PG::Combo("Mode", quality, static_cast<int>(df.quality), modes, IM_ARRAYSIZE(modes)))
            {
                fsr.quality = static_cast<Graphics::AntiAliasing::FSR::Quality>(quality);
                changed = true;
            }
            changed |= PG::Bool("Machine Learning", fsr.machineLearning, df.machineLearning);
            changed |= PG::Bool("Sharpen", fsr.sharpen, df.sharpen);
            ImGui::BeginDisabled(!fsr.sharpen);
            changed |= PG::Slider("Sharpness", fsr.sharpness, df.sharpness, 0.0f, 1.0f, "%.2f");
            ImGui::EndDisabled();
            changed |= PG::Slider("Velocity Factor", fsr.velocityFactor, df.velocityFactor, 0.0f, 1.0f,
                                  "%.2f", 0, "Below 1 steadies thin features but ghosts moving objects.");
            if (scene)
                PG::TextF("Resolution", "%ux%u -> %ux%u", scene->fsr.RenderWidth(),
                          scene->fsr.RenderHeight(), outWidth, outHeight);
        }
        else if (aa.method == Method::TAA)
        {
            auto& taa = aa.taa;
            const auto& dt = d.taa;
            changed |= PG::Slider("History Blend", taa.blendFactor, dt.blendFactor, 0.5f, 0.98f, "%.2f");
            changed |= PG::Slider("Clamp Width", taa.clampGamma, dt.clampGamma, 0.5f, 2.5f, "%.2f");
            if (scene && PG::Button("History", ICON_MD_REPLAY "  Reset History"))
                scene->taa.ResetHistory();
        }
    }
    PG::EndCategory();
    return changed;
}

bool DrawFxaaCategory(Graphics::AntiAliasing::FXAA& fxaa)
{
    const auto& d = Defaults().antiAliasing.fxaa;
    bool changed = false;
    if (PG::BeginCategory("FXAA", { ICON_MD_BLUR_ON, "Anti Aliasing" }))
    {
        changed |= PG::Bool("Enabled", fxaa.enabled, d.enabled);
        ImGui::BeginDisabled(!fxaa.enabled);
        changed |= PG::Slider("Subpixel Quality", fxaa.subpixQuality, d.subpixQuality, 0.0f, 1.0f, "%.2f");
        changed |= PG::Slider("Edge Threshold", fxaa.edgeThreshold, d.edgeThreshold, 0.063f, 0.333f, "%.3f");
        changed |= PG::Slider("Edge Threshold Min", fxaa.edgeThresholdMin, d.edgeThresholdMin, 0.0f, 0.1f, "%.4f");
        ImGui::EndDisabled();
    }
    PG::EndCategory();
    return changed;
}

bool DrawFrameGenerationCategory(bool& enabled)
{
    bool changed = false;
    if (PG::BeginCategory("Frame Generation", { ICON_MD_ASPECT_RATIO, "FSR Interpolation" }))
        changed = PG::Bool("Enabled", enabled, Defaults().frameGeneration,
                           "Shows a generated frame between every two rendered ones. FoxPlayer on Windows only.");
    PG::EndCategory();
    return changed;
}

} // namespace

void ProjectSettingsWindow::SetSaved(const SE::GraphicsSettings& saved)
{
    m_saved = saved;
    m_dirty = false;
    m_saveError.clear();
}

void ProjectSettingsWindow::ResetSection(SE::GraphicsSettings& graphics) const
{
    const Graphics& d = Defaults();
    switch (m_section)
    {
    case Section::Shadows:
        graphics.shadows = d.shadows;
        break;
    case Section::AmbientOcclusion:
        graphics.ambientOcclusion = d.ambientOcclusion;
        graphics.rayTracing.ambientOcclusion = d.rayTracing.ambientOcclusion;
        break;
    case Section::Reflections:
        graphics.reflections = d.reflections;
        graphics.rayTracing.reflections = d.rayTracing.reflections;
        break;
    case Section::GlobalIllumination:
        graphics.globalIllumination = d.globalIllumination;
        graphics.rayTracing.globalIllumination = d.rayTracing.globalIllumination;
        break;
    case Section::RayTracing:
        graphics.rayTracing.enabled = d.rayTracing.enabled;
        break;
    case Section::PostProcessing:
        graphics.toneMapping = d.toneMapping;
        graphics.bloom       = d.bloom;
        graphics.motionBlur  = d.motionBlur;
        break;
    case Section::AntiAliasing:
        graphics.antiAliasing = d.antiAliasing;
        graphics.frameGeneration = d.frameGeneration;
        break;
    }
}

bool ProjectSettingsWindow::DrawHeader(SE::GraphicsSettings& graphics, bool sceneActive)
{
    bool changed = false;
    ImGui::BeginDisabled(!m_dirty);
    if (ImGui::Button(ICON_MD_SAVE "  Save"))
    {
        std::string error;
        if (SE::Project::SaveGraphics(k_projectFile, graphics, error))
        {
            SetSaved(graphics);
            SE_LOG_INFO("Project settings saved to %s", k_projectFile);
        }
        else
        {
            m_saveError = error;
            SE_LOG_ERROR("Could not save project settings to %s: %s", k_projectFile, error.c_str());
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_UNDO "  Revert"))
    {
        graphics = m_saved;
        m_saveError.clear();
        changed = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Restore the settings saved in %s.", k_projectFile);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_RESTORE "  Reset Page to Defaults"))
    {
        ResetSection(graphics);
        changed = true;
    }
    ImGui::SameLine();
    if (m_dirty)
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), ICON_MD_WARNING "  Unsaved changes");
    else
        ImGui::TextDisabled("Saved in %s", k_projectFile);
    if (!m_saveError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Save failed: %s", m_saveError.c_str());
    if (!sceneActive)
        ImGui::TextDisabled("No scene loaded: changes apply with the next scene load.");
    ImGui::Separator();
    return changed;
}

void ProjectSettingsWindow::DrawSectionList()
{
    struct Entry { Section section; const char* label; };
    static constexpr Entry k_rendering[] = {
        { Section::Shadows,            ICON_MD_TONALITY "  Shadows" },
        { Section::AmbientOcclusion,   ICON_MD_GRADIENT "  Ambient Occlusion" },
        { Section::Reflections,        ICON_MD_PANORAMA_FISH_EYE "  Reflections" },
        { Section::GlobalIllumination, ICON_MD_BRIGHTNESS_7 "  Global Illumination" },
        { Section::RayTracing,         ICON_MD_BLUR_ON "  Ray Tracing" },
        { Section::PostProcessing,     ICON_MD_HDR_STRONG "  Post Processing" },
        { Section::AntiAliasing,       ICON_MD_ASPECT_RATIO "  Anti-Aliasing" },
    };
    ImGui::SeparatorText("Rendering");
    ImGui::Indent();
    for (const Entry& entry : k_rendering)
        if (ImGui::Selectable(entry.label, m_section == entry.section))
            m_section = entry.section;
    ImGui::Unindent();
}

bool ProjectSettingsWindow::DrawWindow(bool& open, SE::SceneRuntime& scene, uint32_t outWidth,
                                       uint32_t outHeight)
{
    if (!open)
        return false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            { 0.5f, 0.5f });
    ImGui::SetNextWindowSize({ 760.0f, 560.0f }, ImGuiCond_FirstUseEver);
    // "###" keeps one window id while the unsaved marker comes and goes.
    const char* title = m_dirty ? "Project Settings*###ProjectSettings"
                                : "Project Settings###ProjectSettings";
    if (!ImGui::Begin(title, &open, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::End();
        return false;
    }

    SE::GraphicsSettings& graphics = scene.graphics;
    const bool sceneActive = scene.HasScene() && !scene.IsLoading();
    const bool autoExposureWas = graphics.toneMapping.autoExposure;
    bool changed = DrawHeader(graphics, sceneActive);

    ImGui::BeginChild("##sections", { ImGui::GetFontSize() * 12.0f, 0.0f }, ImGuiChildFlags_Borders);
    DrawSectionList();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##page", { 0.0f, 0.0f }, ImGuiChildFlags_None);
    PG::Begin("projectSettings", nullptr);
    switch (m_section)
    {
    case Section::Shadows:
        changed |= DrawShadowsCategory(graphics.shadows);
        break;
    case Section::AmbientOcclusion:
        changed |= DrawAoCategory(graphics);
        break;
    case Section::Reflections:
        changed |= DrawReflectionsCategory(graphics);
        break;
    case Section::GlobalIllumination:
        changed |= DrawGlobalIlluminationCategory(graphics);
        break;
    case Section::RayTracing:
        changed |= DrawRayTracingCategory(graphics.rayTracing);
        break;
    case Section::PostProcessing:
        changed |= DrawToneMapCategory(graphics.toneMapping,
                                       sceneActive ? &scene.toneMap.GetExposureStats() : nullptr);
        changed |= DrawBloomCategory(graphics.bloom);
        changed |= DrawMotionBlurCategory(graphics.motionBlur);
        break;
    case Section::AntiAliasing:
        changed |= DrawTemporalAACategory(graphics.antiAliasing, sceneActive ? &scene : nullptr,
                                          outWidth, outHeight);
        changed |= DrawFxaaCategory(graphics.antiAliasing.fxaa);
        changed |= DrawFrameGenerationCategory(graphics.frameGeneration);
        break;
    }
    PG::End();
    ImGui::EndChild();
    ImGui::End();

    if (!changed)
        return false;
    m_dirty = !SameSettings(graphics, m_saved);
    // While no scene is loaded the next scene load applies them.
    if (sceneActive)
    {
        scene.ApplyGraphicsSettings();
        if (!autoExposureWas && graphics.toneMapping.autoExposure)
            scene.toneMap.ResetAutoExposure();
    }
    return true;
}

} // namespace Editor
