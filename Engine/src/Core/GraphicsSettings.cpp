#include "Engine/Core/GraphicsSettings.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>

namespace SE {

namespace {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

constexpr size_t k_maxCurvePoints = 8; // ToneMap::k_maxCurvePoints

struct Reader
{
    const GraphicsErrorFn& error;

    std::string Path(const std::string& where, const char* key) const { return where + "." + key; }

    // The object at `value`, or null after reporting; unknown keys are errors.
    bool Object(const json& value, const std::string& where, std::initializer_list<const char*> keys) const
    {
        if (!value.is_object())
        {
            error(where, "expected an object");
            return false;
        }
        for (const auto& [key, field] : value.items())
        {
            bool known = false;
            for (const char* name : keys)
                known |= key == name;
            if (!known)
            {
                std::string allowed;
                for (const char* name : keys)
                    allowed += (allowed.empty() ? "" : ", ") + std::string(name);
                error(Path(where, key.c_str()), "unknown key (allowed: " + allowed + ")");
            }
        }
        return true;
    }

    void Bool(const json& object, const char* key, const std::string& where, bool& out) const
    {
        if (!object.contains(key))
            return;
        if (!object[key].is_boolean())
            error(Path(where, key), "expected true or false");
        else
            out = object[key].get<bool>();
    }

    void Number(const json& object, const char* key, const std::string& where, float& out,
                float min, float max) const
    {
        if (!object.contains(key))
            return;
        const json& field = object[key];
        if (!field.is_number() || !std::isfinite(field.get<double>()) ||
            field.get<double>() < min || field.get<double>() > max)
        {
            char range[96];
            snprintf(range, sizeof(range), "expected a number between %g and %g", min, max);
            error(Path(where, key), range);
        }
        else
            out = field.get<float>();
    }

    void Integer(const json& object, const char* key, const std::string& where, int& out,
                 int min, int max) const
    {
        if (!object.contains(key))
            return;
        const json& field = object[key];
        if (!field.is_number_integer() || field.get<int64_t>() < min || field.get<int64_t>() > max)
            error(Path(where, key), "expected an integer between " + std::to_string(min) + " and " +
                                        std::to_string(max));
        else
            out = field.get<int>();
    }

    // A string naming one of `names`; the index is stored through `out`.
    template <typename Enum>
    void Choice(const json& object, const char* key, const std::string& where, Enum& out,
                std::initializer_list<const char*> names) const
    {
        if (!object.contains(key))
            return;
        const json& field = object[key];
        if (field.is_string())
        {
            int index = 0;
            for (const char* name : names)
            {
                if (field.get<std::string>() == name)
                {
                    out = static_cast<Enum>(index);
                    return;
                }
                ++index;
            }
        }
        std::string allowed;
        for (const char* name : names)
            allowed += (allowed.empty() ? "'" : ", '") + std::string(name) + "'";
        error(Path(where, key), "expected one of " + allowed);
    }
};

void ReadExposureCurve(const Reader& reader, const json& tm, const std::string& where,
                       std::vector<std::array<float, 2>>& out)
{
    if (!tm.contains("exposureCurve"))
        return;
    const json& curve = tm["exposureCurve"];
    const std::string path = reader.Path(where, "exposureCurve");
    bool valid = curve.is_array() && !curve.empty() && curve.size() <= k_maxCurvePoints;
    float previous = -std::numeric_limits<float>::infinity();
    std::vector<std::array<float, 2>> points;
    for (size_t i = 0; valid && i < curve.size(); ++i)
    {
        const json& point = curve[i];
        valid = point.is_array() && point.size() == 2 && point[0].is_number() && point[1].is_number() &&
                point[0].get<float>() > previous;
        if (valid)
        {
            previous = point[0].get<float>();
            points.push_back({ point[0].get<float>(), point[1].get<float>() });
        }
    }
    if (!valid)
        reader.error(path, "expected 1 to 8 [EV100, compensation] number pairs with ascending EV100");
    else
        out = std::move(points);
}

void ReadShadows(const Reader& r, const json& value, const std::string& where, GraphicsSettings::Shadows& s)
{
    if (!r.Object(value, where, { "distance", "contactShadows" }))
        return;
    r.Number(value, "distance", where, s.distance, 0.0f, 20000.0f);
    r.Bool(value, "contactShadows", where, s.contactShadows);
}

void ReadToneMapping(const Reader& r, const json& value, const std::string& where,
                     GraphicsSettings::ToneMapping& t)
{
    if (!r.Object(value, where, { "operator", "exposure", "autoExposure", "minEV100", "maxEV100",
                                  "exposureCurve", "adaptSpeedUp", "adaptSpeedDown", "purkinje" }))
        return;
    r.Choice(value, "operator", where, t.op, { "Reinhard", "ACES" });
    r.Number(value, "exposure", where, t.exposure, 0.01f, 10.0f);
    r.Bool(value, "autoExposure", where, t.autoExposure);
    r.Number(value, "minEV100", where, t.minEV100, -30.0f, 30.0f);
    r.Number(value, "maxEV100", where, t.maxEV100, -30.0f, 30.0f);
    if (t.minEV100 > t.maxEV100)
        r.error(r.Path(where, "minEV100"), "minEV100 must not exceed maxEV100");
    ReadExposureCurve(r, value, where, t.exposureCurve);
    r.Number(value, "adaptSpeedUp", where, t.adaptSpeedUp, 0.0f, 100.0f);
    r.Number(value, "adaptSpeedDown", where, t.adaptSpeedDown, 0.0f, 100.0f);
    r.Number(value, "purkinje", where, t.purkinje, 0.0f, 1.0f);
}

void ReadBloom(const Reader& r, const json& value, const std::string& where, GraphicsSettings::Bloom& b)
{
    if (!r.Object(value, where, { "enabled", "threshold", "intensity", "scatter" }))
        return;
    r.Bool(value, "enabled", where, b.enabled);
    r.Number(value, "threshold", where, b.threshold, 0.0f, 100.0f);
    r.Number(value, "intensity", where, b.intensity, 0.0f, 10.0f);
    r.Number(value, "scatter", where, b.scatter, 0.0f, 1.0f);
}

void ReadMotionBlur(const Reader& r, const json& value, const std::string& where,
                    GraphicsSettings::MotionBlur& m)
{
    if (!r.Object(value, where, { "enabled", "shutterAngle", "maxBlurPixels", "samples" }))
        return;
    r.Bool(value, "enabled", where, m.enabled);
    r.Number(value, "shutterAngle", where, m.shutterAngle, 1.0f, 360.0f);
    r.Number(value, "maxBlurPixels", where, m.maxBlurPixels, 1.0f, 128.0f);
    r.Integer(value, "samples", where, m.samples, 4, 32);
}

void ReadAmbientOcclusion(const Reader& r, const json& value, const std::string& where,
                          GraphicsSettings::AmbientOcclusion& ao)
{
    if (!r.Object(value, where, { "enabled", "technique", "ssao", "gtao", "rtao" }))
        return;
    r.Bool(value, "enabled", where, ao.enabled);
    r.Choice(value, "technique", where, ao.technique, { "SSAO", "GTAO", "RTAO" });
    if (value.contains("ssao"))
    {
        const std::string path = r.Path(where, "ssao");
        const json& s = value["ssao"];
        if (r.Object(s, path, { "radius", "bias", "power" }))
        {
            r.Number(s, "radius", path, ao.ssao.radius, 0.001f, 50.0f);
            r.Number(s, "bias", path, ao.ssao.bias, 0.0f, 1.0f);
            r.Number(s, "power", path, ao.ssao.power, 0.1f, 16.0f);
        }
    }
    if (value.contains("gtao"))
    {
        const std::string path = r.Path(where, "gtao");
        const json& g = value["gtao"];
        if (r.Object(g, path, { "radius", "falloff", "power", "slices", "steps", "thinOccluder",
                                "temporalFrames", "denoisePasses", "bounceAlbedo" }))
        {
            r.Number(g, "radius", path, ao.gtao.radius, 0.01f, 50.0f);
            r.Number(g, "falloff", path, ao.gtao.falloff, 0.0f, 1.0f);
            r.Number(g, "power", path, ao.gtao.power, 0.1f, 16.0f);
            r.Integer(g, "slices", path, ao.gtao.slices, 1, 4);
            r.Integer(g, "steps", path, ao.gtao.steps, 2, 8);
            r.Number(g, "thinOccluder", path, ao.gtao.thinOccluder, 0.0f, 0.7f);
            r.Integer(g, "temporalFrames", path, ao.gtao.temporalFrames, 1, 32);
            r.Integer(g, "denoisePasses", path, ao.gtao.denoisePasses, 0, 3);
            r.Number(g, "bounceAlbedo", path, ao.gtao.bounceAlbedo, 0.0f, 0.95f);
        }
    }
    if (value.contains("rtao"))
    {
        const std::string path = r.Path(where, "rtao");
        const json& t = value["rtao"];
        if (r.Object(t, path, { "radius", "power", "samples", "bounceAlbedo", "halfRate" }))
        {
            r.Number(t, "radius", path, ao.rtao.radius, 0.01f, 100.0f);
            r.Number(t, "power", path, ao.rtao.power, 0.1f, 16.0f);
            r.Integer(t, "samples", path, ao.rtao.samples, 1, 16);
            r.Number(t, "bounceAlbedo", path, ao.rtao.bounceAlbedo, 0.0f, 0.95f);
            r.Bool(t, "halfRate", path, ao.rtao.halfRate);
        }
    }
}

void ReadAntiAliasing(const Reader& r, const json& value, const std::string& where,
                      GraphicsSettings::AntiAliasing& aa)
{
    if (!r.Object(value, where, { "method", "fsr", "taa", "fxaa" }))
        return;
    r.Choice(value, "method", where, aa.method, { "off", "fsr", "taa" });
    if (value.contains("fsr"))
    {
        const std::string path = r.Path(where, "fsr");
        const json& f = value["fsr"];
        if (r.Object(f, path, { "quality", "machineLearning", "sharpen", "sharpness", "velocityFactor" }))
        {
            r.Choice(f, "quality", path, aa.fsr.quality, { "quality", "balanced", "performance", "native" });
            r.Bool(f, "machineLearning", path, aa.fsr.machineLearning);
            r.Bool(f, "sharpen", path, aa.fsr.sharpen);
            r.Number(f, "sharpness", path, aa.fsr.sharpness, 0.0f, 1.0f);
            r.Number(f, "velocityFactor", path, aa.fsr.velocityFactor, 0.0f, 1.0f);
        }
    }
    if (value.contains("taa"))
    {
        const std::string path = r.Path(where, "taa");
        const json& t = value["taa"];
        if (r.Object(t, path, { "blendFactor", "clampGamma" }))
        {
            r.Number(t, "blendFactor", path, aa.taa.blendFactor, 0.0f, 0.99f);
            r.Number(t, "clampGamma", path, aa.taa.clampGamma, 0.1f, 5.0f);
        }
    }
    if (value.contains("fxaa"))
    {
        const std::string path = r.Path(where, "fxaa");
        const json& x = value["fxaa"];
        if (r.Object(x, path, { "enabled", "subpixQuality", "edgeThreshold", "edgeThresholdMin" }))
        {
            r.Bool(x, "enabled", path, aa.fxaa.enabled);
            r.Number(x, "subpixQuality", path, aa.fxaa.subpixQuality, 0.0f, 1.0f);
            r.Number(x, "edgeThreshold", path, aa.fxaa.edgeThreshold, 0.0f, 1.0f);
            r.Number(x, "edgeThresholdMin", path, aa.fxaa.edgeThresholdMin, 0.0f, 1.0f);
        }
    }
}

// Floats are stored as doubles in JSON (0.166f would print as 0.16599999368190765);
// round-trip them through their shortest float spelling.
void ShortenFloats(ojson& value)
{
    if (value.is_number_float())
    {
        char text[32];
        const auto result = std::to_chars(text, text + sizeof(text), static_cast<float>(value.get<double>()));
        double shortest = 0.0;
        std::from_chars(text, result.ptr, shortest); // unlike strtod, ignores the locale
        value = shortest;
    }
    else if (value.is_structured())
        for (auto& child : value)
            ShortenFloats(child);
}

const char* const k_techniqueNames[] = { "SSAO", "GTAO", "RTAO" };
const char* const k_rayTracingNames[] = { "custom", "off", "low", "medium", "high" };
const char* const k_methodNames[] = { "off", "fsr", "taa" };
const char* const k_qualityNames[] = { "quality", "balanced", "performance", "native" };

} // namespace

const char* RayTracingName(GraphicsSettings::RayTracing value)
{
    return k_rayTracingNames[static_cast<int>(value)];
}

bool ParseRayTracing(const std::string& name, GraphicsSettings::RayTracing& out)
{
    for (int i = 0; i < static_cast<int>(std::size(k_rayTracingNames)); ++i)
        if (name == k_rayTracingNames[i])
        {
            out = static_cast<GraphicsSettings::RayTracing>(i);
            return true;
        }
    return false;
}

void ApplyRayTracing(GraphicsSettings& settings, GraphicsSettings::RayTracing value)
{
    using RayTracing = GraphicsSettings::RayTracing;
    using Technique = GraphicsSettings::AmbientOcclusion::Technique;
    settings.rayTracing = value;
    if (value == RayTracing::Custom)
        return;
    if (value != RayTracing::Off)
        settings.ambientOcclusion.technique = Technique::RTAO;
    else if (settings.ambientOcclusion.technique == Technique::RTAO)
        settings.ambientOcclusion.technique = Technique::GTAO;
    settings.reflections.rayTraced = value >= RayTracing::Medium;
    if (value == RayTracing::Medium)
        settings.reflections.maxRoughness = (std::min)(settings.reflections.maxRoughness, 0.3f);
    settings.globalIllumination.enabled = value == RayTracing::High;
}

void ParseGraphicsSettings(const json& value, const std::string& where, GraphicsSettings& out,
                           const GraphicsErrorFn& error)
{
    const Reader reader{ error };
    if (!reader.Object(value, where, { "rayTracing", "shadows", "toneMapping", "bloom", "motionBlur",
                                       "ambientOcclusion", "reflections", "globalIllumination", "antiAliasing",
                                       "frameGeneration" }))
        return;
    reader.Bool(value, "frameGeneration", where, out.frameGeneration);
    reader.Choice(value, "rayTracing", where, out.rayTracing, { "custom", "off", "low", "medium", "high" });
    if (value.contains("shadows"))
        ReadShadows(reader, value["shadows"], reader.Path(where, "shadows"), out.shadows);
    if (value.contains("toneMapping"))
        ReadToneMapping(reader, value["toneMapping"], reader.Path(where, "toneMapping"), out.toneMapping);
    if (value.contains("bloom"))
        ReadBloom(reader, value["bloom"], reader.Path(where, "bloom"), out.bloom);
    if (value.contains("motionBlur"))
        ReadMotionBlur(reader, value["motionBlur"], reader.Path(where, "motionBlur"), out.motionBlur);
    if (value.contains("ambientOcclusion"))
        ReadAmbientOcclusion(reader, value["ambientOcclusion"], reader.Path(where, "ambientOcclusion"),
                             out.ambientOcclusion);
    if (value.contains("reflections"))
    {
        const std::string path = reader.Path(where, "reflections");
        const json& r = value["reflections"];
        if (reader.Object(r, path, { "rayTraced", "maxRoughness", "halfRate" }))
        {
            reader.Bool(r, "rayTraced", path, out.reflections.rayTraced);
            reader.Number(r, "maxRoughness", path, out.reflections.maxRoughness, 0.05f, 1.0f);
            reader.Bool(r, "halfRate", path, out.reflections.halfRate);
        }
    }
    if (value.contains("globalIllumination"))
    {
        const std::string path = reader.Path(where, "globalIllumination");
        const json& g = value["globalIllumination"];
        if (reader.Object(g, path, { "enabled", "probeSpacing" }))
        {
            reader.Bool(g, "enabled", path, out.globalIllumination.enabled);
            reader.Number(g, "probeSpacing", path, out.globalIllumination.probeSpacing, 0.25f, 8.0f);
        }
    }
    if (value.contains("antiAliasing"))
        ReadAntiAliasing(reader, value["antiAliasing"], reader.Path(where, "antiAliasing"), out.antiAliasing);
}

ojson GraphicsSettingsToJson(const GraphicsSettings& s)
{
    ojson tone = {
        { "operator", s.toneMapping.op == GraphicsSettings::ToneMapping::Operator::Reinhard ? "Reinhard" : "ACES" },
        { "exposure", s.toneMapping.exposure },
        { "autoExposure", s.toneMapping.autoExposure },
        { "minEV100", s.toneMapping.minEV100 },
        { "maxEV100", s.toneMapping.maxEV100 }
    };
    // An empty curve means "engine default"; the file has no way to spell that, so it stays absent.
    if (!s.toneMapping.exposureCurve.empty())
        tone["exposureCurve"] = s.toneMapping.exposureCurve;
    tone["adaptSpeedUp"] = s.toneMapping.adaptSpeedUp;
    tone["adaptSpeedDown"] = s.toneMapping.adaptSpeedDown;
    tone["purkinje"] = s.toneMapping.purkinje;

    const auto& ao = s.ambientOcclusion;
    const auto& aa = s.antiAliasing;
    ojson result{
        { "rayTracing", RayTracingName(s.rayTracing) },
        { "shadows", {
            { "distance", s.shadows.distance },
            { "contactShadows", s.shadows.contactShadows } } },
        { "toneMapping", std::move(tone) },
        { "bloom", {
            { "enabled", s.bloom.enabled },
            { "threshold", s.bloom.threshold },
            { "intensity", s.bloom.intensity },
            { "scatter", s.bloom.scatter } } },
        { "motionBlur", {
            { "enabled", s.motionBlur.enabled },
            { "shutterAngle", s.motionBlur.shutterAngle },
            { "maxBlurPixels", s.motionBlur.maxBlurPixels },
            { "samples", s.motionBlur.samples } } },
        { "ambientOcclusion", {
            { "enabled", ao.enabled },
            { "technique", k_techniqueNames[static_cast<int>(ao.technique)] },
            { "ssao", {
                { "radius", ao.ssao.radius },
                { "bias", ao.ssao.bias },
                { "power", ao.ssao.power } } },
            { "gtao", {
                { "radius", ao.gtao.radius },
                { "falloff", ao.gtao.falloff },
                { "power", ao.gtao.power },
                { "slices", ao.gtao.slices },
                { "steps", ao.gtao.steps },
                { "thinOccluder", ao.gtao.thinOccluder },
                { "temporalFrames", ao.gtao.temporalFrames },
                { "denoisePasses", ao.gtao.denoisePasses },
                { "bounceAlbedo", ao.gtao.bounceAlbedo } } },
            { "rtao", {
                { "radius", ao.rtao.radius },
                { "power", ao.rtao.power },
                { "samples", ao.rtao.samples },
                { "bounceAlbedo", ao.rtao.bounceAlbedo },
                { "halfRate", ao.rtao.halfRate } } } } },
        { "reflections", {
            { "rayTraced", s.reflections.rayTraced },
            { "maxRoughness", s.reflections.maxRoughness },
            { "halfRate", s.reflections.halfRate } } },
        { "globalIllumination", {
            { "enabled", s.globalIllumination.enabled },
            { "probeSpacing", s.globalIllumination.probeSpacing } } },
        { "antiAliasing", {
            { "method", k_methodNames[static_cast<int>(aa.method)] },
            { "fsr", {
                { "quality", k_qualityNames[static_cast<int>(aa.fsr.quality)] },
                { "machineLearning", aa.fsr.machineLearning },
                { "sharpen", aa.fsr.sharpen },
                { "sharpness", aa.fsr.sharpness },
                { "velocityFactor", aa.fsr.velocityFactor } } },
            { "taa", {
                { "blendFactor", aa.taa.blendFactor },
                { "clampGamma", aa.taa.clampGamma } } },
            { "fxaa", {
                { "enabled", aa.fxaa.enabled },
                { "subpixQuality", aa.fxaa.subpixQuality },
                { "edgeThreshold", aa.fxaa.edgeThreshold },
                { "edgeThresholdMin", aa.fxaa.edgeThresholdMin } } } } },
        { "frameGeneration", s.frameGeneration }
    };
    ShortenFloats(result);
    return result;
}

} // namespace SE
