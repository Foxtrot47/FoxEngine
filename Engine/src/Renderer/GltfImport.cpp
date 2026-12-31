#include "Renderer/GltfImport.h"
#include "Engine/Core/Logger.h"

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#include <mikktspace.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <unordered_map>
#include <vector>

namespace SE {
namespace {

namespace fs = std::filesystem;

using Mat4 = std::array<float, 16>; // cgltf column-major

constexpr Mat4 k_identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

struct Vec3 { float x, y, z; };

Vec3 Cross(const Vec3& a, const Vec3& b)
{
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

Vec3 Sub(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }

// Matches aiVector3D::NormalizeSafe: zero vectors stay zero.
Vec3 NormalizeSafe(const Vec3& v)
{
    const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return length > 0.0f ? Vec3 { v.x / length, v.y / length, v.z / length } : v;
}

const char* ResultName(cgltf_result result)
{
    switch (result)
    {
    case cgltf_result_success:         return "cgltf_result_success";
    case cgltf_result_data_too_short:  return "cgltf_result_data_too_short";
    case cgltf_result_unknown_format:  return "cgltf_result_unknown_format";
    case cgltf_result_invalid_json:    return "cgltf_result_invalid_json";
    case cgltf_result_invalid_gltf:    return "cgltf_result_invalid_gltf";
    case cgltf_result_invalid_options: return "cgltf_result_invalid_options";
    case cgltf_result_file_not_found:  return "cgltf_result_file_not_found";
    case cgltf_result_io_error:        return "cgltf_result_io_error";
    case cgltf_result_out_of_memory:   return "cgltf_result_out_of_memory";
    case cgltf_result_legacy_gltf:     return "cgltf_result_legacy_gltf";
    default:                           return "cgltf_result_unknown";
    }
}

struct DataDeleter { void operator()(cgltf_data* data) const { cgltf_free(data); } };

bool Fail(const char* path, const std::string& message, std::string* error)
{
    if (error) *error = message;
    SE_LOG_ERROR("Mesh::Load '%s': %s", path, message.c_str());
    return false;
}

std::string DecodeUri(const char* uri)
{
    std::string decoded = uri;
    decoded.resize(cgltf_decode_uri(decoded.data()));
    return decoded;
}

const cgltf_image* DdsImage(const cgltf_data* data, const cgltf_texture* texture)
{
    for (cgltf_size i = 0; i < texture->extensions_count; ++i)
    {
        const cgltf_extension& extension = texture->extensions[i];
        if (!extension.name || std::strcmp(extension.name, "MSFT_texture_dds") != 0 || !extension.data)
            continue;
        const nlohmann::json json = nlohmann::json::parse(extension.data, nullptr, false);
        if (json.is_object() && json.contains("source") && json["source"].is_number_unsigned())
        {
            const auto source = json["source"].get<size_t>();
            if (source < data->images_count)
                return &data->images[source];
        }
    }
    return nullptr;
}

// Image path relative to the glTF file, exactly as written (percent-decoded).
std::string TexturePath(const cgltf_data* data, const cgltf_texture* texture, const char* path)
{
    if (!texture)
        return {};
    const cgltf_image* image = DdsImage(data, texture);
    if (!image)
        image = texture->image;
    if (!image)
        return {};
    if (image->buffer_view || !image->uri || std::strncmp(image->uri, "data:", 5) == 0)
    {
        SE_LOG_WARN("glTF '%s': embedded image skipped", path);
        return {};
    }
    return DecodeUri(image->uri);
}

uint8_t ClampUVSet(cgltf_int texCoord)
{
    return static_cast<uint8_t>((std::clamp)(texCoord, cgltf_int(0), cgltf_int(2)));
}

// Standard texture view: texCoord plus KHR_texture_transform (offset, scale, texCoord
// override). UVs are stored as written, so the transform applies as uv * scale + offset.
TextureSlot ReadSlot(const cgltf_data* data, const cgltf_texture_view& view,
                     const cgltf_material* material, const char* path)
{
    TextureSlot slot;
    slot.path = TexturePath(data, view.texture, path);
    if (slot.path.empty())
        return slot;
    slot.uvSet = ClampUVSet(view.texcoord);
    if (view.has_transform)
    {
        const cgltf_texture_transform& transform = view.transform;
        if (transform.has_texcoord)
            slot.uvSet = ClampUVSet(transform.texcoord);
        slot.scale[0] = transform.scale[0];
        slot.scale[1] = transform.scale[1];
        slot.offset[0] = transform.offset[0];
        slot.offset[1] = transform.offset[1];
        if (transform.rotation != 0.0f)
            SE_LOG_WARN("glTF material '%s': texture transform rotation ignored",
                        material->name ? material->name : "");
    }
    return slot;
}

// extras.fox texture reference: { index, texCoord, uvScale, uvOffset }.
TextureSlot ReadExtrasSlot(const cgltf_data* data, const nlohmann::json& ref, const char* path)
{
    TextureSlot slot;
    if (!ref.is_object())
        return slot;
    const auto index = ref.find("index");
    if (index == ref.end() || !index->is_number_unsigned() || index->get<size_t>() >= data->textures_count)
        return slot;
    slot.path = TexturePath(data, &data->textures[index->get<size_t>()], path);
    if (slot.path.empty())
        return slot;
    const auto texCoord = ref.find("texCoord");
    if (texCoord != ref.end() && texCoord->is_number_integer())
        slot.uvSet = ClampUVSet(texCoord->get<cgltf_int>());
    const auto readPair = [&ref](const char* key, float (&out)[2]) {
        const auto value = ref.find(key);
        if (value != ref.end() && value->is_array() && value->size() == 2 &&
            (*value)[0].is_number() && (*value)[1].is_number())
        {
            out[0] = (*value)[0].get<float>();
            out[1] = (*value)[1].get<float>();
        }
    };
    readPair("uvScale", slot.scale);
    readPair("uvOffset", slot.offset);
    return slot;
}

// materials[i].extras.fox: occlusionChannel, detailAlbedo (+ mode/strength/neutral), detailNormal (+ strength),
// worldUV, vertexTint, clearcoatMask, billboard, decal, water, surface, material (.foxmat sidecar path relative to the
// glTF file, returned in `foxmat`).
void ReadFoxExtras(const cgltf_data* data, const cgltf_material* material, const char* path,
                   SubMeshInfo& out, std::string& foxmat)
{
    cgltf_size size = 0;
    if (cgltf_copy_extras_json(data, &material->extras, nullptr, &size) != cgltf_result_success || size <= 1)
        return;
    std::string text(size, '\0'); // JSON plus its terminator
    if (cgltf_copy_extras_json(data, &material->extras, text.data(), &size) != cgltf_result_success)
        return;
    text.resize(size - 1);
    const nlohmann::json extras = nlohmann::json::parse(text, nullptr, false);
    if (extras.is_discarded())
    {
        SE_LOG_WARN("glTF material '%s': invalid extras JSON", material->name ? material->name : "");
        return;
    }
    if (!extras.is_object())
        return;
    const auto fox = extras.find("fox");
    if (fox == extras.end() || !fox->is_object())
        return;

    const auto channel = fox->find("occlusionChannel");
    if (channel != fox->end() && channel->is_number_integer())
        out.occlusionChannel = channel->get<int>() == 1 ? uint8_t(1) : uint8_t(0);
    const auto detailAlbedo = fox->find("detailAlbedo");
    if (detailAlbedo != fox->end() && detailAlbedo->is_object())
    {
        out.detailAlbedo = ReadExtrasSlot(data, *detailAlbedo, path);
        const auto mode = detailAlbedo->find("mode");
        if (mode != detailAlbedo->end())
        {
            if (mode->is_string())
            {
                const std::string value = mode->get<std::string>();
                if (value == "overlay")
                    out.detailAlbedoBlend = DetailBlend::Overlay;
                else if (value == "multiply")
                    out.detailAlbedoBlend = DetailBlend::Multiply;
                else if (value == "alphaBlend")
                    out.detailAlbedoBlend = DetailBlend::AlphaBlend;
                else
                    SE_LOG_WARN("glTF material '%s': unknown detailAlbedo mode '%s'",
                                material->name ? material->name : "", value.c_str());
            }
            else
            {
                const std::string raw = mode->dump();
                SE_LOG_WARN("glTF material '%s': unknown detailAlbedo mode '%s'",
                            material->name ? material->name : "", raw.c_str());
            }
        }
        const auto strength = detailAlbedo->find("strength");
        if (strength != detailAlbedo->end() && strength->is_number())
            out.detailAlbedoStrength = strength->get<float>();
        const auto neutral = detailAlbedo->find("neutral");
        if (neutral != detailAlbedo->end())
        {
            float value = 0.0f;
            if (neutral->is_number())
                value = neutral->get<float>();
            if (neutral->is_number() && std::isfinite(value) && value > 0.0f && value <= 1.0f)
                out.detailAlbedoNeutral = value;
            else
                SE_LOG_WARN("glTF material '%s': invalid detailAlbedo neutral",
                            material->name ? material->name : "");
        }
    }
    const auto detailNormal = fox->find("detailNormal");
    if (detailNormal != fox->end() && detailNormal->is_object())
    {
        out.detailNormal = ReadExtrasSlot(data, *detailNormal, path);
        const auto strength = detailNormal->find("strength");
        if (strength != detailNormal->end() && strength->is_number())
            out.detailNormalStrength = strength->get<float>();
    }
    const auto worldUV = fox->find("worldUV");
    if (worldUV != fox->end() && worldUV->is_object())
    {
        const auto slotByName = [&out](const std::string& name) -> TextureSlot* {
            if (name == "baseColor")         return &out.albedo;
            if (name == "normal")            return &out.normal;
            if (name == "metallicRoughness") return &out.roughness;
            if (name == "emissive")          return &out.emissive;
            if (name == "occlusion")         return &out.occlusion;
            if (name == "detailAlbedo")      return &out.detailAlbedo;
            if (name == "detailNormal")      return &out.detailNormal;
            return nullptr;
        };
        for (const auto& entry : worldUV->items())
        {
            TextureSlot* slot = slotByName(entry.key());
            const nlohmann::json& value = entry.value();
            bool valid = slot != nullptr && value.is_array() && value.size() == 2 &&
                         value[0].is_number() && value[1].is_number();
            float sx = 0.0f, sy = 0.0f;
            if (valid)
            {
                sx = value[0].get<float>();
                sy = value[1].get<float>();
                valid = std::isfinite(sx) && sx > 0.0f && std::isfinite(sy) && sy > 0.0f;
            }
            if (!valid)
            {
                SE_LOG_WARN("glTF material '%s': invalid worldUV entry '%s'",
                            material->name ? material->name : "", entry.key().c_str());
                continue;
            }
            slot->uvSet = 3;
            slot->scale[0] = sx;
            slot->scale[1] = sy;
            slot->offset[0] = 0.0f;
            slot->offset[1] = 0.0f;
        }
    }
    const auto vertexTint = fox->find("vertexTint");
    if (vertexTint != fox->end())
    {
        if (vertexTint->is_string())
        {
            const std::string mode = vertexTint->get<std::string>();
            if (mode == "multiply")
                out.vertexTint = VertexTint::Multiply;
            else if (mode == "albedoAlphaMask")
                out.vertexTint = VertexTint::AlbedoAlphaMask;
            else
                SE_LOG_WARN("glTF material '%s': unknown vertexTint '%s'",
                            material->name ? material->name : "", mode.c_str());
        }
        else
        {
            const std::string raw = vertexTint->dump();
            SE_LOG_WARN("glTF material '%s': unknown vertexTint '%s'",
                        material->name ? material->name : "", raw.c_str());
        }
    }
    const auto clearcoatMask = fox->find("clearcoatMask");
    if (clearcoatMask != fox->end())
    {
        if (clearcoatMask->is_string())
        {
            const std::string mode = clearcoatMask->get<std::string>();
            if (mode == "albedoAlpha")
                out.clearcoatMaskFromAlbedoAlpha = true;
            else
                SE_LOG_WARN("glTF material '%s': unknown clearcoatMask '%s'",
                            material->name ? material->name : "", mode.c_str());
        }
        else
        {
            const std::string raw = clearcoatMask->dump();
            SE_LOG_WARN("glTF material '%s': unknown clearcoatMask '%s'",
                        material->name ? material->name : "", raw.c_str());
        }
    }
    const auto billboard = fox->find("billboard");
    if (billboard != fox->end())
    {
        const std::string mode = billboard->is_string() ? billboard->get<std::string>() : billboard->dump();
        if (mode == "cylindrical")
            out.billboard = true;
        else
            SE_LOG_WARN("glTF material '%s': unknown billboard '%s'",
                        material->name ? material->name : "", mode.c_str());
    }
    const auto decal = fox->find("decal");
    if (decal != fox->end())
    {
        // true, or { "order": n } (-128..127; higher draws over lower).
        if (decal->is_boolean())
            out.decal = decal->get<bool>();
        else if (decal->is_object())
        {
            out.decal = true;
            const auto order = decal->find("order");
            if (order != decal->end())
            {
                if (order->is_number_integer() && order->get<int>() >= -128 && order->get<int>() <= 127)
                    out.decalOrder = static_cast<int8_t>(order->get<int>());
                else
                    SE_LOG_WARN("glTF material '%s': decal order must be an integer in -128..127",
                                material->name ? material->name : "");
            }
        }
        else
        {
            const std::string raw = decal->dump();
            SE_LOG_WARN("glTF material '%s': unknown decal '%s'",
                        material->name ? material->name : "", raw.c_str());
        }
    }
    const auto water = fox->find("water");
    if (water != fox->end())
    {
        if (water->is_boolean())
            out.water = water->get<bool>();
        else
            SE_LOG_WARN("glTF material '%s': water must be a boolean",
                        material->name ? material->name : "");
    }
    const auto surface = fox->find("surface");
    if (surface != fox->end())
    {
        if (surface->is_string())
            out.surface = surface->get<std::string>();
        else
            SE_LOG_WARN("glTF material '%s': surface must be a string",
                        material->name ? material->name : "");
    }
    const auto sidecar = fox->find("material");
    if (sidecar != fox->end() && sidecar->is_string())
        foxmat = sidecar->get<std::string>();
}

// .foxmat terrain sidecar. `relative` is the sidecar path relative to the glTF directory;
// texture paths in it are relative to the sidecar and come back relative to the glTF
// directory (the mesh directory). Returns false with `error` on any validation failure.
bool ReadFoxMat(const fs::path& directory, const std::string& relative, TerrainMaterial& out,
                std::string& error)
{
    std::ifstream file(directory / relative, std::ios::binary);
    if (!file)
    {
        error = "cannot open file";
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const nlohmann::json root = nlohmann::json::parse(text, nullptr, false, false);
    if (root.is_discarded() || !root.is_object())
    {
        error = "invalid JSON";
        return false;
    }
    const auto fail = [&error](std::string message) {
        error = std::move(message);
        return false;
    };
    const auto format = root.find("format");
    if (format == root.end() || *format != "FoxMaterial")
        return fail("format must be \"FoxMaterial\"");
    const auto version = root.find("version");
    if (version == root.end() || !version->is_number_integer() || version->get<int>() != 1)
        return fail("version must be 1");
    const auto type = root.find("type");
    if (type == root.end() || *type != "terrain")
        return fail("type must be \"terrain\"");

    const fs::path base = fs::path(relative).parent_path();
    // Texture path string -> mesh-directory relative path; false when not a non-empty string.
    const auto texturePath = [&base](const nlohmann::json& value, std::string& outPath) {
        if (!value.is_string() || value.get_ref<const std::string&>().empty())
            return false;
        outPath = (base / value.get<std::string>()).lexically_normal().generic_string();
        return true;
    };
    const auto uvSet = [](const nlohmann::json& object, uint8_t& outSet) {
        const auto set = object.find("uvSet");
        if (set == object.end())
            return true;
        if (!set->is_number_integer() || set->get<int>() < 0 || set->get<int>() > 2)
            return false;
        outSet = static_cast<uint8_t>(set->get<int>());
        return true;
    };
    // Optional "uvScale": [sx, sy], both > 0 (default [1, 1]).
    const auto uvScale = [](const nlohmann::json& object, float (&outScale)[2]) {
        const auto scale = object.find("uvScale");
        if (scale == object.end())
            return true;
        if (!scale->is_array() || scale->size() != 2 || !(*scale)[0].is_number() || !(*scale)[1].is_number() ||
            !((*scale)[0].get<float>() > 0.0f) || !((*scale)[1].get<float>() > 0.0f))
            return false;
        outScale[0] = (*scale)[0].get<float>();
        outScale[1] = (*scale)[1].get<float>();
        return true;
    };

    const auto layers = root.find("layers");
    if (layers == root.end() || !layers->is_array() || layers->empty() || layers->size() > k_maxTerrainLayers)
        return fail("layers must be an array of 1 to 4 layers");
    TerrainMaterial terrain;
    terrain.layerCount = static_cast<uint8_t>(layers->size());
    for (size_t i = 0; i < layers->size(); ++i)
    {
        const nlohmann::json& layer = (*layers)[i];
        const std::string at = "layers[" + std::to_string(i) + "]";
        if (!layer.is_object())
            return fail(at + " must be an object");
        const auto albedo = layer.find("albedo");
        if (albedo == layer.end() || !texturePath(*albedo, terrain.layerAlbedo[i].path))
            return fail(at + ".albedo must be a texture path");
        const auto normal = layer.find("normal");
        if (normal != layer.end() && !texturePath(*normal, terrain.layerNormal[i].path))
            return fail(at + ".normal must be a texture path");
        // Tiled over the world, or once over a UV set (an aerial picture).
        const auto scale = layer.find("worldScale");
        if (layer.contains("uvSet"))
        {
            if (scale != layer.end())
                return fail(at + " has both worldScale and uvSet");
            if (!uvSet(layer, terrain.layerUVSet[i]))
                return fail(at + ".uvSet must be 0, 1 or 2");
            continue;
        }
        if (scale == layer.end() || !scale->is_number() || !(scale->get<float>() > 0.0f))
            return fail(at + ".worldScale must be a number greater than 0");
        terrain.layerScale[i] = scale->get<float>();
    }

    const auto alphaIsRoughness = root.find("albedoAlphaIsRoughness");
    if (alphaIsRoughness != root.end())
    {
        if (!alphaIsRoughness->is_boolean())
            return fail("albedoAlphaIsRoughness must be a boolean");
        terrain.albedoAlphaIsRoughness = alphaIsRoughness->get<bool>();
    }

    const auto splat = root.find("splat");
    if (splat != root.end())
    {
        const auto texture = splat->is_object() ? splat->find("texture") : splat->end();
        if (!splat->is_object() || texture == splat->end() || !texturePath(*texture, terrain.splat.path))
            return fail("splat.texture must be a texture path");
        if (!uvSet(*splat, terrain.splat.uvSet))
            return fail("splat.uvSet must be 0, 1 or 2");
        if (!uvScale(*splat, terrain.splat.scale))
            return fail("splat.uvScale must be two numbers greater than 0");
    }
    else if (terrain.layerCount > 1)
        return fail("splat is required with more than one layer");

    const auto overlay = root.find("overlay");
    if (overlay != root.end())
    {
        const auto texture = overlay->is_object() ? overlay->find("texture") : overlay->end();
        if (!overlay->is_object() || texture == overlay->end() || !texturePath(*texture, terrain.overlay.path))
            return fail("overlay.texture must be a texture path");
        if (!uvSet(*overlay, terrain.overlay.uvSet))
            return fail("overlay.uvSet must be 0, 1 or 2");
        if (!uvScale(*overlay, terrain.overlay.scale))
            return fail("overlay.uvScale must be two numbers greater than 0");
        terrain.overlayStrength = 1.0f;
        const auto strength = overlay->find("strength");
        if (strength != overlay->end())
        {
            if (!strength->is_number() || strength->get<float>() < 0.0f)
                return fail("overlay.strength must be a number of at least 0");
            terrain.overlayStrength = strength->get<float>();
        }
    }

    const auto roughnessScale = root.find("roughnessScale");
    if (roughnessScale != root.end())
    {
        if (!roughnessScale->is_number() || roughnessScale->get<float>() < 0.0f)
            return fail("roughnessScale must be a number of at least 0");
        terrain.roughnessScale = roughnessScale->get<float>();
    }
    out = std::move(terrain);
    return true;
}

// Same semantics as the Assimp path's ExtractSubMeshMaterial / ResolveRoughnessWorkflow /
// DetectAlphaMode for glTF sources. A readable .foxmat sidecar is added to `sourceFiles`.
SubMeshInfo ReadMaterial(const cgltf_data* data, const cgltf_material* material, const char* path,
                         std::vector<std::string>& sourceFiles)
{
    SubMeshInfo out;
    if (!material)
        return out;

    const cgltf_pbr_metallic_roughness& mr = material->pbr_metallic_roughness;
    const cgltf_pbr_specular_glossiness& sg = material->pbr_specular_glossiness;
    const bool specGloss = material->has_pbr_specular_glossiness != 0;

    out.albedo = ReadSlot(data, mr.base_color_texture, material, path);
    if (out.albedo.path.empty() && specGloss)
        out.albedo = ReadSlot(data, sg.diffuse_texture, material, path);
    out.normal = ReadSlot(data, material->normal_texture, material, path);

    if (specGloss)
        out.glossinessFactor = sg.glossiness_factor;
    out.roughness = ReadSlot(data, mr.metallic_roughness_texture, material, path);
    if (!out.roughness.path.empty())
        out.workflow = MaterialWorkflow::PackedMR;
    else if (specGloss)
    {
        out.roughness = ReadSlot(data, sg.specular_glossiness_texture, material, path);
        if (!out.roughness.path.empty())
            out.workflow = MaterialWorkflow::SpecularGloss;
        else
            // Texture-less spec/gloss: approximate with the scalar MR path.
            out.roughnessFactor = 1.0f - out.glossinessFactor;
    }
    if (!specGloss)
        out.roughnessFactor = mr.roughness_factor;

    out.emissive = ReadSlot(data, material->emissive_texture, material, path);
    out.occlusion = ReadSlot(data, material->occlusion_texture, material, path);
    if (!out.occlusion.path.empty())
        out.occlusionStrength = material->occlusion_texture.scale;
    if (material->has_clearcoat)
    {
        const cgltf_clearcoat& cc = material->clearcoat;
        out.clearcoat = (std::clamp)(cc.clearcoat_factor, 0.0f, 1.0f);
        out.clearcoatRoughness = (std::clamp)(cc.clearcoat_roughness_factor, 0.0f, 1.0f);
        out.clearcoatTex = ReadSlot(data, cc.clearcoat_texture, material, path);
        out.clearcoatRoughnessTex = ReadSlot(data, cc.clearcoat_roughness_texture, material, path);
        if (cc.clearcoat_normal_texture.texture)
        {
            static std::atomic<bool> warnedClearcoatNormal { false };
            if (!warnedClearcoatNormal.exchange(true, std::memory_order_relaxed))
                SE_LOG_WARN("glTF material '%s': clearcoatNormalTexture ignored (coat uses vertex normal)",
                            material->name ? material->name : "");
        }
    }
    std::string foxmat;
    ReadFoxExtras(data, material, path, out, foxmat);
    if (!foxmat.empty())
    {
        const fs::path directory = fs::path(path).parent_path();
        const fs::path sidecar = (directory / foxmat).lexically_normal();
        std::error_code ec;
        if (fs::is_regular_file(sidecar, ec))
            sourceFiles.push_back(sidecar.generic_string());
        std::string error;
        if (ReadFoxMat(directory, foxmat, out.terrain, error))
            out.kind = MaterialKind::Terrain;
        else
            SE_LOG_ERROR("foxmat '%s': %s", sidecar.generic_string().c_str(), error.c_str());
    }
    if (out.billboard)
    {
        // TEXCOORD2 carries the billboard offset (Basic.hlsl VS_Main).
        bool movedSlot = false;
        for (TextureSlot* slot : { &out.albedo, &out.normal, &out.roughness, &out.emissive, &out.occlusion,
                                   &out.detailAlbedo, &out.detailNormal, &out.clearcoatTex,
                                   &out.clearcoatRoughnessTex, &out.terrain.splat, &out.terrain.overlay })
            if (!slot->path.empty() && slot->uvSet == 2)
            {
                slot->uvSet = 0;
                movedSlot = true;
            }
        if (movedSlot)
            SE_LOG_WARN("glTF material '%s': uv set 2 is the billboard offset",
                        material->name ? material->name : "");
    }

    if (material->alpha_mode == cgltf_alpha_mode_mask)
        out.alphaMode = AlphaMode::Cutout;
    else if (material->alpha_mode == cgltf_alpha_mode_blend)
        out.alphaMode = AlphaMode::Transparent;
    out.alphaCutoff = material->alpha_cutoff;
    // A decal blends over the surface below by its albedo alpha whatever its glTF
    // alphaMode, so it never casts shadows or becomes part of a collider.
    if (out.decal)
        out.alphaMode = AlphaMode::Transparent;
    // Clearcoat albedo-alpha mask is honoured only for opaque materials; cutout/blend alpha stays opacity.
    if (out.alphaMode != AlphaMode::Opaque)
        out.clearcoatMaskFromAlbedoAlpha = false;
    return out;
}

bool IsTriangles(const cgltf_primitive& primitive)
{
    return primitive.type == cgltf_primitive_type_triangles ||
           primitive.type == cgltf_primitive_type_triangle_strip ||
           primitive.type == cgltf_primitive_type_triangle_fan;
}

uint32_t PackColorRGBA8(float r, float g, float b, float a)
{
    const auto toByte = [](float x) -> uint32_t {
        const float clamped = x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f;
        return static_cast<uint32_t>(clamped * 255.0f + 0.5f);
    };
    return toByte(r) | (toByte(g) << 8) | (toByte(b) << 16) | (toByte(a) << 24);
}

const cgltf_accessor* FindAttribute(const cgltf_primitive& primitive, cgltf_attribute_type type,
                                    cgltf_size components, cgltf_int index = 0)
{
    for (cgltf_size i = 0; i < primitive.attributes_count; ++i)
    {
        const cgltf_attribute& attribute = primitive.attributes[i];
        if (attribute.type == type && attribute.index == index && attribute.data &&
            cgltf_num_components(attribute.data->type) == components)
            return attribute.data;
    }
    return nullptr;
}

std::vector<float> Unpack(const cgltf_accessor* accessor)
{
    std::vector<float> values(cgltf_accessor_unpack_floats(accessor, nullptr, 0));
    if (cgltf_accessor_unpack_floats(accessor, values.data(), values.size()) != values.size())
        values.clear();
    return values;
}

// Primitive geometry in glTF space, shared by every node instance of its mesh.
struct PrimitiveGeometry
{
    std::vector<Vec3> positions, normals, tangents, bitangents;
    std::vector<float> uvs;       // 2 per vertex; empty when TEXCOORD_0 is absent
    std::vector<float> uvs1;      // 2 per vertex; empty when TEXCOORD_1 is absent
    std::vector<float> uvs2;      // 2 per vertex; empty when TEXCOORD_2 is absent
    std::vector<uint32_t> colors; // 1 per vertex (RGBA8 UNORM); empty when COLOR_0 is absent
    std::vector<float> billboard; // 2 per vertex (_BILLBOARD side, up); billboard materials only
    std::vector<uint32_t> indices; // triangle list, glTF (counter-clockwise) winding
};

bool ReadIndices(const cgltf_primitive& primitive, size_t vertexCount, std::vector<uint32_t>& out)
{
    std::vector<uint32_t> raw;
    if (const cgltf_accessor* accessor = primitive.indices)
    {
        raw.resize(accessor->count);
        if (cgltf_accessor_unpack_indices(accessor, raw.data(), sizeof(uint32_t), raw.size()) != raw.size())
        {
            // Sparse index accessors: unpack_floats applies the sparse substitution.
            const std::vector<float> values = Unpack(accessor);
            if (values.size() != raw.size())
                return false;
            for (size_t i = 0; i < raw.size(); ++i)
                raw[i] = static_cast<uint32_t>(values[i]);
        }
    }
    else
    {
        raw.resize(vertexCount);
        for (size_t i = 0; i < raw.size(); ++i)
            raw[i] = static_cast<uint32_t>(i);
    }

    out.clear();
    if (primitive.type == cgltf_primitive_type_triangles)
    {
        raw.resize(raw.size() / 3 * 3);
        out = std::move(raw);
    }
    else if (raw.size() >= 3)
    {
        out.reserve((raw.size() - 2) * 3);
        for (size_t i = 0; i + 2 < raw.size(); ++i)
        {
            if (primitive.type == cgltf_primitive_type_triangle_fan)
                out.insert(out.end(), { raw[0], raw[i + 1], raw[i + 2] });
            else if (i % 2 == 0)
                out.insert(out.end(), { raw[i], raw[i + 1], raw[i + 2] });
            else
                out.insert(out.end(), { raw[i + 1], raw[i], raw[i + 2] });
        }
    }
    for (const uint32_t index : out)
        if (index >= vertexCount)
            return false;
    return true;
}

// Area-weighted face normals accumulated over vertices with bit-identical positions.
void GenerateNormals(PrimitiveGeometry& geometry)
{
    struct Key
    {
        uint32_t x, y, z;
        bool operator==(const Key& other) const { return x == other.x && y == other.y && z == other.z; }
    };
    struct KeyHash
    {
        size_t operator()(const Key& key) const
        {
            return (size_t(key.x) * 73856093u) ^ (size_t(key.y) * 19349663u) ^ (size_t(key.z) * 83492791u);
        }
    };

    const size_t vertexCount = geometry.positions.size();
    std::unordered_map<Key, uint32_t, KeyHash> groups;
    groups.reserve(vertexCount);
    std::vector<uint32_t> group(vertexCount);
    for (size_t v = 0; v < vertexCount; ++v)
    {
        Key key;
        std::memcpy(&key, &geometry.positions[v], sizeof(key));
        group[v] = groups.emplace(key, static_cast<uint32_t>(groups.size())).first->second;
    }

    std::vector<Vec3> sums(groups.size(), Vec3 { 0, 0, 0 });
    for (size_t f = 0; f + 2 < geometry.indices.size(); f += 3)
    {
        const uint32_t a = geometry.indices[f], b = geometry.indices[f + 1], c = geometry.indices[f + 2];
        const Vec3 face = Cross(Sub(geometry.positions[b], geometry.positions[a]),
                                Sub(geometry.positions[c], geometry.positions[a]));
        for (const uint32_t v : { a, b, c })
        {
            Vec3& sum = sums[group[v]];
            sum.x += face.x; sum.y += face.y; sum.z += face.z;
        }
    }

    geometry.normals.resize(vertexCount);
    for (size_t v = 0; v < vertexCount; ++v)
    {
        const Vec3 n = NormalizeSafe(sums[group[v]]);
        geometry.normals[v] = n.x == 0.0f && n.y == 0.0f && n.z == 0.0f ? Vec3 { 0, 1, 0 } : n;
    }
}

struct MikkContext
{
    PrimitiveGeometry* geometry;
    std::vector<Vec3> tangentSum;
    std::vector<float> signSum;
};

MikkContext& Mikk(const SMikkTSpaceContext* context)
{
    return *static_cast<MikkContext*>(context->m_pUserData);
}

uint32_t MikkIndex(const SMikkTSpaceContext* context, int face, int vert)
{
    return Mikk(context).geometry->indices[size_t(face) * 3 + size_t(vert)];
}

void GenerateTangents(PrimitiveGeometry& geometry)
{
    const size_t vertexCount = geometry.positions.size();
    MikkContext state { &geometry, std::vector<Vec3>(vertexCount, Vec3 { 0, 0, 0 }),
                        std::vector<float>(vertexCount, 0.0f) };

    SMikkTSpaceInterface callbacks {};
    callbacks.m_getNumFaces = [](const SMikkTSpaceContext* context) {
        return static_cast<int>(Mikk(context).geometry->indices.size() / 3);
    };
    callbacks.m_getNumVerticesOfFace = [](const SMikkTSpaceContext*, const int) { return 3; };
    callbacks.m_getPosition = [](const SMikkTSpaceContext* context, float out[], const int face, const int vert) {
        const Vec3& p = Mikk(context).geometry->positions[MikkIndex(context, face, vert)];
        out[0] = p.x; out[1] = p.y; out[2] = p.z;
    };
    callbacks.m_getNormal = [](const SMikkTSpaceContext* context, float out[], const int face, const int vert) {
        const Vec3& n = Mikk(context).geometry->normals[MikkIndex(context, face, vert)];
        out[0] = n.x; out[1] = n.y; out[2] = n.z;
    };
    callbacks.m_getTexCoord = [](const SMikkTSpaceContext* context, float out[], const int face, const int vert) {
        const float* uv = Mikk(context).geometry->uvs.data() + size_t(MikkIndex(context, face, vert)) * 2;
        out[0] = uv[0]; out[1] = uv[1];
    };
    callbacks.m_setTSpaceBasic = [](const SMikkTSpaceContext* context, const float tangent[], const float sign,
                                    const int face, const int vert) {
        const uint32_t v = MikkIndex(context, face, vert);
        Vec3& sum = Mikk(context).tangentSum[v];
        sum.x += tangent[0]; sum.y += tangent[1]; sum.z += tangent[2];
        Mikk(context).signSum[v] += sign;
    };

    SMikkTSpaceContext context {};
    context.m_pInterface = &callbacks;
    context.m_pUserData = &state;
    genTangSpaceDefault(&context);

    geometry.tangents.resize(vertexCount);
    geometry.bitangents.resize(vertexCount);
    for (size_t v = 0; v < vertexCount; ++v)
    {
        const Vec3 t = NormalizeSafe(state.tangentSum[v]);
        if (t.x == 0.0f && t.y == 0.0f && t.z == 0.0f)
        {
            geometry.tangents[v] = { 1, 0, 0 };
            geometry.bitangents[v] = { 0, 1, 0 };
            continue;
        }
        // Assimp convention: the bitangent points towards decreasing V (see ReadGeometry).
        const float sign = state.signSum[v] < 0.0f ? 1.0f : -1.0f;
        const Vec3 b = Cross(geometry.normals[v], t);
        geometry.tangents[v] = t;
        geometry.bitangents[v] = { b.x * sign, b.y * sign, b.z * sign };
    }
}

// `billboard`: also read the `_BILLBOARD` offsets (empty when the primitive lacks them).
bool ReadGeometry(const cgltf_primitive& primitive, bool billboard, PrimitiveGeometry& geometry)
{
    const cgltf_accessor* position = FindAttribute(primitive, cgltf_attribute_type_position, 3);
    if (!position)
        return false;
    const std::vector<float> positions = Unpack(position);
    const size_t vertexCount = position->count;
    if (positions.size() != vertexCount * 3)
        return false;
    geometry.positions.resize(vertexCount);
    std::memcpy(geometry.positions.data(), positions.data(), positions.size() * sizeof(float));

    if (!ReadIndices(primitive, vertexCount, geometry.indices))
        return false;

    const auto readVec3 = [vertexCount](const cgltf_accessor* accessor, std::vector<Vec3>& out) {
        if (!accessor || accessor->count != vertexCount)
            return false;
        const std::vector<float> values = Unpack(accessor);
        if (values.size() != vertexCount * 3)
            return false;
        out.resize(vertexCount);
        std::memcpy(out.data(), values.data(), values.size() * sizeof(float));
        return true;
    };
    if (!readVec3(FindAttribute(primitive, cgltf_attribute_type_normal, 3), geometry.normals))
        GenerateNormals(geometry);

    const auto readUV = [&](cgltf_int index, std::vector<float>& out) {
        if (const cgltf_accessor* uv = FindAttribute(primitive, cgltf_attribute_type_texcoord, 2, index))
        {
            if (uv->count == vertexCount)
                out = Unpack(uv);
            if (out.size() != vertexCount * 2)
                out.clear();
        }
    };
    readUV(0, geometry.uvs);
    readUV(1, geometry.uvs1);
    readUV(2, geometry.uvs2);

    const cgltf_accessor* color = FindAttribute(primitive, cgltf_attribute_type_color, 4, 0);
    cgltf_size colorComponents = 4;
    if (!color)
    {
        color = FindAttribute(primitive, cgltf_attribute_type_color, 3, 0);
        colorComponents = 3;
    }
    if (color && color->count == vertexCount)
    {
        const std::vector<float> values = Unpack(color);
        if (values.size() == vertexCount * colorComponents)
        {
            geometry.colors.resize(vertexCount);
            for (size_t v = 0; v < vertexCount; ++v)
            {
                const float* c = values.data() + v * colorComponents;
                geometry.colors[v] = PackColorRGBA8(c[0], c[1], c[2], colorComponents == 4 ? c[3] : 1.0f);
            }
        }
    }
    if (billboard)
        for (cgltf_size i = 0; i < primitive.attributes_count; ++i)
        {
            const cgltf_attribute& attribute = primitive.attributes[i];
            if (attribute.type != cgltf_attribute_type_custom || !attribute.name ||
                std::strcmp(attribute.name, "_BILLBOARD") != 0 || !attribute.data ||
                attribute.data->count != vertexCount || cgltf_num_components(attribute.data->type) != 2)
                continue;
            geometry.billboard = Unpack(attribute.data);
            if (geometry.billboard.size() != vertexCount * 2)
                geometry.billboard.clear();
            break;
        }

    const cgltf_accessor* tangent = FindAttribute(primitive, cgltf_attribute_type_tangent, 4);
    std::vector<float> tangents;
    if (tangent && tangent->count == vertexCount)
        tangents = Unpack(tangent);
    // glTF bitangents are cross(N, T) * w, pointing towards increasing V. The Assimp
    // path (the shading reference) negates every bitangent in ConvertToLeftHanded on
    // top of the Z mirror, so they are stored negated here.
    if (tangents.size() == vertexCount * 4)
    {
        geometry.tangents.resize(vertexCount);
        geometry.bitangents.resize(vertexCount);
        for (size_t v = 0; v < vertexCount; ++v)
        {
            const float* t = tangents.data() + v * 4;
            geometry.tangents[v] = { t[0], t[1], t[2] };
            const Vec3 b = Cross(geometry.normals[v], geometry.tangents[v]);
            geometry.bitangents[v] = { -b.x * t[3], -b.y * t[3], -b.z * t[3] };
        }
    }
    else if (!geometry.uvs.empty())
        GenerateTangents(geometry);
    else
    {
        geometry.tangents.assign(vertexCount, Vec3 { 1, 0, 0 });
        geometry.bitangents.assign(vertexCount, Vec3 { 0, 1, 0 });
    }
    return true;
}

// Bakes one node instance into the output streams in engine space: world transform
// (normals, tangents and bitangents by its inverse transpose), Z mirrored and winding
// reversed, as Assimp's ConvertToLeftHanded produces. UVs stay as authored: Assimp's
// glTF reader flips V on load and FlipUVs flips it back.
void AppendInstance(const PrimitiveGeometry& geometry, const Mat4& world, const SubMeshInfo& material,
                    MeshSourceData& output)
{
    const bool transform = world != k_identity;
    // Upper 3x3, row-major: a[row][col] = world[col * 4 + row].
    float a[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            a[r][c] = world[c * 4 + r];
    const float det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                      a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                      a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    // Inverse transpose = cofactor matrix / det.
    float normalMat[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
        {
            const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
            const float cofactor = a[r1][c1] * a[r2][c2] - a[r1][c2] * a[r2][c1];
            normalMat[r][c] = det != 0.0f ? cofactor / det : cofactor;
        }

    const auto point = [&](const Vec3& p) {
        return Vec3 { a[0][0] * p.x + a[0][1] * p.y + a[0][2] * p.z + world[12],
                      a[1][0] * p.x + a[1][1] * p.y + a[1][2] * p.z + world[13],
                      a[2][0] * p.x + a[2][1] * p.y + a[2][2] * p.z + world[14] };
    };
    const auto direction = [&](const Vec3& d) {
        return NormalizeSafe({ normalMat[0][0] * d.x + normalMat[0][1] * d.y + normalMat[0][2] * d.z,
                               normalMat[1][0] * d.x + normalMat[1][1] * d.y + normalMat[1][2] * d.z,
                               normalMat[2][0] * d.x + normalMat[2][1] * d.y + normalMat[2][2] * d.z });
    };
    // Tangents lie in the surface: they move with it, as in Basic.hlsl.
    const auto tangent = [&](const Vec3& d) {
        return NormalizeSafe({ a[0][0] * d.x + a[0][1] * d.y + a[0][2] * d.z,
                               a[1][0] * d.x + a[1][1] * d.y + a[1][2] * d.z,
                               a[2][0] * d.x + a[2][1] * d.y + a[2][2] * d.z });
    };

    MeshSubMeshSource record;
    record.firstVertex = static_cast<uint32_t>(output.vertices.size());
    record.vertexCount = static_cast<uint32_t>(geometry.positions.size());
    output.vertices.resize(output.vertices.size() + geometry.positions.size());
    MeshVertex* vertex = output.vertices.data() + record.firstVertex;
    const bool hasUV    = !geometry.uvs.empty();
    const bool hasUV1   = !geometry.uvs1.empty();
    const bool hasUV2   = !geometry.uvs2.empty();
    const bool hasColor = !geometry.colors.empty();
    const bool billboard = material.billboard;
    for (size_t v = 0; v < geometry.positions.size(); ++v, ++vertex)
    {
        Vec3 p = geometry.positions[v], n = geometry.normals[v];
        Vec3 t = geometry.tangents[v], b = geometry.bitangents[v];
        if (transform)
        {
            p = point(p);
            n = direction(n);
            t = tangent(t);
            b = tangent(b);
        }
        vertex->x = p.x;   vertex->y = p.y;   vertex->z = -p.z;
        vertex->nx = n.x;  vertex->ny = n.y;  vertex->nz = -n.z;
        vertex->tx = t.x;  vertex->ty = t.y;  vertex->tz = -t.z;
        vertex->bx = b.x;  vertex->by = b.y;  vertex->bz = -b.z;
        vertex->u  = hasUV  ? geometry.uvs[v * 2]      : 0.0f;
        vertex->v  = hasUV  ? geometry.uvs[v * 2 + 1]  : 0.0f;
        vertex->u1 = hasUV1 ? geometry.uvs1[v * 2]     : vertex->u;
        vertex->v1 = hasUV1 ? geometry.uvs1[v * 2 + 1] : vertex->v;
        vertex->u2 = hasUV2 ? geometry.uvs2[v * 2]     : vertex->u;
        vertex->v2 = hasUV2 ? geometry.uvs2[v * 2 + 1] : vertex->v;
        vertex->color = hasColor ? geometry.colors[v]  : 0xFFFFFFFFu;
        output.bounds.Expand({ vertex->x, vertex->y, vertex->z });
        record.bounds.Expand({ vertex->x, vertex->y, vertex->z });
        if (billboard)
        {
            // World-unit (side, up) offsets, expanded in VS_Main about +Y; the bounds
            // enclose the card at every facing.
            vertex->u2 = geometry.billboard[v * 2];
            vertex->v2 = geometry.billboard[v * 2 + 1];
            const float side = std::fabs(vertex->u2);
            for (const Vec3& corner : { Vec3 { vertex->x - side, vertex->y, vertex->z - side },
                                        Vec3 { vertex->x + side, vertex->y, vertex->z + side },
                                        Vec3 { vertex->x, vertex->y + vertex->v2, vertex->z } })
            {
                output.bounds.Expand({ corner.x, corner.y, corner.z });
                record.bounds.Expand({ corner.x, corner.y, corner.z });
            }
        }
    }

    // The Z mirror reverses winding; a mirroring node transform reverses it back.
    const bool flip = det >= 0.0f;
    record.firstIndex = static_cast<uint32_t>(output.indices.size());
    record.indexCount = static_cast<uint32_t>(geometry.indices.size());
    output.indices.resize(output.indices.size() + geometry.indices.size());
    uint32_t* index = output.indices.data() + record.firstIndex;
    for (size_t f = 0; f < geometry.indices.size(); f += 3, index += 3)
    {
        index[0] = geometry.indices[f + (flip ? 2 : 0)];
        index[1] = geometry.indices[f + 1];
        index[2] = geometry.indices[f + (flip ? 0 : 2)];
    }

    record.material = material;
    output.subMeshes.push_back(std::move(record));
}

// Appends the geometry once with one placement per transform. Mirrored transforms share a
// copy flipped along X, so that no placement reverses the winding.
void AppendInstanced(const PrimitiveGeometry& geometry, const std::vector<Mat4>& worlds, bool mirrored,
                     const SubMeshInfo& material, MeshSourceData& output)
{
    using namespace DirectX;
    if (worlds.empty())
        return;
    const AABB meshBounds = output.bounds;
    Mat4 flip = k_identity;
    if (mirrored)
        flip[0] = -1.0f;
    AppendInstance(geometry, flip, material, output);
    output.bounds = meshBounds;

    MeshSubMeshSource& record = output.subMeshes.back();
    record.bounds = AABB {};
    record.firstInstance = static_cast<uint32_t>(output.instances.size());
    record.instanceCount = static_cast<uint32_t>(worlds.size());
    for (const Mat4& world : worlds)
    {
        // Row vectors, with the Z mirror AppendInstance applies on both sides.
        MeshInstance instance;
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row)
                instance.transform.m[column][row] =
                    ((column == 2) != (row == 2)) != (mirrored && column == 0) ? -world[column * 4 + row]
                                                                               : world[column * 4 + row];
        const XMMATRIX transform = XMLoadFloat4x4(&instance.transform);
        for (uint32_t v = 0; v < record.vertexCount; ++v)
        {
            const MeshVertex& vertex = output.vertices[record.firstVertex + v];
            XMFLOAT3 point;
            XMStoreFloat3(&point, XMVector3Transform(XMVectorSet(vertex.x, vertex.y, vertex.z, 1.0f), transform));
            instance.bounds.Expand(point);
        }
        for (const XMFLOAT3& corner : { instance.bounds.min, instance.bounds.max })
        {
            record.bounds.Expand(corner);
            output.bounds.Expand(corner);
        }
        output.instances.push_back(instance);
    }
}

// Where a mesh is drawn: `baked` transforms each get their own copy of the vertices,
// `instanced` and `mirrored` (negative determinant) ones share one each.
struct Placements
{
    std::vector<Mat4> baked, instanced, mirrored;
};

float Determinant(const Mat4& m)
{
    return m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) +
           m[8] * (m[1] * m[6] - m[5] * m[2]);
}

// EXT_mesh_gpu_instancing: `world` times each instance's translation, rotation and scale.
bool ReadGpuInstances(const cgltf_mesh_gpu_instancing& instancing, const Mat4& world, Placements& out)
{
    const cgltf_accessor* translation = nullptr;
    const cgltf_accessor* rotation = nullptr;
    const cgltf_accessor* scale = nullptr;
    cgltf_size count = 0;
    for (cgltf_size i = 0; i < instancing.attributes_count; ++i)
    {
        const cgltf_attribute& attribute = instancing.attributes[i];
        if (i == 0)
            count = attribute.data->count;
        else if (attribute.data->count != count)
            return false;
        if (std::strcmp(attribute.name, "TRANSLATION") == 0) translation = attribute.data;
        else if (std::strcmp(attribute.name, "ROTATION") == 0) rotation = attribute.data;
        else if (std::strcmp(attribute.name, "SCALE") == 0) scale = attribute.data;
    }
    for (cgltf_size i = 0; i < count; ++i)
    {
        cgltf_node node {};
        node.has_translation = node.has_rotation = node.has_scale = 1;
        node.rotation[3] = node.scale[0] = node.scale[1] = node.scale[2] = 1.0f;
        if ((translation && !cgltf_accessor_read_float(translation, i, node.translation, 3)) ||
            (rotation && !cgltf_accessor_read_float(rotation, i, node.rotation, 4)) ||
            (scale && !cgltf_accessor_read_float(scale, i, node.scale, 3)))
            return false;
        Mat4 local, placed;
        cgltf_node_transform_local(&node, local.data());
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row)
            {
                float& value = placed[column * 4 + row] = 0.0f;
                for (int k = 0; k < 4; ++k)
                    value += world[k * 4 + row] * local[column * 4 + k];
            }
        (Determinant(placed) < 0.0f ? out.mirrored : out.instanced).push_back(placed);
    }
    return true;
}

// World transforms per mesh, depth-first in node order; a mesh referenced by several
// nodes gets one entry per node. False on unreadable instancing attributes.
bool CollectPlacements(const cgltf_data* data, const cgltf_node* node, std::vector<Placements>& out)
{
    if (node->mesh)
    {
        Mat4 world;
        cgltf_node_transform_world(node, world.data());
        Placements& placements = out[size_t(node->mesh - data->meshes)];
        if (!node->has_mesh_gpu_instancing)
            placements.baked.push_back(world);
        else if (!ReadGpuInstances(node->mesh_gpu_instancing, world, placements))
            return false;
    }
    for (cgltf_size i = 0; i < node->children_count; ++i)
        if (!CollectPlacements(data, node->children[i], out))
            return false;
    return true;
}

} // namespace

bool ImportGltf(const char* path, MeshSourceData& output,
                const Mesh::ImportProgressCallback& progress, std::string* error)
{
    output = {};
    const auto cancelled = [&](float value) {
        if (!progress || progress(value))
            return false;
        if (error) *error = "cancelled";
        return true;
    };
    if (cancelled(0.0f))
        return false;

    cgltf_options options {};
    cgltf_data* parsed = nullptr;
    cgltf_result result = cgltf_parse_file(&options, path, &parsed);
    const std::unique_ptr<cgltf_data, DataDeleter> data(parsed);
    if (result != cgltf_result_success)
        return Fail(path, std::string("glTF: ") + ResultName(result) + " in " + path, error);
    for (cgltf_size i = 0; i < data->extensions_required_count; ++i)
    {
        const char* name = data->extensions_required[i];
        if (std::strcmp(name, "KHR_draco_mesh_compression") == 0 || std::strcmp(name, "EXT_meshopt_compression") == 0)
            return Fail(path, std::string("glTF: unsupported compression ") + name, error);
    }
    result = cgltf_load_buffers(&options, data.get(), path);
    if (result == cgltf_result_success)
        result = cgltf_validate(data.get());
    if (result != cgltf_result_success)
        return Fail(path, std::string("glTF: ") + ResultName(result) + " in " + path, error);
    if (cancelled(0.5f))
        return false;

    const fs::path directory = fs::path(path).parent_path();
    output.sourceFiles.push_back(fs::path(path).lexically_normal().generic_string());
    for (cgltf_size i = 0; i < data->buffers_count; ++i)
    {
        const char* uri = data->buffers[i].uri;
        if (uri && std::strncmp(uri, "data:", 5) != 0)
            output.sourceFiles.push_back((directory / DecodeUri(uri)).lexically_normal().generic_string());
    }
    std::vector<SubMeshInfo> materials(data->materials_count);
    for (cgltf_size i = 0; i < data->materials_count; ++i)
        materials[i] = ReadMaterial(data.get(), &data->materials[i], path, output.sourceFiles);
    std::sort(output.sourceFiles.begin(), output.sourceFiles.end());
    output.sourceFiles.erase(std::unique(output.sourceFiles.begin(), output.sourceFiles.end()),
                             output.sourceFiles.end());
    output.directory = Mesh::SourceDirectory(path);
    output.bounds = AABB {};

    std::vector<Placements> placements(data->meshes_count);
    const cgltf_scene* scene = data->scene ? data->scene : (data->scenes_count > 0 ? data->scenes : nullptr);
    if (scene)
        for (cgltf_size i = 0; i < scene->nodes_count; ++i)
            if (!CollectPlacements(data.get(), scene->nodes[i], placements))
                return Fail(path, "glTF: unreadable EXT_mesh_gpu_instancing attributes", error);
    if (!scene) // a file without scenes: everything
        for (cgltf_size i = 0; i < data->nodes_count; ++i)
            if (!data->nodes[i].parent && !CollectPlacements(data.get(), &data->nodes[i], placements))
                return Fail(path, "glTF: unreadable EXT_mesh_gpu_instancing attributes", error);

    // Meshes no node uses at all are drawn once; one whose nodes are outside the scene (the
    // coarser levels of MSFT_lod) is not.
    for (cgltf_size m = 0; m < data->meshes_count; ++m)
        if (std::none_of(data->nodes, data->nodes + data->nodes_count,
                         [&](const cgltf_node& node) { return node.mesh == &data->meshes[m]; }))
            placements[m].baked.push_back(k_identity);

    const SubMeshInfo defaultMaterial;

    // Mesh-major order (all instances of a primitive together), as the Assimp path emits.
    uint64_t totalVertices = 0;
    uint64_t totalIndices = 0;
    size_t totalSubMeshes = 0;
    for (cgltf_size m = 0; m < data->meshes_count; ++m)
    {
        const cgltf_mesh& mesh = data->meshes[m];
        const size_t copies = placements[m].baked.size() + (placements[m].instanced.empty() ? 0 : 1) +
                              (placements[m].mirrored.empty() ? 0 : 1);
        for (cgltf_size p = 0; p < mesh.primitives_count; ++p)
        {
            const cgltf_primitive& primitive = mesh.primitives[p];
            const cgltf_accessor* position = FindAttribute(primitive, cgltf_attribute_type_position, 3);
            if (!position || !IsTriangles(primitive))
                continue;
            const uint64_t count = primitive.indices ? primitive.indices->count : position->count;
            const uint64_t indexCount = primitive.type == cgltf_primitive_type_triangles
                ? count : (count >= 3 ? (count - 2) * 3 : 0);
            totalVertices += uint64_t(position->count) * copies;
            totalIndices += indexCount * copies;
            totalSubMeshes += copies;
        }
    }
    if (totalVertices > UINT32_MAX || totalIndices > UINT32_MAX)
        return Fail(path, "mesh exceeds 2^32 vertices or indices", error);
    output.vertices.reserve(static_cast<size_t>(totalVertices));
    output.indices.reserve(static_cast<size_t>(totalIndices));
    output.subMeshes.reserve(totalSubMeshes);

    size_t emitted = 0;
    const float total = static_cast<float>((std::max)(totalSubMeshes, size_t(1)));
    for (cgltf_size m = 0; m < data->meshes_count; ++m)
    {
        if (placements[m].baked.empty() && placements[m].instanced.empty() && placements[m].mirrored.empty())
            continue;
        const cgltf_mesh& mesh = data->meshes[m];
        for (cgltf_size p = 0; p < mesh.primitives_count; ++p)
        {
            const cgltf_primitive& primitive = mesh.primitives[p];
            if (!IsTriangles(primitive))
            {
                SE_LOG_WARN("glTF '%s': skipped non-triangle primitive", path);
                continue;
            }
            if (!FindAttribute(primitive, cgltf_attribute_type_position, 3))
            {
                SE_LOG_WARN("glTF '%s': skipped primitive without POSITION", path);
                continue;
            }
            const SubMeshInfo* material = primitive.material
                ? &materials[size_t(primitive.material - data->materials)] : &defaultMaterial;
            PrimitiveGeometry geometry;
            if (!ReadGeometry(primitive, material->billboard, geometry))
                return Fail(path, std::string("glTF: unreadable primitive ") + std::to_string(p) +
                                  " of mesh " + std::to_string(m), error);
            if (geometry.indices.empty())
                continue;

            SubMeshInfo degenerate;
            if (material->billboard && geometry.billboard.empty())
            {
                SE_LOG_WARN("glTF '%s': billboard primitive without _BILLBOARD", path);
                degenerate = *material;
                degenerate.billboard = false;
                material = &degenerate;
            }
            if (cancelled(0.5f + 0.5f * static_cast<float>(emitted) / total))
                return false;
            const auto bake = [&](const std::vector<Mat4>& worlds) {
                for (const Mat4& world : worlds)
                {
                    if (cancelled(0.5f + 0.5f * static_cast<float>((std::min)(emitted, totalSubMeshes)) / total))
                        return false;
                    AppendInstance(geometry, world, *material, output);
                    ++emitted;
                }
                return true;
            };
            const Placements& placed = placements[m];
            if (!bake(placed.baked))
                return false;
            if (material->billboard)
            {
                // Billboards need bounds for every facing, which only baked copies have.
                if (!bake(placed.instanced) || !bake(placed.mirrored))
                    return false;
            }
            else
            {
                AppendInstanced(geometry, placed.instanced, false, *material, output);
                AppendInstanced(geometry, placed.mirrored, true, *material, output);
            }
        }
    }

    if (cancelled(1.0f))
        return false;
    SE_LOG_INFO("Mesh imported: '%s' — %zu sub-mesh(es)", path, output.subMeshes.size());
    return true;
}

} // namespace SE
