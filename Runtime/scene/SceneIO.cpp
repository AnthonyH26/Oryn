#include "scene/SceneIO.h"

#include "assets/JsonText.h"
#include "audio/SoundLibrary.h"
#include "scene/AssetUse.h"
#include "core/Jobs.h"
#include "game/Game.h"
#include "render/MeshLibrary.h"
#include "render/SkyLibrary.h"
#include "render/TextureLibrary.h"
#include "scene/Camera.h"
#include "scene/Materials.h"
#include "scene/Prefabs.h"
#include "scene/Scene.h"
#include "scene/SceneJson.h"
#include "ui/Font.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include <span>
#include <stdexcept>

using SceneJson::json;

namespace {

constexpr int kVersion = 6;

const char* const kBodies[] = {"static", "dynamic", "trigger"};
const char* const kLights[] = {"point", "spot", "directional"};
const char* const kModes[]  = {"fixed", "follow", "firstPerson", "thirdPerson"};

template <typename T>
void read(const json& j, const char* key, T& out) {
    const auto it = j.find(key);
    if (it != j.end()) out = it->template get<T>();
}

template <typename Enum, typename NameOf>
void readEnum(const json& j, const char* key, Enum& out, NameOf nameOf) {
    std::string name;
    read(j, key, name);
    if (name.empty()) return;
    for (int i = 0; i < static_cast<int>(Enum::Count); ++i) {
        if (name == nameOf(i)) { out = static_cast<Enum>(i); return; }
    }
    std::string known;
    for (int i = 0; i < static_cast<int>(Enum::Count); ++i) known += (i ? ", " : "") + std::string(nameOf(i));
    throw std::runtime_error("unknown " + std::string(key) + " \"" + name + "\" (expected " + known + ")");
}

// Relative to the scene file where possible, so that a project folder can be moved.
std::string relativePath(const std::string& path, const std::filesystem::path& dir) {
    if (files::ofCamera(path)) return path;
    const std::filesystem::path full = files::toPath(path);
    const std::filesystem::path rel  = full.lexically_relative(dir);  // empty on another drive
    const std::u8string         s    = (rel.empty() ? full : rel).generic_u8string();
    return std::string(s.begin(), s.end());
}

// operator/ keeps absolute paths as they are.
std::string absolutePath(const std::string& path, const std::filesystem::path& dir) {
    if (files::ofCamera(path)) return path;
    return files::normalized(files::toUtf8(dir / files::toPath(path)));
}

struct MapKey {
    const char* key;
    TextureSlot slot;
};
const char* toneMappingName(int i) {
    static const char* const kNames[] = {"neutral", "filmic", "none"};
    return kNames[i];
}

constexpr MapKey kMaps[] = {{"colorMap", TextureSlot::Color}, {"normalMap", TextureSlot::Normal}, {"metallicRoughnessMap", TextureSlot::MetallicRoughness},
                            {"occlusionMap", TextureSlot::Occlusion}, {"emissiveMap", TextureSlot::Emissive}};
const std::span<const MapKey> kLayerMaps = std::span<const MapKey>(kMaps).first(3);  // of terrains

const char* bodyName(int i) { return kBodies[i]; }
const char* lightName(int i) { return kLights[i]; }
const char* modeName(int i) { return kModes[i]; }
const char* shapeName(int i) { return primitiveName(static_cast<PrimitiveType>(i)); }

}  // namespace

json SceneJson::toJson(const glm::vec3& v) { return json::array({v.x, v.y, v.z}); }
json SceneJson::toJson(const glm::quat& q) { return json::array({q.w, q.x, q.y, q.z}); }

void SceneJson::read(const json& j, const char* key, glm::quat& out) {
    const auto it = j.find(key);
    if (it == j.end()) return;
    if (!it->is_array() || it->size() != 4) throw std::runtime_error(std::string("\"") + key + "\" must have 4 numbers");
    const glm::quat q((*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>(), (*it)[3].get<float>());
    const float     length = glm::length(q);
    if (!std::isfinite(length) || length < 1e-6f) throw std::runtime_error(std::string("\"") + key + "\" is not a rotation");
    out = std::abs(length - 1.0f) < 1e-5f ? q : q / length;
}

void SceneJson::read(const json& j, const char* key, glm::vec3& out) {
    const auto it = j.find(key);
    if (it == j.end()) return;
    if (!it->is_array() || it->size() != 3) throw std::runtime_error(std::string("\"") + key + "\" must have 3 numbers");
    glm::vec3 v;
    for (int i = 0; i < 3; ++i) v[i] = (*it)[i].get<float>();
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) throw std::runtime_error("number out of range");
    out = v;
}

void SceneJson::read(const json& j, const char* key, float& out, float min, float max) {
    float v = out;
    ::read(j, key, v);
    if (std::isfinite(v)) out = std::clamp(v, min, max);
}

namespace {

// Each component has a key, toJson() and read(). These read only what is present in the JSON.
struct Context {
    const std::filesystem::path& dir;
    std::string&                 warning;
};

template <typename C> constexpr const char* kKey = nullptr;
template <> constexpr const char* kKey<MeshRenderer>     = "mesh";
template <> constexpr const char* kKey<Surface>          = "material";
template <> constexpr const char* kKey<Light>       = "light";
template <> constexpr const char* kKey<RigidBody>        = "rigidBody";
template <> constexpr const char* kKey<Joint>            = "joint";
template <> constexpr const char* kKey<PlayerController> = "player";
template <> constexpr const char* kKey<Navigator>        = "navigator";
template <> constexpr const char* kKey<GameCamera>       = "camera";
template <> constexpr const char* kKey<Animator>         = "animation";
template <> constexpr const char* kKey<BoneAttachment>   = "attachment";
template <> constexpr const char* kKey<AudioSource>      = "sound";
template <> constexpr const char* kKey<AudioListener>    = "listener";
template <> constexpr const char* kKey<UiElement>        = "ui";
template <> constexpr const char* kKey<ParticleEmitter>  = "particles";
template <> constexpr const char* kKey<Terrain>          = "terrain";
template <> constexpr const char* kKey<Scripts>          = "scripts";
template <> constexpr const char* kKey<NetworkObject>    = "network";
template <> constexpr const char* kKey<PrefabPart>       = "prefab";
template <> constexpr const char* kKey<Area>             = "area";
template <> constexpr const char* kKey<Decal>            = "decal";
template <> constexpr const char* kKey<Tags>             = "tags";
template <> constexpr const char* kKey<Locked>           = "locked";
template <> constexpr const char* kKey<Hidden>           = "hidden";

json toJson(const Area& c, const std::filesystem::path&) { return {{"distance", c.distance}}; }
void read(const json& j, Area& c, Context&) { SceneJson::read(j, "distance", c.distance, 1.0f, 100000.0f); }

// The only one that is a list and not an object.
json toJson(const Tags& c, const std::filesystem::path&) { return c.names; }
void read(const json& j, Tags& c, Context&) {
    if (!j.is_array() || j.size() > 100) throw std::runtime_error("\"tags\" must be a list of at most 100 texts");
    c.names.clear();
    for (const json& name : j) {
        if (!name.is_string() || name.get_ref<const std::string&>().empty()) throw std::runtime_error("a tag must be a text that is not empty");
        c.add(name.get<std::string>());
    }
}
template <typename C>
void checkShape(const json& j) {
    if (!std::is_same_v<C, Tags> && !j.is_object()) throw std::runtime_error(std::string("\"") + kKey<C> + "\" must be an object, or null to remove it");
}

json toJson(const Decal& c, const std::filesystem::path&) { return {{"opacity", c.opacity}, {"angle", c.angle}, {"distance", c.distance}, {"order", c.order}, {"moving", c.moving}}; }
void read(const json& j, Decal& c, Context&) {
    SceneJson::read(j, "opacity", c.opacity, 0.0f, 1.0f);
    SceneJson::read(j, "angle", c.angle, 1.0f, 90.0f);
    SceneJson::read(j, "distance", c.distance, 0.0f, 100000.0f);
    if (const auto it = j.find("order"); it != j.end()) c.order = std::clamp(it->get<int>(), -1000, 1000);
    if (const auto it = j.find("moving"); it != j.end()) c.moving = it->get<bool>();
}

json toJson(const Locked&, const std::filesystem::path&) { return json::object(); }
void read(const json&, Locked&, Context&) {}

json toJson(const Hidden&, const std::filesystem::path&) { return json::object(); }
void read(const json&, Hidden&, Context&) {}

json toJson(const PrefabPart& c, const std::filesystem::path& dir) {
    json j = {{"part", c.part}};
    if (!c.file.empty()) j["file"] = relativePath(c.file, dir);
    if (!c.changes.empty()) j["changes"] = jsontext::parse<json>(c.changes);
    if (!c.removed.empty()) j["removed"] = c.removed;
    return j;
}

void read(const json& j, PrefabPart& c, Context& ctx) {
    std::string file;
    read(j, "file", file);
    if (!file.empty()) c.file = absolutePath(file, ctx.dir);
    read(j, "part", c.part);
    if (const auto it = j.find("changes"); it != j.end() && it->is_object()) c.changes = it->dump();
    read(j, "removed", c.removed);
}

json toJson(const BuildingBlock& b) {
    using Kind = BuildingBlock::Kind;
    json j     = {{"kind", BuildingBlock::name(b.kind)}};
    if (b.kind == Kind::Outline) j["height"] = b.size.y;
    else j["size"] = SceneJson::toJson(b.size);
    if (b.kind == Kind::Stairs) j["steps"] = b.steps;
    if (b.kind == Kind::Arch) j["thickness"] = b.thickness;
    if (b.kind == Kind::Wall) {
        j["openings"] = json::array();
        for (const BuildingBlock::Opening& o : b.openings) j["openings"].push_back({{"at", o.at}, {"bottom", o.bottom}, {"width", o.width}, {"height", o.height}});
    }
    if (b.kind == Kind::Outline) {
        j["outline"] = json::array();
        for (const glm::vec2& p : b.outline) j["outline"].push_back({p.x, p.y});
    }
    return j;
}

// Changes what is given; another kind starts anew.
void read(const json& j, BuildingBlock& b) {
    if (!j.is_object()) throw std::runtime_error("\"block\" must be an object");
    BuildingBlock::Kind kind = b.kind;
    readEnum(j, "kind", kind, [](int i) { return BuildingBlock::name(static_cast<BuildingBlock::Kind>(i)); });
    if (kind != b.kind) b = BuildingBlock::standard(kind);
    SceneJson::read(j, "size", b.size);
    read(j, "height", b.size.y);
    read(j, "steps", b.steps);
    read(j, "thickness", b.thickness);
    if (const auto it = j.find("openings"); it != j.end()) {
        b.openings.clear();
        for (const json& item : *it) {
            BuildingBlock::Opening o;
            read(item, "at", o.at);
            read(item, "bottom", o.bottom);
            read(item, "width", o.width);
            read(item, "height", o.height);
            b.openings.push_back(o);
        }
    }
    if (const auto it = j.find("outline"); it != j.end()) {
        b.outline.clear();
        for (const json& item : *it) {
            const auto p = item.get<std::vector<float>>();
            if (p.size() != 2) throw std::runtime_error("each corner of an \"outline\" is [x, z]");
            b.outline.push_back({p[0], p[1]});
        }
    }
    if (const std::string problem = b.problem(); !problem.empty()) throw std::runtime_error(problem);
}

json toJson(const MeshRenderer& c, const std::filesystem::path& dir) {
    json j = json::object();
    if (c.block) j["block"] = toJson(*c.block);
    else if (!c.modelPath.empty()) j["model"] = relativePath(c.modelPath, dir);
    else j["shape"] = primitiveName(c.shape);
    if (!c.shadows) j["shadows"] = false;
    return j;
}

void read(const json& j, MeshRenderer& c, Context& ctx) {
    read(j, "shadows", c.shadows);
    if (j.contains("shape")) {
        readEnum(j, "shape", c.shape, shapeName);
        c.setShape(c.shape);
    }
    if (const auto it = j.find("block"); it != j.end() && !it->is_null()) {
        BuildingBlock block = c.block.value_or(BuildingBlock{});
        read(*it, block);
        return c.setBlock(block);
    }
    std::string model;
    read(j, "model", model);
    if (model.empty()) return;
    std::string error;
    c.modelPath = absolutePath(model, ctx.dir);
    c.modelId   = assets::Later::now() ? -1 : MeshLibrary::load(c.modelPath, error);
    c.block.reset();
    if (!error.empty()) ctx.warning = "Model \"" + model + "\" is missing or unreadable: " + error;
}

// Only written if they are not the usual ones.
constexpr std::pair<const char*, float Surface::*> kSurfaceValues[] = {{"opacity", &Surface::opacity}, {"refraction", &Surface::refraction}, {"clarity", &Surface::clarity}, {"waves", &Surface::waves},
    {"patternAmount", &Surface::patternAmount}, {"patternSize", &Surface::patternSize}, {"patternSharpness", &Surface::patternSharpness}, {"patternRoughness", &Surface::patternRoughness},
    {"patternMetallic", &Surface::patternMetallic}, {"patternHeight", &Surface::patternHeight}, {"patternUpward", &Surface::patternUpward}, {"scatter", &Surface::scatter}, {"scatterDepth", &Surface::scatterDepth}};
constexpr std::pair<const char*, glm::vec3 Surface::*> kSurfaceColors[] = {{"patternColor", &Surface::patternColor}, {"scatterColor", &Surface::scatterColor}};
const char* patternName(int i) {
    static const char* const kNames[] = {"none", "patches", "veins", "specks"};
    return kNames[i];
}

json valuesOf(const Surface& c, const std::filesystem::path& dir) {
    json j = {{"color", SceneJson::toJson(c.color)}, {"gradient", c.gradient}, {"roughness", c.roughness}, {"metallic", c.metallic}, {"emissive", c.emissive}};
    if (c.imported) j["imported"] = true;
    for (const MapKey& m : kMaps) {
        const Surface::TextureRef& ref = textureRef(c, m.slot);
        if (!ref.path.empty()) j[m.key] = relativePath(ref.path, dir);
    }
    if (c.tiling != 1.0f) j["tiling"] = c.tiling;
    const Surface usual;
    if (c.mirror) j["mirror"] = true;
    for (const auto& [key, value] : kSurfaceValues) if (c.*value != usual.*value) j[key] = c.*value;
    for (const auto& [key, value] : kSurfaceColors) if (c.*value != usual.*value) j[key] = SceneJson::toJson(c.*value);
    if (c.pattern != usual.pattern) j["pattern"] = patternName(static_cast<int>(c.pattern));
    return j;
}

// Of a file that it shares, only its name, unless a script has changed something about this one.
json toJson(const Surface& c, const std::filesystem::path& dir) {
    if (c.file.empty()) return valuesOf(c, dir);
    json       j    = {{"file", relativePath(c.file, dir)}};
    const auto base = materials::find(c.file);
    if (!base || materials::same(c, *base)) return j;
    j.update(valuesOf(c, dir));
    for (const MapKey& m : kMaps) if (textureRef(c, m.slot).path.empty() && !textureRef(*base, m.slot).path.empty()) j[m.key] = "";
    if (c.tiling == 1.0f && base->tiling != 1.0f) j["tiling"] = 1.0f;
    if (!c.mirror && base->mirror) j["mirror"] = false;
    for (const auto& [key, value] : kSurfaceValues) if (c.*value != (*base).*value) j[key] = c.*value;
    for (const auto& [key, value] : kSurfaceColors) if (c.*value != (*base).*value) j[key] = SceneJson::toJson(c.*value);
    if (c.pattern != base->pattern) j["pattern"] = patternName(static_cast<int>(c.pattern));
    return j;
}

void read(const json& j, Surface& c, Context& ctx) {
    if (const auto it = j.find("file"); it != j.end()) {
        const std::string file = it->is_null() ? std::string() : it->get<std::string>();
        if (file.empty()) c.file.clear();  // keeps the values
        else if (const std::string path = absolutePath(file, ctx.dir); !materials::use(c, path, ctx.warning)) c.file = path;
    }
    read(j, "imported", c.imported);
    // Before the values they are multiplied with, which assigning a texture resets.
    for (const MapKey& m : kMaps) {
        const auto it = j.find(m.key);
        if (it == j.end()) continue;
        const std::string path = it->is_null() ? std::string() : it->get<std::string>();
        std::string       error;
        const bool        imported = c.imported;
        if (assignTexture(c, m.slot, path.empty() ? path : absolutePath(path, ctx.dir), error)) {
            if (j.contains("imported")) c.imported = imported;
            continue;
        }
        textureRef(c, m.slot) = {absolutePath(path, ctx.dir), -1};
        ctx.warning           = "Texture \"" + path + "\" is missing or unreadable: " + error;
    }
    SceneJson::read(j, "color", c.color);
    read(j, "gradient", c.gradient);
    SceneJson::read(j, "roughness", c.roughness, 0.0f, 1.0f);
    SceneJson::read(j, "metallic", c.metallic, 0.0f, 1.0f);
    SceneJson::read(j, "emissive", c.emissive, 0.0f, 100.0f);
    SceneJson::read(j, "tiling", c.tiling, 0.01f, 1000.0f);
    read(j, "mirror", c.mirror);
    SceneJson::read(j, "opacity", c.opacity, 0.0f, 1.0f);
    SceneJson::read(j, "refraction", c.refraction, 1.0f, 3.0f);
    SceneJson::read(j, "clarity", c.clarity, 0.0f, 10000.0f);
    SceneJson::read(j, "waves", c.waves, 0.0f, 1.0f);
    readEnum(j, "pattern", c.pattern, patternName);
    for (const auto& [key, value] : kSurfaceColors) SceneJson::read(j, key, c.*value);
    SceneJson::read(j, "patternAmount", c.patternAmount, 0.0f, 1.0f);
    SceneJson::read(j, "patternSize", c.patternSize, 0.001f, 1000.0f);
    SceneJson::read(j, "patternSharpness", c.patternSharpness, 0.0f, 1.0f);
    SceneJson::read(j, "patternRoughness", c.patternRoughness, 0.0f, 1.0f);
    SceneJson::read(j, "patternMetallic", c.patternMetallic, 0.0f, 1.0f);
    SceneJson::read(j, "patternHeight", c.patternHeight, -1.0f, 1.0f);
    SceneJson::read(j, "patternUpward", c.patternUpward, 0.0f, 1.0f);
    SceneJson::read(j, "scatter", c.scatter, 0.0f, 1.0f);
    SceneJson::read(j, "scatterDepth", c.scatterDepth, 0.0001f, 100.0f);
    if (c.imported) c.file.clear();
}

// The ground itself is in a file of its own: see saveScene().
json toJson(const Terrain& c, const std::filesystem::path& dir) {
    json j = {{"tiles", c.ground->tiles}, {"spacing", c.ground->spacing}, {"layers", json::array()}};
    for (const TerrainLayer& l : c.layers) {
        json out = {{"name", l.name}, {"color", SceneJson::toJson(l.color)}};
        for (const MapKey& m : kLayerMaps) if (const auto& ref = textureRef(l, m.slot); !ref.path.empty()) out[m.key] = relativePath(ref.path, dir);
        out["size"] = l.size, out["roughness"] = l.roughness, out["metallic"] = l.metallic, out["variation"] = l.variation;
        j["layers"].push_back(std::move(out));
    }
    j["plants"] = json::array();
    for (const TerrainPlant& p : c.plants) {
        json out = {{"name", p.name}, {"kind", TerrainPlant::kindName(p.kind)}};
        if (p.kind == TerrainPlant::Kind::Model) out["model"] = relativePath(p.modelPath, dir);
        out.update({{"layer", p.layer}, {"amount", p.amount}, {"height", p.height}, {"variation", p.variation}, {"color", SceneJson::toJson(p.color)}, {"tipColor", SceneJson::toJson(p.tipColor)}, {"maxSlope", p.maxSlope},
                    {"patches", p.patches}, {"wind", p.wind}, {"distance", p.distance}, {"trunk", p.trunk}, {"seed", p.seed}});
        j["plants"].push_back(std::move(out));
    }
    return j;
}

void read(const json& j, Terrain& c, Context& ctx) {
    std::string file;
    read(j, "data", file);
    if (!file.empty()) {
        try {
            const size_t part    = j.value("part", size_t{0});
            const auto   grounds = terrain::load(absolutePath(file, ctx.dir));
            if (part >= grounds.size()) throw std::runtime_error("it has no terrain " + std::to_string(part));
            c.ground = grounds[part];
        } catch (const std::exception& e) {
            ctx.warning = "The terrain \"" + file + "\" is missing or unreadable, so the ground is flat: " + e.what();
        }
    }
    int   tiles   = c.ground->tiles;
    float spacing = c.ground->spacing;
    read(j, "tiles", tiles);
    read(j, "spacing", spacing);
    c.ground = terrain::resized(c.ground, tiles, spacing);  // the same if nothing changes
    if (const auto list = j.find("plants"); list != j.end()) {
        if (!list->is_array() || list->size() > Terrain::kMostPlants) throw std::runtime_error("a terrain has at most " + std::to_string(Terrain::kMostPlants) + " kinds of plants");
        // Those that stay keep what isn't given.
        std::vector<TerrainPlant> plants;
        for (const json& in : *list) {
            const std::string name = in.value("name", std::string());
            const auto        old  = std::find_if(c.plants.begin(), c.plants.end(), [&](const TerrainPlant& p) { return !name.empty() && p.name == name; });
            TerrainPlant      p    = old != c.plants.end() ? *old : TerrainPlant{};
            const std::string kind = in.value("kind", std::string(TerrainPlant::kindName(p.kind)));
            int               k    = 0;
            while (k < static_cast<int>(TerrainPlant::Kind::Count) && kind != TerrainPlant::kindName(static_cast<TerrainPlant::Kind>(k))) ++k;
            if (k == static_cast<int>(TerrainPlant::Kind::Count)) throw std::runtime_error("unknown kind of plant \"" + kind + "\" (expected grass, tree, conifer, bush, rock or model)");
            if (old == c.plants.end() || static_cast<int>(p.kind) != k) p.setKind(static_cast<TerrainPlant::Kind>(k));
            if (!name.empty()) p.name = name;
            if (const auto m = in.find("model"); m != in.end() && !m->is_null() && !m->get<std::string>().empty()) {
                p.modelPath = absolutePath(m->get<std::string>(), ctx.dir);
                std::string error;
                p.modelId = assets::Later::now() ? -1 : MeshLibrary::load(p.modelPath, error);
                if (!error.empty()) ctx.warning = "Model \"" + m->get<std::string>() + "\" is missing or unreadable: " + error;
            }
            if (p.kind == TerrainPlant::Kind::Model && p.modelPath.empty()) throw std::runtime_error("a plant of the kind \"model\" needs a \"model\"");
            read(in, "layer", p.layer);
            SceneJson::read(in, "amount", p.amount, 0.0f, 10000.0f);
            SceneJson::read(in, "height", p.height, 0.0f, 200.0f);
            SceneJson::read(in, "variation", p.variation, 0.0f, 0.95f);
            SceneJson::read(in, "color", p.color);
            SceneJson::read(in, "tipColor", p.tipColor);
            SceneJson::read(in, "maxSlope", p.maxSlope, 0.0f, 90.0f);
            SceneJson::read(in, "patches", p.patches, 0.0f, 1.0f);
            SceneJson::read(in, "wind", p.wind, 0.0f, 10.0f);
            SceneJson::read(in, "distance", p.distance, 1.0f, 10000.0f);
            SceneJson::read(in, "trunk", p.trunk, 0.0f, 50.0f);
            int seed = static_cast<int>(p.seed);
            read(in, "seed", seed);
            p.seed = static_cast<uint32_t>(std::max(seed, 0));
            plants.push_back(std::move(p));
        }
        c.plants = std::move(plants);
    }
    const auto list = j.find("layers");
    if (list == j.end()) return;
    if (!list->is_array() || list->empty() || list->size() > TerrainData::kLayers) throw std::runtime_error("a terrain has 1 to " + std::to_string(TerrainData::kLayers) + " layers");
    // Those that stay keep what isn't given.
    std::vector<TerrainLayer> layers;
    for (const json& in : *list) {
        const std::string name = in.value("name", "Layer " + std::to_string(layers.size() + 1));
        const auto        old  = std::find_if(c.layers.begin(), c.layers.end(), [&](const TerrainLayer& l) { return l.name == name; });
        TerrainLayer      l    = old != c.layers.end() ? *old : TerrainLayer{};
        l.name = name;
        for (const MapKey& m : kLayerMaps) {
            const auto it = in.find(m.key);
            if (it == in.end()) continue;
            const std::string path = it->is_null() ? std::string() : it->get<std::string>();
            std::string       error;
            if (assignTexture(l, m.slot, path.empty() ? path : absolutePath(path, ctx.dir), error)) continue;
            const_cast<Surface::TextureRef&>(textureRef(l, m.slot)) = {absolutePath(path, ctx.dir), -1};
            ctx.warning = "Texture \"" + path + "\" is missing or unreadable: " + error;
        }
        SceneJson::read(in, "color", l.color);
        SceneJson::read(in, "size", l.size, 0.05f, 1000.0f);
        SceneJson::read(in, "roughness", l.roughness, 0.0f, 1.0f);
        SceneJson::read(in, "metallic", l.metallic, 0.0f, 1.0f);
        SceneJson::read(in, "variation", l.variation, 0.0f, 1.0f);
        layers.push_back(std::move(l));
    }
    c.layers = std::move(layers);
}

json toJson(const Light& c, const std::filesystem::path&) {
    json j = {{"type", lightName(static_cast<int>(c.type))}, {"color", SceneJson::toJson(c.color)}, {"intensity", c.intensity}};
    if (c.type != Light::Type::Directional) j["range"] = c.range;
    if (c.type == Light::Type::Spot) {
        j["angle"]    = c.angle;
        j["softness"] = c.softness;
    }
    j["shadows"] = c.shadows;
    j["size"]    = c.size;
    return j;
}

void read(const json& j, Light& c, Context&) {
    readEnum(j, "type", c.type, lightName);
    SceneJson::read(j, "angle", c.angle, 1.0f, 170.0f);
    SceneJson::read(j, "softness", c.softness, 0.0f, 1.0f);
    read(j, "shadows", c.shadows);
    SceneJson::read(j, "size", c.size, 0.0f, 20.0f);
    SceneJson::read(j, "color", c.color);
    SceneJson::read(j, "intensity", c.intensity, 0.0f, 1000.0f);
    SceneJson::read(j, "range", c.range, 0.1f, 1000.0f);
}

const char* const kBodyShapes[] = {"mesh", "box", "sphere", "capsule", "cylinder", "hull"};
const char* const kAxes[]   = {"x", "y", "z"};
const char*       bodyShapeName(int i) { return kBodyShapes[i]; }

json toJson(const RigidBody& c, const std::filesystem::path&) {
    json j = {{"type", bodyName(static_cast<int>(c.type))}, {"mass", c.mass}, {"friction", c.friction}, {"bounciness", c.bounciness}};
    if (c.layer != "Default") j["layer"] = c.layer;
    if (c.shape != RigidBody::Shape::Mesh) {
        j["shape"]       = bodyShapeName(static_cast<int>(c.shape));
        j["shapeSize"]   = SceneJson::toJson(c.shapeSize);
        j["shapeOffset"] = SceneJson::toJson(c.shapeOffset);
        if (c.shape == RigidBody::Shape::Capsule || c.shape == RigidBody::Shape::Cylinder) j["shapeAxis"] = kAxes[std::clamp(c.shapeAxis, 0, 2)];
    }
    for (const auto& [key, locks] : {std::pair{"lockMove", &c.lockMove}, {"lockTurn", &c.lockTurn}}) {
        std::string axes;
        for (int i = 0; i < 3; ++i) if ((*locks)[i]) axes += kAxes[i];
        if (!axes.empty()) j[key] = axes;
    }
    return j;
}

void read(const json& j, RigidBody& c, Context&) {
    readEnum(j, "type", c.type, bodyName);
    SceneJson::read(j, "mass", c.mass, 0.01f, 100000.0f);
    SceneJson::read(j, "friction", c.friction, 0.0f, 2.0f);
    SceneJson::read(j, "bounciness", c.bounciness, 0.0f, 1.0f);
    read(j, "layer", c.layer);
    readEnum(j, "shape", c.shape, bodyShapeName);
    SceneJson::read(j, "shapeSize", c.shapeSize);
    SceneJson::read(j, "shapeOffset", c.shapeOffset);
    c.shapeSize   = glm::clamp(c.shapeSize, glm::vec3(0.001f), glm::vec3(1000.0f));
    c.shapeOffset = glm::clamp(c.shapeOffset, glm::vec3(-1000.0f), glm::vec3(1000.0f));
    if (std::string axis; read(j, "shapeAxis", axis), !axis.empty()) {
        const size_t i = std::string("xyz").find(axis);
        if (axis.size() != 1 || i == std::string::npos) throw std::runtime_error("shapeAxis must be x, y or z");
        c.shapeAxis = static_cast<int>(i);
    }
    for (const auto& [key, locks] : {std::pair{"lockMove", &c.lockMove}, {"lockTurn", &c.lockTurn}}) {
        if (!j.contains(key)) continue;
        std::string axes;
        if (!j.at(key).is_null()) read(j, key, axes);
        if (axes.find_first_not_of("xyz") != std::string::npos) throw std::runtime_error(std::string(key) + " must be made of the letters x, y and z, such as \"xz\", or \"\"");
        for (int i = 0; i < 3; ++i) (*locks)[i] = axes.find("xyz"[i]) != std::string::npos;
    }
}

const char* const kJoints[] = {"fixed", "hinge", "slider", "ball", "spring"};
const char* const kMotors[] = {"off", "speed", "position"};
const char*       jointName(int i) { return kJoints[i]; }
const char*       motorName(int i) { return kMotors[i]; }

json toJson(const Joint& c, const std::filesystem::path&) {
    using Type      = Joint::Type;
    json       j    = {{"type", jointName(static_cast<int>(c.type))}, {"target", c.target ? json(c.target) : json()}, {"anchor", SceneJson::toJson(c.anchor)}};
    const bool axis = c.type == Type::Hinge || c.type == Type::Slider;
    if (axis) {
        j["axis"]    = SceneJson::toJson(c.axis);
        j["limited"] = c.limited;
        if (c.limited) j["min"] = c.min, j["max"] = c.max;
        j["motor"] = motorName(static_cast<int>(c.motor));
        if (c.motor == Joint::Motor::Speed) j["speed"] = c.speed;
        if (c.motor == Joint::Motor::Position) j["goal"] = c.goal;
        if (c.motor != Joint::Motor::Off) j["force"] = c.force;
        j["friction"] = c.friction;
    }
    if (c.type == Type::Spring) j["targetAnchor"] = SceneJson::toJson(c.targetAnchor), j["length"] = c.length;
    if (c.type == Type::Spring || (axis && c.motor == Joint::Motor::Position)) j["stiffness"] = c.stiffness, j["damping"] = c.damping;
    j["breakForce"] = c.breakForce;
    j["collide"]    = c.collide;
    return j;
}

void read(const json& j, Joint& c, Context&) {
    readEnum(j, "type", c.type, jointName);
    if (const auto it = j.find("target"); it != j.end()) c.target = it->is_null() ? 0 : it->get<EntityId>();
    SceneJson::read(j, "anchor", c.anchor);
    SceneJson::read(j, "axis", c.axis);
    if (glm::length(c.axis) < 1e-6f) throw std::runtime_error("\"axis\" needs a direction");
    read(j, "limited", c.limited);
    if ((j.contains("min") || j.contains("max")) && !j.contains("limited")) c.limited = true;
    SceneJson::read(j, "min", c.min, -100000.0f, 0.0f);
    SceneJson::read(j, "max", c.max, 0.0f, 100000.0f);
    readEnum(j, "motor", c.motor, motorName);
    SceneJson::read(j, "speed", c.speed, -100000.0f, 100000.0f);
    SceneJson::read(j, "goal", c.goal, -100000.0f, 100000.0f);
    SceneJson::read(j, "force", c.force, 0.0f, 1e9f);
    SceneJson::read(j, "friction", c.friction, 0.0f, 1e9f);
    SceneJson::read(j, "stiffness", c.stiffness, 0.0f, 30.0f);
    SceneJson::read(j, "damping", c.damping, 0.0f, 10.0f);
    SceneJson::read(j, "targetAnchor", c.targetAnchor);
    SceneJson::read(j, "length", c.length, 0.0f, 100000.0f);
    SceneJson::read(j, "breakForce", c.breakForce, 0.0f, 1e9f);
    read(j, "collide", c.collide);
}

const char* const kSettingKinds[] = {"toggle", "number", "choice", "keys"};
const char*       settingKindName(int i) { return kSettingKinds[i]; }

const char* const kUiKinds[] = {"panel", "text", "image", "button", "slider", "toggle", "bar", "field"};
const char* const kLayouts[] = {"free", "column", "row"};
const char* const kAligns[]  = {"left", "center", "right"};
const char*       uiKindName(int i) { return kUiKinds[i]; }
const char*       layoutName(int i) { return kLayouts[i]; }
const char*       alignName(int i) { return kAligns[i]; }

json toJson(const glm::vec2& v) { return json::array({v.x, v.y}); }
void read(const json& j, const char* key, glm::vec2& out, float min, float max) {
    const auto it = j.find(key);
    if (it == j.end()) return;
    if (!it->is_array() || it->size() != 2) throw std::runtime_error(std::string("\"") + key + "\" must have 2 numbers");
    const glm::vec2 v((*it)[0].get<float>(), (*it)[1].get<float>());
    if (!std::isfinite(v.x) || !std::isfinite(v.y)) throw std::runtime_error("number out of range");
    out = glm::clamp(v, glm::vec2(min), glm::vec2(max));
}

json toJson(const UiElement& c, const std::filesystem::path& dir) {
    using Kind = UiElement::Kind;
    json j = {{"kind", uiKindName(static_cast<int>(c.kind))}, {"visible", c.visible}, {"enabled", c.enabled}, {"order", c.order}, {"anchor", toJson(c.anchor)}, {"offset", toJson(c.offset)},
              {"size", toJson(c.size)}, {"stretch", toJson(c.stretch)}, {"layout", layoutName(static_cast<int>(c.layout))}, {"gap", c.gap}, {"padding", c.padding},
              {"color", SceneJson::toJson(c.color)}, {"opacity", c.opacity}, {"radius", c.radius}};
    if (c.kind == Kind::Picture || !c.image.empty()) j["image"] = c.image.empty() ? "" : relativePath(c.image, dir);
    j["text"]      = c.text;
    j["textColor"] = SceneJson::toJson(c.textColor);
    j["fontSize"]  = c.fontSize;
    if (!c.font.empty()) j["font"] = relativePath(c.font, dir);
    if (c.kind == Kind::Panel) j["scroll"] = c.scroll;
    if (c.scroll) j["scrolled"] = c.scrolled;
    j["align"]     = alignName(static_cast<int>(c.align));
    if (c.kind == Kind::Slider || c.kind == Kind::Bar || c.kind == Kind::Toggle) {
        j["value"]     = c.value;
        j["fillColor"] = SceneJson::toJson(c.fillColor);
        if (c.kind != Kind::Toggle) j["min"] = c.min, j["max"] = c.max;
        if (c.kind == Kind::Slider) j["step"] = c.step;
    }
    if (!c.setting.empty()) j["setting"] = c.setting;
    return j;
}

void read(const json& j, UiElement& c, Context& ctx) {
    UiElement::Kind kind = c.kind;
    readEnum(j, "kind", kind, uiKindName);
    if (kind != c.kind) c.setKind(kind);
    read(j, "visible", c.visible);
    read(j, "enabled", c.enabled);
    read(j, "order", c.order);
    read(j, "anchor", c.anchor, -10.0f, 10.0f);
    read(j, "offset", c.offset, -100000.0f, 100000.0f);
    read(j, "size", c.size, 0.0f, 100000.0f);
    read(j, "stretch", c.stretch, 0.0f, 100.0f);
    readEnum(j, "layout", c.layout, layoutName);
    SceneJson::read(j, "gap", c.gap, -10000.0f, 10000.0f);
    SceneJson::read(j, "padding", c.padding, 0.0f, 10000.0f);
    SceneJson::read(j, "color", c.color);
    SceneJson::read(j, "opacity", c.opacity, 0.0f, 1.0f);
    SceneJson::read(j, "radius", c.radius, 0.0f, 10000.0f);
    read(j, "text", c.text);
    SceneJson::read(j, "textColor", c.textColor);
    SceneJson::read(j, "fontSize", c.fontSize, 1.0f, 1000.0f);
    readEnum(j, "align", c.align, alignName);
    read(j, "scroll", c.scroll);
    SceneJson::read(j, "scrolled", c.scrolled, 0.0f, 1e9f);
    if (j.contains("font")) {
        std::string path, error;
        read(j, "font", path);
        c.font   = path.empty() ? "" : absolutePath(path, ctx.dir);
        c.fontId = assets::Later::now() ? 0 : font::load(c.font, error);
        if (!error.empty()) ctx.warning = "Font \"" + path + "\" is missing or unreadable: " + error;
    }
    if (j.contains("image")) {
        std::string path, error;
        read(j, "image", path);
        c.image   = path.empty() ? "" : absolutePath(path, ctx.dir);
        c.imageId = path.empty() || assets::Later::now() ? -1 : TextureLibrary::load(c.image, true, error);
        if (!error.empty()) ctx.warning = "Image \"" + path + "\" is missing or unreadable: " + error;
    }
    SceneJson::read(j, "min", c.min, -1e9f, 1e9f);
    SceneJson::read(j, "max", c.max, -1e9f, 1e9f);
    if (const auto it = j.find("value"); it != j.end() && it->is_boolean()) c.value = it->get<bool>() ? 1.0f : 0.0f;
    else SceneJson::read(j, "value", c.value, -1e9f, 1e9f);
    SceneJson::read(j, "step", c.step, 0.0f, 1e9f);
    SceneJson::read(j, "fillColor", c.fillColor);
    read(j, "setting", c.setting);
}

const char* const kEffects[] = {"fire", "smoke", "sparks"};
const char*       effectName(int i) { return kEffects[i]; }
const char* const kHits[] = {"nothing", "bounce", "stick", "vanish"};
const char*       hitName(int i) { return kHits[i]; }

json toJson(const ParticleEmitter& c, const std::filesystem::path& dir) {
    return {{"effect", effectName(static_cast<int>(c.effect))}, {"active", c.active}, {"rate", c.rate}, {"burst", c.burst}, {"duration", c.duration}, {"warm", c.warm},
            {"lifetime", c.lifetime}, {"variation", c.variation}, {"area", SceneJson::toJson(c.area)}, {"speed", c.speed}, {"spread", c.spread}, {"gravity", c.gravity},
            {"drag", c.drag}, {"turbulence", c.turbulence}, {"hit", hitName(static_cast<int>(c.hit))}, {"bounce", c.bounce}, {"size", c.size}, {"endSize", c.endSize}, {"stretch", c.stretch}, {"spin", c.spin},
            {"color", SceneJson::toJson(c.color)}, {"endColor", SceneJson::toJson(c.endColor)}, {"opacity", c.opacity}, {"fadeIn", c.fadeIn}, {"brightness", c.brightness},
            {"additive", c.additive}, {"lit", c.lit}, {"detail", c.detail}, {"attached", c.attached}, {"texture", c.texture.empty() ? "" : relativePath(c.texture, dir)}};
}

void read(const json& j, ParticleEmitter& c, Context& ctx) {
    ParticleEmitter::Effect effect = c.effect;
    readEnum(j, "effect", effect, effectName);
    if (effect != c.effect) c.setEffect(effect);
    read(j, "active", c.active);
    SceneJson::read(j, "rate", c.rate, 0.0f, 100000.0f);
    read(j, "burst", c.burst);
    c.burst = std::clamp(c.burst, 0, 100000);
    SceneJson::read(j, "duration", c.duration, 0.0f, 1e6f);
    read(j, "warm", c.warm);
    SceneJson::read(j, "lifetime", c.lifetime, 0.02f, 120.0f);
    SceneJson::read(j, "variation", c.variation, 0.0f, 1.0f);
    SceneJson::read(j, "area", c.area);
    c.area = glm::clamp(c.area, glm::vec3(0.0f), glm::vec3(10000.0f));
    SceneJson::read(j, "speed", c.speed, 0.0f, 1000.0f);
    SceneJson::read(j, "spread", c.spread, 0.0f, 360.0f);
    SceneJson::read(j, "gravity", c.gravity, -100.0f, 100.0f);
    SceneJson::read(j, "drag", c.drag, 0.0f, 100.0f);
    SceneJson::read(j, "turbulence", c.turbulence, 0.0f, 1000.0f);
    readEnum(j, "hit", c.hit, hitName);
    SceneJson::read(j, "bounce", c.bounce, 0.0f, 1.0f);
    SceneJson::read(j, "size", c.size, 0.0f, 1000.0f);
    SceneJson::read(j, "endSize", c.endSize, 0.0f, 1000.0f);
    SceneJson::read(j, "stretch", c.stretch, 0.0f, 10.0f);
    SceneJson::read(j, "spin", c.spin, 0.0f, 10000.0f);
    SceneJson::read(j, "color", c.color);
    SceneJson::read(j, "endColor", c.endColor);
    SceneJson::read(j, "opacity", c.opacity, 0.0f, 1.0f);
    SceneJson::read(j, "fadeIn", c.fadeIn, 0.0f, 1.0f);
    SceneJson::read(j, "brightness", c.brightness, 0.0f, 1000.0f);
    read(j, "additive", c.additive);
    read(j, "lit", c.lit);
    SceneJson::read(j, "detail", c.detail, 0.0f, 1.0f);
    read(j, "attached", c.attached);
    if (j.contains("texture")) {
        std::string path, error;
        read(j, "texture", path);
        c.texture   = path.empty() ? "" : absolutePath(path, ctx.dir);
        c.textureId = path.empty() || assets::Later::now() ? -1 : TextureLibrary::load(c.texture, true, error);
        if (!error.empty()) ctx.warning = "Image \"" + path + "\" is missing or unreadable: " + error;
    }
}

json toJson(const PlayerController& c, const std::filesystem::path&) {
    return {{"moveSpeed", c.moveSpeed},     {"sprintSpeed", c.sprintSpeed},   {"walkSpeed", c.walkSpeed},   {"crouchSpeed", c.crouchSpeed},
            {"acceleration", c.acceleration}, {"airControl", c.airControl},     {"jumpHeight", c.jumpHeight}, {"jumpBuffer", c.jumpBuffer},
            {"coyoteTime", c.coyoteTime},   {"crouchHeight", c.crouchHeight}, {"stepHeight", c.stepHeight}, {"maxSlope", c.maxSlope},
            {"pushForce", c.pushForce},     {"turnSpeed", c.turnSpeed}};
}

void read(const json& j, PlayerController& c, Context&) {
    SceneJson::read(j, "moveSpeed", c.moveSpeed, 0.0f, 100.0f);
    SceneJson::read(j, "sprintSpeed", c.sprintSpeed, 0.0f, 100.0f);
    SceneJson::read(j, "walkSpeed", c.walkSpeed, 0.0f, 100.0f);
    SceneJson::read(j, "crouchSpeed", c.crouchSpeed, 0.0f, 100.0f);
    SceneJson::read(j, "acceleration", c.acceleration, 0.1f, 10000.0f);
    SceneJson::read(j, "airControl", c.airControl, 0.0f, 1.0f);
    SceneJson::read(j, "jumpHeight", c.jumpHeight, 0.0f, 100.0f);
    SceneJson::read(j, "jumpBuffer", c.jumpBuffer, 0.0f, 1.0f);
    SceneJson::read(j, "coyoteTime", c.coyoteTime, 0.0f, 1.0f);
    SceneJson::read(j, "crouchHeight", c.crouchHeight, 0.2f, 1.0f);
    SceneJson::read(j, "stepHeight", c.stepHeight, 0.0f, 10.0f);
    SceneJson::read(j, "maxSlope", c.maxSlope, 0.0f, 89.0f);
    SceneJson::read(j, "pushForce", c.pushForce, 0.0f, 1000000.0f);
    SceneJson::read(j, "turnSpeed", c.turnSpeed, 0.0f, 100000.0f);
}

json toJson(const Navigator& c, const std::filesystem::path&) {
    return {{"speed", c.speed}, {"acceleration", c.acceleration}, {"turnSpeed", c.turnSpeed}, {"stopDistance", c.stopDistance},
            {"target", c.target ? json(c.target) : json()}, {"avoid", c.avoid}};
}

void read(const json& j, Navigator& c, Context&) {
    SceneJson::read(j, "speed", c.speed, 0.0f, 100.0f);
    SceneJson::read(j, "acceleration", c.acceleration, 0.1f, 10000.0f);
    SceneJson::read(j, "turnSpeed", c.turnSpeed, 0.0f, 100000.0f);
    SceneJson::read(j, "stopDistance", c.stopDistance, 0.0f, 1000.0f);
    if (const auto it = j.find("target"); it != j.end()) c.target = it->is_null() ? 0 : it->get<EntityId>();
    read(j, "avoid", c.avoid);
}

json toJson(const GameCamera& c, const std::filesystem::path&) {
    using Mode = GameCamera::Mode;
    json j     = {{"mode", modeName(static_cast<int>(c.mode))}};
    if (c.target) j["target"] = c.target;
    if (c.mode != Mode::Fixed) j["offset"] = SceneJson::toJson(c.offset);
    if (c.mode == Mode::ThirdPerson) j["distance"] = c.distance, j["avoidWalls"] = c.avoidWalls, j["focus"] = c.focus ? json(c.focus) : json();
    if (c.mode == Mode::ThirdPerson || c.mode == Mode::FirstPerson) {
        j["sensitivity"] = c.sensitivity;
        j["invertX"]     = c.invertX;
        j["invertY"]     = c.invertY;
    }
    j["fov"]  = c.fov;
    j["near"] = c.nearPlane;
    j["far"]  = c.farPlane;
    j["orthographic"] = c.orthographic;
    j["picture"]      = c.picture;
    if (!c.picture.empty()) j["pictureWidth"] = c.pictureWidth, j["pictureHeight"] = c.pictureHeight, j["pictureRate"] = c.pictureRate;
    j["automatic"] = c.automatic;
    j["startTime"] = c.startTime;
    j["duration"]  = c.duration;
    j["blend"]     = c.blend;
    return j;
}

void read(const json& j, GameCamera& c, Context&) {
    GameCamera::Mode mode = c.mode;
    readEnum(j, "mode", mode, modeName);
    if (mode != c.mode) c.setMode(mode);
    if (const auto it = j.find("target"); it != j.end()) c.target = it->is_null() ? 0 : it->get<EntityId>();
    SceneJson::read(j, "offset", c.offset);
    SceneJson::read(j, "distance", c.distance, 0.1f, 1000.0f);
    SceneJson::read(j, "fov", c.fov, 1.0f, 170.0f);
    SceneJson::read(j, "near", c.nearPlane, 0.001f, 100.0f);
    SceneJson::read(j, "far", c.farPlane, 0.1f, 100000.0f);
    SceneJson::read(j, "orthographic", c.orthographic, 0.0f, 100000.0f);
    read(j, "picture", c.picture);
    if (c.picture.starts_with(files::kCamera)) c.picture.erase(0, std::strlen(files::kCamera));
    if (const auto it = j.find("pictureWidth"); it != j.end()) c.pictureWidth = std::clamp(it->get<int>(), 16, 4096);
    if (const auto it = j.find("pictureHeight"); it != j.end()) c.pictureHeight = std::clamp(it->get<int>(), 16, 4096);
    SceneJson::read(j, "pictureRate", c.pictureRate, 0.0f, 1000.0f);
    SceneJson::read(j, "sensitivity", c.sensitivity, 0.01f, 100.0f);
    read(j, "invertX", c.invertX);
    read(j, "invertY", c.invertY);
    read(j, "avoidWalls", c.avoidWalls);
    if (const auto it = j.find("focus"); it != j.end()) c.focus = it->is_null() ? 0 : it->get<EntityId>();
    read(j, "automatic", c.automatic);
    SceneJson::read(j, "startTime", c.startTime, 0.0f, 100000.0f);
    SceneJson::read(j, "duration", c.duration, 0.0f, 100000.0f);
    SceneJson::read(j, "blend", c.blend, 0.0f, 1000.0f);
}

const char* const kParameters[] = {"number", "bool", "trigger"};
const char* const kIk[]         = {"reach", "look", "ground"};
const char*       parameterName(int i) { return kParameters[i]; }
const char*       ikName(int i) { return kIk[i]; }

const char* const kSoundStarts[] = {"game", "collision", "enter", "animation", "code"};
const char*       soundStartName(int i) { return kSoundStarts[i]; }

json toJson(const AudioSource& c, const std::filesystem::path& dir) {
    json j = {{"file", c.path.empty() ? std::string() : relativePath(c.path, dir)}, {"start", soundStartName(static_cast<int>(c.start))}};
    if (!c.event.empty()) j["event"] = c.event;
    j["volume"]  = c.volume;
    j["pitch"]   = c.pitch;
    j["loop"]    = c.loop;
    j["group"]   = c.group;
    j["spatial"] = c.spatial;
    if (c.spatial) j["fullDistance"] = c.fullDistance, j["range"] = c.range;
    return j;
}

void read(const json& j, AudioSource& c, Context& ctx) {
    if (const auto it = j.find("file"); it != j.end()) {
        const std::string file = it->is_null() ? std::string() : it->get<std::string>();
        std::string       error;
        c.path    = file.empty() ? file : absolutePath(file, ctx.dir);
        c.soundId = file.empty() || assets::Later::now() ? -1 : SoundLibrary::load(c.path, error);
        if (!error.empty()) ctx.warning = "Sound \"" + file + "\" is missing or unreadable: " + error;
    }
    readEnum(j, "start", c.start, soundStartName);
    read(j, "event", c.event);
    read(j, "loop", c.loop);
    read(j, "group", c.group);
    read(j, "spatial", c.spatial);
    SceneJson::read(j, "volume", c.volume, 0.0f, 10.0f);
    SceneJson::read(j, "pitch", c.pitch, 0.05f, 10.0f);
    SceneJson::read(j, "fullDistance", c.fullDistance, 0.01f, 10000.0f);
    SceneJson::read(j, "range", c.range, 0.1f, 100000.0f);
}

json toJson(const AudioListener&, const std::filesystem::path&) { return json::object(); }
void read(const json&, AudioListener&, Context&) {}

json toJson(const Scripts& c, const std::filesystem::path& dir) {
    json files = json::array();
    for (const ScriptFile& f : c.files) {
        json j = {{"file", f.path.empty() ? std::string() : relativePath(f.path, dir)}};
        for (const auto& [name, value] : f.values) j["values"][name] = SceneJson::toJson(value);
        files.push_back(std::move(j));
    }
    return {{"files", std::move(files)}};
}

void read(const json& j, Scripts& c, Context& ctx) {
    const auto files = j.find("files");
    if (files == j.end()) return;
    if (!files->is_array() || files->size() > 100) throw std::runtime_error("\"files\" must be a list of at most 100 scripts");
    c.files.clear();
    for (const json& item : *files) {
        const std::string file = item.is_string() ? item.get<std::string>() : item.at("file").get<std::string>();  // short form
        ScriptFile        f;
        std::error_code   ec;
        if (!file.empty()) f.path = absolutePath(file, ctx.dir);
        if (!file.empty() && files::extension(f.path) != ".py" && files::extension(f.path) != ".graph") throw std::runtime_error("\"" + file + "\" is not a .py or .graph file");
        if (!file.empty() && !std::filesystem::exists(files::toPath(f.path), ec)) ctx.warning = "Script \"" + file + "\" is missing";
        if (item.is_object() && item.contains("values")) for (const auto& [name, value] : item["values"].items()) SceneJson::read(value, f.values[name]);
        if (std::any_of(c.files.begin(), c.files.end(), [&](const ScriptFile& other) { return other.path == f.path; })) throw std::runtime_error("\"" + file + "\" is there twice");
        c.files.push_back(std::move(f));
    }
}

json toJson(const NetworkObject& c, const std::filesystem::path&) {
    json j = {{"movement", c.movement}, {"animation", c.animation}};
    if (c.owner) j["owner"] = c.owner;
    if (c.stays) j["stays"] = true;
    return j;
}
void read(const json& j, NetworkObject& c, Context&) {
    read(j, "movement", c.movement);
    read(j, "animation", c.animation);
    read(j, "stays", c.stays);
    if (const auto it = j.find("owner"); it != j.end()) c.owner = it->is_null() ? 0 : it->get<uint32_t>();
}

json toJson(const BoneAttachment& c, const std::filesystem::path&) { return {{"bone", c.bone}}; }
void read(const json& j, BoneAttachment& c, Context&) { read(j, "bone", c.bone); }

json toJson(const Animator& c, const std::filesystem::path& dir) {
    json j = json::object();
    if (c.simple()) {  // the short form
        const AnimationState& s = c.layers[0].states[0];
        j["clip"]               = s.clip;
        if (s.speed != 1.0f) j["speed"] = s.speed;
        if (!s.loop) j["loop"] = false;
    } else {
        for (const AnimationParameter& p : c.parameters) {
            json& out = j["parameters"].emplace_back(json{{"name", p.name}, {"kind", kParameters[static_cast<int>(p.kind)]}, {"value", p.value}});
            if (!p.source.empty()) out["source"] = p.source;
        }
        j["layers"] = json::array();
        for (const AnimationLayer& l : c.layers) {
            json layer = json::object();
            if (!l.name.empty()) layer["name"] = l.name;
            if (l.weight != 1.0f) layer["weight"] = l.weight;
            if (!l.bone.empty()) layer["bone"] = l.bone;
            layer["states"] = json::array();
            for (const AnimationState& s : l.states) {
                json state = {{"name", s.name}};
                if (s.points.empty()) state["clip"] = s.clip;
                if (s.speed != 1.0f) state["speed"] = s.speed;
                if (!s.loop) state["loop"] = false;
                if (s.place) state["place"] = {s.place->x, s.place->y};
                if (!s.points.empty()) {
                    json& blend = state["blend"];
                    blend["x"]  = s.blendX;
                    if (!s.blendY.empty()) blend["y"] = s.blendY;
                    for (const auto& p : s.points) blend["points"].push_back({{"clip", p.clip}, {"at", s.blendY.empty() ? json::array({p.at.x}) : json::array({p.at.x, p.at.y})}});
                }
                layer["states"].push_back(std::move(state));
            }
            for (const AnimationTransition& t : l.transitions) {
                json transition = json::object();
                if (!t.from.empty()) transition["from"] = t.from;
                transition["to"]   = t.to;
                transition["fade"] = t.fade;
                if (t.exit >= 0.0f) transition["exit"] = t.exit;
                for (const AnimationCondition& w : t.when) {
                    json condition = {{"parameter", w.parameter}};
                    if (w.test == AnimationCondition::Test::Above) condition["above"] = w.value;
                    else if (w.test == AnimationCondition::Test::Below) condition["below"] = w.value;
                    else condition["is"] = w.value != 0.0f;
                    transition["when"].push_back(std::move(condition));
                }
                layer["transitions"].push_back(std::move(transition));
            }
            j["layers"].push_back(std::move(layer));
        }
    }
    for (const AnimationMark& m : c.marks) j["events"].push_back({{"clip", m.clip}, {"time", m.time}, {"name", m.name}});
    for (const AnimationIk& ik : c.ik) {
        json& out = j["ik"].emplace_back(json{{"kind", kIk[static_cast<int>(ik.kind)]}, {"bone", ik.bone}});
        if (ik.target) out["target"] = ik.target;
        if (ik.weight != 1.0f) out["weight"] = ik.weight;
    }
    for (const MorphWeight& m : c.morphs) j["morphs"][m.name] = m.weight;
    for (const std::string& f : c.clipFiles) j["clipFiles"].push_back(relativePath(f, dir));
    if (c.rootMotion) j["rootMotion"] = true;
    return j;
}

// Calls f(item) for each object of a list, if it is there; returns whether it was.
template <typename F>
bool readList(const json& j, const char* key, F&& f) {
    const auto it = j.find(key);
    if (it == j.end()) return false;
    if (!it->is_array() || it->size() > 1000) throw std::runtime_error(std::string("\"") + key + "\" must be a list of at most 1000 items");
    for (const json& item : *it) {
        if (!item.is_object()) throw std::runtime_error(std::string("\"") + key + "\" must contain objects");
        f(item);
    }
    return true;
}

// Lists that are given replace the old ones.
void read(const json& j, Animator& c, Context& ctx) {
    read(j, "rootMotion", c.rootMotion);
    if (const auto files = j.find("clipFiles"); files != j.end()) {
        if (!files->is_array() || files->size() > 100) throw std::runtime_error("\"clipFiles\" must be a list of at most 100 files");
        c.clipFiles.clear();
        for (const json& f : *files) {
            const std::string path = absolutePath(f.get<std::string>(), ctx.dir);
            std::string       error;
            if (std::find(c.clipFiles.begin(), c.clipFiles.end(), path) != c.clipFiles.end()) continue;
            if (!assets::Later::now() && !MeshLibrary::loadClips(path, error)) ctx.warning = "The animations of \"" + f.get<std::string>() + "\" are missing or unreadable: " + error;
            c.clipFiles.push_back(path);
        }
    }
    if (j.contains("parameters")) c.parameters.clear();
    readList(j, "parameters", [&](const json& in) {
        AnimationParameter p;
        read(in, "name", p.name);
        readEnum(in, "kind", p.kind, parameterName);
        if (const auto v = in.find("value"); v != in.end() && v->is_boolean()) p.value = v->get<bool>() ? 1.0f : 0.0f;
        else SceneJson::read(in, "value", p.value, -1e9f, 1e9f);
        read(in, "source", p.source);
        c.parameters.push_back(std::move(p));
    });
    if (j.contains("layers")) c.layers.clear();
    readList(j, "layers", [&](const json& in) {
        AnimationLayer l;
        l.states.clear();
        read(in, "name", l.name);
        SceneJson::read(in, "weight", l.weight, 0.0f, 1.0f);
        read(in, "bone", l.bone);
        readList(in, "states", [&](const json& from) {
            AnimationState s;
            read(from, "name", s.name);
            read(from, "clip", s.clip);
            SceneJson::read(from, "speed", s.speed, -100.0f, 100.0f);
            read(from, "loop", s.loop);
            if (from.contains("place")) {
                std::vector<float> place;
                read(from, "place", place);
                if (place.size() != 2) throw std::runtime_error("\"place\" must have 2 numbers");
                s.place = {place[0], place[1]};
            }
            if (const auto blend = from.find("blend"); blend != from.end()) {
                if (!blend->is_object()) throw std::runtime_error("\"blend\" must be an object");
                read(*blend, "x", s.blendX);
                read(*blend, "y", s.blendY);
                readList(*blend, "points", [&](const json& point) {
                    AnimationState::Point p;
                    read(point, "clip", p.clip);
                    std::vector<float> at;
                    if (const auto a = point.find("at"); a != point.end() && a->is_number()) at = {a->get<float>()};
                    else read(point, "at", at);
                    if (at.empty() || at.size() > 2) throw std::runtime_error("\"at\" must have 1 or 2 numbers");
                    p.at = {at[0], at.size() > 1 ? at[1] : 0.0f};
                    s.points.push_back(std::move(p));
                });
            }
            l.states.push_back(std::move(s));
        });
        readList(in, "transitions", [&](const json& from) {
            AnimationTransition t;
            if (const auto f = from.find("from"); f != from.end() && !f->is_null()) read(from, "from", t.from);
            read(from, "to", t.to);
            SceneJson::read(from, "fade", t.fade, 0.0f, 60.0f);
            SceneJson::read(from, "exit", t.exit, -1.0f, 1000.0f);
            readList(from, "when", [&](const json& w) {
                AnimationCondition condition;
                read(w, "parameter", condition.parameter);
                if (w.contains("above")) condition.test = AnimationCondition::Test::Above, condition.value = w["above"].get<float>();
                else if (w.contains("below")) condition.test = AnimationCondition::Test::Below, condition.value = w["below"].get<float>();
                else if (w.contains("is")) condition.value = w["is"].get<bool>() ? 1.0f : 0.0f;
                t.when.push_back(std::move(condition));
            });
            l.transitions.push_back(std::move(t));
        });
        if (l.states.empty()) throw std::runtime_error("a layer needs at least one state");
        c.layers.push_back(std::move(l));
    });
    if (c.layers.empty()) c.layers.emplace_back();
    if (j.contains("clip") || j.contains("speed") || j.contains("loop")) {
        if (j.contains("layers")) throw std::runtime_error("give either \"clip\", \"speed\" and \"loop\", or \"layers\"");
        if (!c.simple()) {
            c.parameters.clear();
            c.layers.assign(1, {});
        }
        AnimationState& s = c.layers[0].states[0];
        read(j, "clip", s.clip);
        s.name.clear();
        SceneJson::read(j, "speed", s.speed, -100.0f, 100.0f);
        read(j, "loop", s.loop);
    }
    if (j.contains("events")) c.marks.clear();
    readList(j, "events", [&](const json& in) {
        AnimationMark m;
        read(in, "clip", m.clip);
        read(in, "name", m.name);
        SceneJson::read(in, "time", m.time, 0.0f, 100000.0f);
        c.marks.push_back(std::move(m));
    });
    if (j.contains("ik")) c.ik.clear();
    readList(j, "ik", [&](const json& in) {
        AnimationIk ik;
        readEnum(in, "kind", ik.kind, ikName);
        read(in, "bone", ik.bone);
        if (const auto t = in.find("target"); t != in.end() && !t->is_null()) ik.target = t->get<EntityId>();
        SceneJson::read(in, "weight", ik.weight, 0.0f, 1.0f);
        c.ik.push_back(std::move(ik));
    });
    if (const auto morphs = j.find("morphs"); morphs != j.end()) {
        if (!morphs->is_object()) throw std::runtime_error("\"morphs\" must be an object of names and weights");
        c.morphs.clear();
        for (const auto& [name, weight] : morphs->items()) c.morphs.push_back({name, std::clamp(weight.get<float>(), -10.0f, 10.0f)});
    }
}

// Before version 3, lights had no shadows.
json upgradeV2(json j) {
    if (const auto it = j.find("light"); it != j.end() && it->is_object() && !it->contains("shadows")) (*it)["shadows"] = false;
    return j;
}

// Before version 6, the sun was a part of the environment.
EntityData upgradeSun(const json& environment) {
    float      azimuth = 52.0f, height = 60.0f;
    EntityData sun   = sunData();
    Light&     light = *sun.get<Light>();
    SceneJson::read(environment, "sunAzimuth", azimuth, -360.0f, 360.0f);
    SceneJson::read(environment, "sunElevation", height, 1.0f, 90.0f);
    SceneJson::read(environment, "sunColor", light.color);
    SceneJson::read(environment, "sunIntensity", light.intensity, 0.0f, 100.0f);
    read(environment, "shadows", light.shadows);
    sun.transform.rotation = Light::sunRotation(azimuth, height);
    return sun;
}

// Version 1 files had one flat list of properties, and an entity was either a mesh or a light.
json upgradeV1(const json& old) {
    json j;
    auto move = [&](json& to, const char* from, const char* key = nullptr) {
        if (const auto it = old.find(from); it != old.end()) to[key ? key : from] = *it;
    };
    for (const char* key : {"name", "position", "rotation", "scale"}) move(j, key);
    const json color = old.value("color", json::array({0.8, 0.8, 0.8}));

    const std::string kind = old.value("kind", "mesh");
    if (kind == "pointLight") {
        json& light    = j["light"];
        light["color"] = color;
        move(light, "intensity");
        move(light, "range");
        return j;
    }
    if (kind != "mesh") throw std::runtime_error("unknown kind \"" + kind + "\"");
    json& mesh = j["mesh"] = json::object();
    move(mesh, "shape");
    move(mesh, "model");
    json& material    = j["material"];
    material["color"] = color;
    material["imported"] = old.value("importedMaterial", false);
    for (const char* key : {"gradient", "roughness", "metallic", "emissive", "colorMap", "normalMap", "metallicRoughnessMap", "tiling"}) move(material, key);
    const bool        player = old.value("player", false);
    const std::string body   = player ? "dynamic" : old.value("body", "dynamic");
    if (body != "none") {
        json& rigidBody   = j["rigidBody"];
        rigidBody["type"] = body;
        for (const char* key : {"mass", "friction", "bounciness"}) move(rigidBody, key);
    }
    if (player) {
        json& controller = j["player"] = json::object();
        move(controller, "moveSpeed");
        move(controller, "jumpHeight");
    }
    return j;
}

}  // namespace

json SceneJson::materialValues(const Surface& s, const std::filesystem::path& dir) { return valuesOf(s, dir); }
void SceneJson::readBlock(const json& j, BuildingBlock& block) { ::read(j, block); }
void SceneJson::readMaterial(const json& j, Surface& s, const std::filesystem::path& dir, std::string& warning) {
    Context ctx{dir, warning};
    ::read(j, s, ctx);
}

json SceneJson::toJson(const EntityData& e, const std::filesystem::path& dir) {
    json j = {{"name", e.name}};
    if (e.parent) j["parent"] = e.parent;
    j["position"] = toJson(e.transform.position);
    j["rotation"] = toJson(e.transform.rotation);
    j["scale"]    = toJson(e.transform.scale);
    Components::forEach([&]<typename C>() {
        if (const auto& c = e.get<C>()) j[kKey<C>] = ::toJson(*c, dir);
    });
    // Written even if false, because the materials of a model are the default.
    const auto& mesh = e.get<MeshRenderer>();
    if (const auto& s = e.get<Surface>(); s && s->file.empty() && mesh && !mesh->modelPath.empty()) j[kKey<Surface>]["imported"] = s->imported;
    return j;
}

void SceneJson::read(const json& j, EntityData& e, const std::filesystem::path& dir, std::string& warning) {
    ::read(j, "name", e.name);
    read(j, "position", e.transform.position);
    read(j, "rotation", e.transform.rotation);
    read(j, "scale", e.transform.scale);
    e.transform.scale = glm::max(e.transform.scale, glm::vec3(e.parent ? kMinChildScale : kMinScale));
    Context ctx{dir, warning};
    Components::forEach([&]<typename C>() {
        static_assert(kKey<C> != nullptr, "the component needs a key");
        const auto it = j.find(kKey<C>);
        if (it == j.end()) return;
        auto& c = e.get<C>();
        if (it->is_null()) return c.reset();
        checkShape<C>(*it);
        if (!c) {
            c.emplace();
            if constexpr (std::is_same_v<C, Surface>) *c = defaultSurface(e.get<MeshRenderer>() ? &*e.get<MeshRenderer>() : nullptr);
        }
        ::read(*it, *c, ctx);
    });
}

bool SceneJson::harmless(const std::string& text) {
    int  depth = 0;
    bool inText = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (inText) {
            if (c == '\\') ++i;
            else if (c == '"') inText = false;
        } else if (c == '"') inText = true;
        else if ((c == '[' || c == '{') && ++depth > 32) return false;
        else if (c == ']' || c == '}') --depth;
    }
    return jsontext::valid(text);
}

std::vector<std::string> SceneJson::keys() {
    std::vector<std::string> list;
    Components::forEach([&]<typename C>() { list.push_back(kKey<C>); });
    return list;
}

std::vector<std::string> SceneJson::keys(const Scene& scene, entt::entity e) {
    std::vector<std::string> list;
    Components::forEach([&]<typename C>() { if (scene.has<C>(e)) list.push_back(kKey<C>); });
    return list;
}

bool SceneJson::has(const Scene& scene, entt::entity e, const std::string& key) {
    bool found = false;
    Components::forEach([&]<typename C>() { if (key == kKey<C>) found = scene.has<C>(e); });
    return found;
}

json SceneJson::component(const Scene& scene, entt::entity e, const std::string& key, const std::filesystem::path& dir) {
    json j;
    Components::forEach([&]<typename C>() {
        if (key != kKey<C>) return;
        const C* c = scene.find<C>(e);
        if (!c) return;
        j = ::toJson(*c, dir);
        if constexpr (std::is_same_v<C, MeshRenderer>) j["shadows"] = c->shadows;
        if constexpr (std::is_same_v<C, Surface>) {
            if (!c->file.empty()) j.update(valuesOf(*c, dir));
            j["imported"] = c->imported, j["tiling"] = c->tiling, j["mirror"] = c->mirror;
            for (const auto& [name, value] : kSurfaceValues) j[name] = (*c).*value;
        }
    });
    return j;
}

namespace {

struct Quick {
    std::string_view key, name;
    json (*get)(const Scene&, entt::entity);
};
template <typename C, typename T> C ownerOf(T C::*);
template <auto Member> constexpr Quick quick(std::string_view name) {
    using C = decltype(ownerOf(Member));
    return {kKey<C>, name, [](const Scene& scene, entt::entity e) -> json {
                const C* c = scene.find<C>(e);
                if (!c) return nullptr;
                if constexpr (std::is_same_v<std::decay_t<decltype(c->*Member)>, glm::vec3>) return SceneJson::toJson(c->*Member);
                else if constexpr (std::is_same_v<std::decay_t<decltype(c->*Member)>, glm::vec2>) return ::toJson(c->*Member);
                else return c->*Member;
            }};
}
// What scripts ask for in each frame. Only what toJson() always has, and just like that.
constexpr Quick kQuick[] = {
    quick<&Light::intensity>("intensity"), quick<&Light::color>("color"), quick<&Light::shadows>("shadows"), quick<&Light::size>("size"),
    quick<&Surface::color>("color"), quick<&Surface::roughness>("roughness"), quick<&Surface::metallic>("metallic"), quick<&Surface::emissive>("emissive"), quick<&Surface::opacity>("opacity"),
    quick<&RigidBody::mass>("mass"), quick<&RigidBody::friction>("friction"), quick<&RigidBody::bounciness>("bounciness"),
    quick<&UiElement::visible>("visible"), quick<&UiElement::enabled>("enabled"), quick<&UiElement::text>("text"), quick<&UiElement::color>("color"), quick<&UiElement::textColor>("textColor"),
    quick<&UiElement::opacity>("opacity"), quick<&UiElement::offset>("offset"), quick<&UiElement::size>("size"), quick<&UiElement::anchor>("anchor"), quick<&UiElement::fontSize>("fontSize"),
    quick<&ParticleEmitter::active>("active"), quick<&ParticleEmitter::rate>("rate"), quick<&ParticleEmitter::speed>("speed"), quick<&ParticleEmitter::size>("size"), quick<&ParticleEmitter::opacity>("opacity"),
    quick<&AudioSource::volume>("volume"), quick<&AudioSource::pitch>("pitch"), quick<&AudioSource::loop>("loop"),
};

}  // namespace

json SceneJson::quickly(const Scene& scene, entt::entity e, std::string_view key, std::string_view name) {
    for (const Quick& q : kQuick) if (q.name == name && q.key == key) return q.get(scene, e);
    return nullptr;
}

void SceneJson::setComponent(oryn::Entity entity, const std::string& key, const json& j, const std::filesystem::path& dir, std::string& warning) {
    Components::forEach([&]<typename C>() {
        if (key != kKey<C>) return;
        if (j.is_null()) return entity.remove<C>();
        checkShape<C>(j);
        std::optional<C> c = entity.get<C>();
        if (!c) {
            c.emplace();
            if constexpr (std::is_same_v<C, Surface>) {
                const auto mesh = entity.get<MeshRenderer>();
                *c              = defaultSurface(mesh ? &*mesh : nullptr);
            }
        }
        Context ctx{dir, warning};
        ::read(j, *c, ctx);
        entity.set(*c);
    });
}

json SceneJson::toJson(const ScriptValue& value) {
    if (const bool* b = std::get_if<bool>(&value)) return *b;
    if (const double* d = std::get_if<double>(&value)) {
        if (*d == std::floor(*d) && std::abs(*d) < 1e15) return static_cast<int64_t>(*d);
        return *d;
    }
    if (const std::string* s = std::get_if<std::string>(&value)) return *s;
    if (const glm::vec3* v = std::get_if<glm::vec3>(&value)) return toJson(*v);
    if (const ScriptList* list = std::get_if<ScriptList>(&value)) {
        json items = json::array();
        for (const ScriptItem& item : list->items) items.push_back(toJson(toValue(item)));
        return {{"list", std::move(items)}};
    }
    const EntityId id = std::get<EntityRef>(value).id;
    return {{"entity", id ? json(id) : json()}};
}

void SceneJson::read(const json& j, ScriptValue& value) {
    if (j.is_boolean()) value = j.get<bool>();
    else if (j.is_number()) {
        const double d = j.get<double>();
        if (!std::isfinite(d)) throw std::runtime_error("number out of range");
        value = d;
    } else if (j.is_string()) value = j.get<std::string>();
    else if (const bool named = j.is_object() && j.size() == 1 && j.contains("list"); named || (j.is_array() && !(j.size() == 3 && std::all_of(j.begin(), j.end(), [](const json& x) { return x.is_number(); })))) {
        const json& items = named ? j["list"] : j;
        if (!items.is_array() || items.size() > 10000) throw std::runtime_error("a list of a script can have at most 10000 items");
        ScriptList list;
        for (const json& x : items) {
            ScriptValue item;
            read(x, item);
            if (std::holds_alternative<ScriptList>(item)) throw std::runtime_error("lists of scripts cannot be in each other");
            std::visit([&](const auto& v) { if constexpr (!std::is_same_v<std::decay_t<decltype(v)>, ScriptList>) list.items.emplace_back(v); }, item);
            if (list.items.back().index() != list.items.front().index()) throw std::runtime_error("all items in the list of a script must be of one type");
        }
        value = std::move(list);
    } else if (j.is_array()) {
        glm::vec3 v(0.0f);
        read(json{{"value", j}}, "value", v);
        value = v;
    } else if (j.is_object() && j.size() == 1 && j.contains("entity")) value = EntityRef{j["entity"].is_null() ? 0 : j["entity"].get<uint32_t>()};
    else throw std::runtime_error("the value of a script must be true or false, a number, a text, 3 numbers, {\"entity\": id} or {\"list\": [...]}");
}

json SceneJson::toJson(const AudioSettings& audio) {
    json groups = json::object();
    for (const AudioGroup& g : audio.groups) groups[g.name] = g.volume;
    return {{"volume", audio.volume}, {"groups", std::move(groups)}};
}

void SceneJson::read(const json& j, AudioSettings& audio) {
    read(j, "volume", audio.volume, 0.0f, 10.0f);
    const auto groups = j.find("groups");
    if (groups == j.end()) return;
    if (!groups->is_object()) throw std::runtime_error("\"groups\" must be an object with a volume for each name");
    for (const auto& [name, value] : groups->items()) {
        if (name.empty() || name == "Master") throw std::runtime_error("a sound group needs another name");
        const auto it = std::find_if(audio.groups.begin(), audio.groups.end(), [&](const AudioGroup& g) { return g.name == name; });
        if (value.is_null()) {
            if (it != audio.groups.end()) audio.groups.erase(it);
            continue;
        }
        AudioGroup& g = it != audio.groups.end() ? *it : audio.groups.emplace_back(AudioGroup{name});
        read(*groups, name.c_str(), g.volume, 0.0f, 10.0f);
    }
}

json SceneJson::toJson(const CollisionLayers& c) {
    json j = json::object();
    for (const std::string& a : c.names) {
        j[a] = json::array();
        for (const std::string& b : c.names) if (!c.collide(a, b)) j[a].push_back(b);
    }
    return j;
}

// Two layers pass through each other if one of those that are given says so.
void SceneJson::read(const json& j, CollisionLayers& c) {
    if (!j.is_object()) throw std::runtime_error("\"collisionLayers\" must be an object with a list of layers for each name");
    for (const auto& [name, list] : j.items()) {
        if (name.empty()) throw std::runtime_error("a collision layer needs a name");
        const bool there = std::find(c.names.begin(), c.names.end(), name) != c.names.end();
        if (list.is_null()) {
            if (there && c.names.front() == name) throw std::runtime_error("the layer \"" + name + "\" cannot be removed");
            c.remove(name);
        } else if (!there) c.names.push_back(name);
    }
    if (c.names.size() > CollisionLayers::kMax) throw std::runtime_error("there can be at most " + std::to_string(CollisionLayers::kMax) + " collision layers");
    const auto lists = [&](const std::string& a, const std::string& b) {
        const auto it = j.find(a);
        return it != j.end() && it->is_array() && std::find(it->begin(), it->end(), json(b)) != it->end();
    };
    for (const auto& [name, list] : j.items()) {
        if (list.is_null()) continue;
        for (const std::string& other : list.get<std::vector<std::string>>()) {
            if (std::find(c.names.begin(), c.names.end(), other) == c.names.end()) throw std::runtime_error("there is no collision layer \"" + other + "\"");
        }
        for (const std::string& other : c.names) c.setCollide(name, other, !lists(name, other) && !lists(other, name));
    }
}

json SceneJson::toJson(const Environment& env, const std::filesystem::path& dir) {
    return {{"ambient", env.ambient},
            {"background", toJson(env.background)}, {"gravity", env.gravity},
            {"groundCollision", env.groundCollision}, {"exposure", env.exposure}, {"toneMapping", toneMappingName(static_cast<int>(env.toneMapping))}, {"contrast", env.contrast}, {"saturation", env.saturation},
            {"bloom", env.bloom}, {"occlusion", env.occlusion}, {"reflections", env.reflections}, {"shadowDistance", env.shadowDistance}, {"wind", env.wind}, {"windDirection", env.windDirection},
            {"sky", env.sky.empty() ? "" : relativePath(env.sky, dir)}, {"skyBrightness", env.skyBrightness}, {"skyRotation", env.skyRotation}, {"dayNight", env.dayNight}, {"time", env.time}, {"dayLength", env.dayLength}, {"clouds", env.clouds}, {"fog", env.fog},
            {"fogColor", toJson(env.fogColor)}, {"fogHeight", env.fogHeight}, {"fogBase", env.fogBase}, {"fogLight", env.fogLight}, {"audio", toJson(env.audio)}, {"collisionLayers", toJson(env.collision)},
            {"navigation", {{"radius", env.navigation.radius}, {"height", env.navigation.height}, {"climb", env.navigation.climb}, {"slope", env.navigation.slope}}}};
}

const std::vector<const char*>& SceneJson::lookOf() {
    static const std::vector<const char*> names{"dayNight", "time", "dayLength", "clouds", "ambient", "background", "skyBrightness", "skyRotation", "fog", "fogColor", "fogHeight", "fogBase", "fogLight",
                                                "wind", "windDirection", "exposure", "contrast", "saturation", "toneMapping", "bloom", "occlusion", "reflections", "shadowDistance", "gravity"};
    return names;
}

void SceneJson::read(const json& j, Environment& env, const std::filesystem::path& dir, std::string& warning) {
    read(j, "ambient", env.ambient, 0.0f, 100.0f);
    read(j, "background", env.background);
    read(j, "gravity", env.gravity, -1000.0f, 1000.0f);
    ::read(j, "groundCollision", env.groundCollision);
    read(j, "exposure", env.exposure, 0.0f, 100.0f);
    readEnum(j, "toneMapping", env.toneMapping, toneMappingName);
    read(j, "contrast", env.contrast, 0.0f, 3.0f);
    read(j, "saturation", env.saturation, 0.0f, 3.0f);
    read(j, "bloom", env.bloom, 0.0f, 5.0f);
    read(j, "occlusion", env.occlusion, 0.0f, 4.0f);
    read(j, "reflections", env.reflections, 0.0f, 1.0f);
    read(j, "wind", env.wind, 0.0f, 100.0f);
    read(j, "windDirection", env.windDirection, -360.0f, 360.0f);
    read(j, "shadowDistance", env.shadowDistance, 5.0f, 5000.0f);
    read(j, "skyBrightness", env.skyBrightness, 0.0f, 1000.0f);
    read(j, "skyRotation", env.skyRotation, -36000.0f, 36000.0f);
    if (const auto it = j.find("sky"); it != j.end()) {
        const std::string path = it->is_null() ? std::string() : it->get<std::string>();
        std::string       error;
        env.sky   = path.empty() ? "" : absolutePath(path, dir);
        env.skyId = path.empty() ? -1 : SkyLibrary::load(env.sky, error);
        if (!path.empty() && env.skyId < 0) warning = "Sky \"" + path + "\" is missing or unreadable: " + error;
    }
    ::read(j, "dayNight", env.dayNight);
    read(j, "time", env.time, 0.0f, 24.0f);
    read(j, "dayLength", env.dayLength, 0.0f, 100000.0f);
    read(j, "clouds", env.clouds, 0.0f, 1.0f);
    read(j, "fog", env.fog, 0.0f, 10.0f);
    read(j, "fogColor", env.fogColor);
    read(j, "fogHeight", env.fogHeight, 0.0f, 10000.0f);
    read(j, "fogBase", env.fogBase, -100000.0f, 100000.0f);
    read(j, "fogLight", env.fogLight, 0.0f, 10.0f);
    if (const auto audio = j.find("audio"); audio != j.end()) read(*audio, env.audio);
    if (const auto layers = j.find("collisionLayers"); layers != j.end()) read(*layers, env.collision);
    if (const auto n = j.find("navigation"); n != j.end()) {
        read(*n, "radius", env.navigation.radius, 0.1f, 10.0f);
        read(*n, "height", env.navigation.height, 0.2f, 50.0f);
        read(*n, "climb", env.navigation.climb, 0.05f, 10.0f);
        read(*n, "slope", env.navigation.slope, 0.0f, 85.0f);
    }
}

json SceneJson::toJson(const InputAction& a) {
    json bindings = json::array();
    for (const InputBinding& b : a.bindings) {
        json j = {{"source", inputSourceName(b.source)}};
        if (a.kind == InputAction::Kind::Stick) j["direction"] = {b.direction.x, b.direction.y};
        else if (b.direction.x != 1.0f) j["direction"] = {b.direction.x};
        bindings.push_back(std::move(j));
    }
    return {{"name", a.name}, {"kind", inputKindName(a.kind)}, {"bindings", std::move(bindings)}};
}

void SceneJson::read(const json& j, InputAction& a) {
    ::read(j, "name", a.name);
    if (a.name.empty()) throw std::runtime_error("an action needs a name");
    readEnum(j, "kind", a.kind, [](int i) { return inputKindName(static_cast<InputAction::Kind>(i)); });
    const auto list = j.find("bindings");
    if (list == j.end()) return;
    if (!list->is_array() || list->size() > 32) throw std::runtime_error("\"bindings\" must be a list of at most 32 items");
    a.bindings.clear();
    for (const json& item : *list) {
        InputBinding b;
        std::string  source;
        if (item.is_string()) source = item.get<std::string>();  // short form
        else ::read(item, "source", source);
        if (!findInputSource(source, b.source)) throw std::runtime_error("unknown input source \"" + source + "\"");
        if (const auto d = item.is_object() ? item.find("direction") : item.end(); item.is_object() && d != item.end()) {
            const auto v = d->is_number() ? std::vector<float>{d->get<float>()} : d->get<std::vector<float>>();
            if (v.empty() || v.size() > 2 || !std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x) && std::abs(x) <= 100.0f; })) throw std::runtime_error("\"direction\" must have 1 or 2 numbers");
            b.direction = {v[0], v.size() > 1 ? v[1] : 0.0f};
        }
        a.bindings.push_back(b);
    }
}

json SceneJson::toJson(const GameSetting& s) {
    json       j     = {{"name", s.name}};
    const auto known = GameSettings::builtIn(s.name);
    if (!known) j["kind"] = settingKindName(static_cast<int>(s.kind));
    if (!s.label.empty() && !(known && known->label == s.label)) j["label"] = s.label;
    if (s.kind != GameSetting::Kind::Keys) j["start"] = toJson(s.start);
    if (s.kind == GameSetting::Kind::Number && !(known && known->min == s.min && known->max == s.max)) j["min"] = s.min, j["max"] = s.max;
    if (s.kind == GameSetting::Kind::Choice && (!known || (s.name == GameSettings::kQuality && s.options != known->options))) j["options"] = s.options;
    j["players"] = s.players;
    return j;
}

GameSetting SceneJson::readSetting(const json& j) {
    if (!j.is_object() || !j.contains("name")) throw std::runtime_error("a setting needs a name");
    const std::string name  = j.at("name").get<std::string>();
    const auto        known = GameSettings::builtIn(name);
    GameSetting       s     = known ? *known : GameSetting{name, name};
    if (j.contains("kind")) readEnum(j, "kind", s.kind, settingKindName);
    else if (!known) {  // says itself what it is
        if (j.contains("options")) s.kind = GameSetting::Kind::Choice;
        else if (j.contains("start") && j.at("start").is_number()) s.kind = GameSetting::Kind::Number;
    }
    if (known && s.kind != known->kind) throw std::runtime_error("the setting \"" + name + "\" is a " + settingKindName(static_cast<int>(known->kind)));
    s.label = j.value("label", s.label);
    s.min   = j.value("min", s.min);
    s.max   = j.value("max", s.max);
    if (j.contains("options")) s.options = j.at("options").get<std::vector<std::string>>();
    // Whoever hasn't chosen anything needs a picture that suits their computer.
    if (name == GameSettings::kQuality && std::find(s.options.begin(), s.options.end(), known->options.front()) == s.options.end()) s.options.insert(s.options.begin(), known->options.front());
    if (!known) {
        if (s.kind == GameSetting::Kind::Number) s.start = s.min;
        if (s.kind == GameSetting::Kind::Choice) s.start = s.options.empty() ? std::string() : s.options.front();
        s.players = true;
    }
    if (const auto it = j.find("start"); it != j.end() && s.kind != GameSetting::Kind::Keys) {
        if (it->is_boolean()) s.start = it->get<bool>();
        else if (it->is_number() && s.kind == GameSetting::Kind::Number) s.start = it->get<double>();
        else if (it->is_number_integer()) s.start = std::to_string(it->get<long long>());  // a choice such as 60
        else s.start = it->get<std::string>();
    }
    s.players = j.value("players", s.players);
    if (const std::string problem = GameSettings::problem(s); !problem.empty()) throw std::runtime_error(problem);
    return s;
}

json SceneJson::toJson(const InputMap& input) {
    json j = json::array();
    for (const InputAction& a : input.actions) j.push_back(toJson(a));
    return j;
}

void SceneJson::read(const json& j, InputMap& input) {
    if (!j.is_array()) throw std::runtime_error("\"input\" must be a list of actions");
    InputMap map;
    map.actions.clear();
    for (const json& item : j) {
        InputAction a;
        read(item, a);
        if (map.find(a.name)) throw std::runtime_error("the action \"" + a.name + "\" is there twice");
        map.actions.push_back(std::move(a));
    }
    input = std::move(map);
}

void SceneJson::forEachFile(json& scene, const std::function<void(FileUse, json&, json&)>& each) {
    const auto f = [&](FileUse use, json& path, json& owner) { if (!path.is_string() || !files::ofCamera(path.get<std::string>())) each(use, path, owner); };
    if (const auto env = scene.find("environment"); env != scene.end() && env->is_object()) {
        if (const auto sky = env->find("sky"); sky != env->end() && sky->is_string() && !sky->get_ref<const std::string&>().empty()) f(FileUse::Sky, *sky, *env);
    }
    const auto entities = scene.find("entities");
    if (entities == scene.end() || !entities->is_array()) return;
    auto visit = [&](FileUse use, json& owner, const char* key) {
        if (!owner.is_object()) return;
        if (const auto it = owner.find(key); it != owner.end() && it->is_string() && !it->get_ref<const std::string&>().empty()) f(use, *it, owner);
    };
    auto list = [](json& entity, const char* component, const char* key) -> json* {
        const auto c = entity.find(component);
        if (c == entity.end() || !c->is_object()) return nullptr;
        const auto it = c->find(key);
        return it != c->end() && it->is_array() ? &*it : nullptr;
    };
    for (json& item : *entities) {
        if (!item.is_object()) continue;
        // Version 1 has these properties directly in the entity.
        const auto mesh = item.find("mesh"), material = item.find("material"), sound = item.find("sound");
        visit(FileUse::Model, mesh != item.end() ? *mesh : item, "model");
        for (const MapKey& k : kMaps) visit(isColor(k.slot) ? FileUse::ColorMap : FileUse::DataMap, material != item.end() ? *material : item, k.key);
        if (material != item.end()) visit(FileUse::Material, *material, "file");
        if (sound != item.end()) visit(FileUse::Sound, *sound, "file");
        if (const auto terrain = item.find("terrain"); terrain != item.end()) {
            visit(FileUse::Terrain, *terrain, "data");
            if (json* plants = list(item, "terrain", "plants")) for (json& plant : *plants) visit(FileUse::Model, plant, "model");
            if (json* layers = list(item, "terrain", "layers")) {
                for (json& layer : *layers) for (const MapKey& k : kLayerMaps) visit(k.slot == TextureSlot::Color ? FileUse::ColorMap : FileUse::DataMap, layer, k.key);
            }
        }
        if (const auto ui = item.find("ui"); ui != item.end()) visit(FileUse::ColorMap, *ui, "image"), visit(FileUse::Font, *ui, "font");
        if (const auto particles = item.find("particles"); particles != item.end()) visit(FileUse::ColorMap, *particles, "texture");
        if (json* files = list(item, "animation", "clipFiles")) {
            for (json& path : *files) if (path.is_string() && !path.get_ref<const std::string&>().empty()) f(FileUse::Clips, path, *files);
        }
        if (json* files = list(item, "scripts", "files")) {
            for (json& script : *files) {
                if (script.is_string() && !script.get_ref<const std::string&>().empty()) f(FileUse::Script, script, *files);
                else visit(FileUse::Script, script, "file");
            }
        }
    }
}

json SceneJson::toJson(const SceneState& state, const std::filesystem::path& dir) {
    json j;
    j["version"]     = kVersion;
    j["environment"] = toJson(state.environment, dir);
    if (!(state.environment.input == InputMap{})) j["input"] = toJson(state.environment.input);
    std::vector<json> list(state.entities.size());
    jobs::parallelFor(list.size(), 64, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            list[i] = {{"id", state.entities[i].id}};
            list[i].update(toJson(state.entities[i], dir));
        }
    });
    j["entities"] = json::array();
    j["entities"].get_ref<json::array_t&>().assign(std::make_move_iterator(list.begin()), std::make_move_iterator(list.end()));
    prefabs::describe(state.entities, j["entities"], dir);
    return j;
}

namespace {
// Everything that is in no area: their places in the list.
std::vector<size_t> outsideAreas(const std::vector<EntityData>& entities) {
    std::unordered_map<EntityId, size_t> at;
    for (size_t i = 0; i < entities.size(); ++i) at.emplace(entities[i].id, i);
    std::vector<size_t> places;
    for (size_t i = 0; i < entities.size(); ++i) {
        bool   inside = false;
        size_t x      = i;
        for (int depth = 0; depth < 1000 && !inside && entities[x].parent; ++depth) {
            const auto up = at.find(entities[x].parent);
            if (up == at.end()) break;
            x      = up->second;
            inside = entities[x].get<Area>().has_value();
        }
        if (!inside) places.push_back(i);
    }
    return places;
}
}  // namespace

void SceneJson::read(json& j, SceneState& state, const std::filesystem::path& dir, std::string& warning, bool areasLater) {
    if (!j.is_object() || !j.contains("entities")) throw std::runtime_error("this is not a scene file");
    const int version = j.value("version", 1);
    if (version > kVersion) throw std::runtime_error("the scene was made by a newer version");

    // Only the paths, if some of it is not needed yet.
    if (areasLater && std::none_of(j["entities"].begin(), j["entities"].end(), [](const json& e) { return e.is_object() && e.contains("area"); })) areasLater = false;
    std::optional<assets::Later> later;
    if (areasLater) later.emplace();

    // Read all models and textures at once on all cores. Reading the entities below then finds them.
    if (!areasLater && !assets::Later::now()) {
        std::set<std::string>                  models, clips, sounds;
        std::set<std::pair<std::string, bool>> textures;
        forEachFile(j, [&](FileUse use, json& value, json&) {
            const std::string asset = absolutePath(value.get<std::string>(), dir);
            if (use == FileUse::Model) models.insert(asset);
            else if (use == FileUse::Clips) clips.insert(asset);
            else if (use == FileUse::Sound) sounds.insert(asset);
            else if (use == FileUse::ColorMap || use == FileUse::DataMap) textures.insert({asset, use == FileUse::ColorMap});
            else if (use == FileUse::Material) {
                std::string problem;
                if (const auto m = materials::load(asset, problem)) for (const MapKey& k : kMaps) if (const auto& ref = textureRef(*m, k.slot); !ref.path.empty()) textures.insert({ref.path, isColor(k.slot)});
            }
        });
        const std::vector<std::string>       paths(models.begin(), models.end());
        std::vector<TextureLibrary::Request> requests;
        for (const auto& [map, srgb] : textures) requests.push_back({map, srgb});
        MeshLibrary::preload(paths);
        MeshLibrary::preloadClips({clips.begin(), clips.end()});
        TextureLibrary::preload(requests);
        SoundLibrary::preload({sounds.begin(), sounds.end()});
    }

    SceneState loaded;
    const json environment = j.value("environment", json::object());
    loaded.entities.reserve(j.at("entities").size() + 1);
    if (version < 6) loaded.entities.push_back(upgradeSun(environment));  // the first, so that it is Scene::sun()
    for (const json& item : j.at("entities")) {
        EntityData e;
        ::read(item, "id", e.id);
        ::read(item, "parent", e.parent);
        json upgraded;
        if (version < 3) upgraded = upgradeV2(version < 2 ? upgradeV1(item) : item);
        read(version < 3 ? upgraded : item, e, dir, warning);
        loaded.entities.push_back(std::move(e));
    }

    prefabs::bringUpToDate(loaded.entities, dir, warning);
    if (areasLater) {
        later.reset();
        std::vector<EntityData>   now;
        const std::vector<size_t> places = outsideAreas(loaded.entities);
        for (const size_t i : places) now.push_back(std::move(loaded.entities[i]));
        assets::resolve(now, warning);
        for (size_t i = 0; i < places.size(); ++i) loaded.entities[places[i]] = std::move(now[i]);
    }

    // Those of the file are all there are.
    if (const auto audio = environment.find("audio"); audio != environment.end() && audio->contains("groups")) loaded.environment.audio.groups.clear();
    read(environment, loaded.environment, dir, warning);
    if (const auto it = j.find("input"); it != j.end()) read(*it, loaded.environment.input);
    state = std::move(loaded);
}

std::string SceneJson::terrainFile(const std::string& scene) { return files::toUtf8(files::toPath(scene).stem()) + ".terrain"; }

bool saveScene(const std::string& path, const SceneState& state, const Camera& camera, std::string& message) {
    try {
        const std::filesystem::path file = std::filesystem::absolute(MeshLibrary::toPath(path));
        json                        j;
        j["version"]     = kVersion;
        j["camera"]      = {{"target", SceneJson::toJson(camera.target)}, {"yaw", camera.yaw}, {"pitch", camera.pitch},
                            {"distance", camera.distance}};
        j.update(SceneJson::toJson(state, file.parent_path()));
        // The ground of terrains is much too large for a text.
        const std::string       ground = files::toUtf8(file.parent_path() / files::toPath(SceneJson::terrainFile(files::toUtf8(file))));
        std::vector<TerrainPtr> grounds;
        for (size_t i = 0; i < state.entities.size(); ++i) {
            const auto& t = state.entities[i].get<Terrain>();
            if (!t) continue;
            json& out   = j["entities"][i]["terrain"];
            out["data"] = files::fileName(ground);
            out["part"] = grounds.size();
            grounds.push_back(t->ground);
        }
        if (!grounds.empty()) terrain::save(ground, grounds);
        const std::string text = j.dump(2, ' ', false, json::error_handler_t::replace);

        // Write a temporary file first, so a failed save cannot destroy the previous version.
        std::filesystem::path temp = file;
        temp += ".tmp";
        {
            std::ofstream out(temp, std::ios::binary);
            out << text << '\n';
            out.close();
            if (!out) throw std::runtime_error("the file could not be written");
        }
        std::filesystem::rename(temp, file);
        if (std::error_code ec; grounds.empty() && terrain::known(ground)) std::filesystem::remove(files::toPath(ground), ec);  // nothing refers to it any more
        return true;
    } catch (const std::exception& e) {
        message = e.what();
        return false;
    }
}

assets::Files sceneFiles(const std::string& path, bool areasLater) {
    try {
        const std::filesystem::path file = std::filesystem::absolute(MeshLibrary::toPath(path));
        std::ifstream               in(file, std::ios::binary);
        json                        j = jsontext::parse<json>(files::rest(in));
        if (const auto env = j.find("environment"); env != j.end() && env->is_object()) env->erase("sky");
        const assets::Later later;
        SceneState          state;
        std::string         warning;
        SceneJson::read(j, state, file.parent_path(), warning);
        if (!areasLater) return assets::wanted(state.entities);
        std::vector<EntityData> now;
        for (const size_t i : outsideAreas(state.entities)) now.push_back(std::move(state.entities[i]));
        return assets::wanted(now);
    } catch (const std::exception&) {
        return {};  // whoever loads it says what is wrong
    }
}

bool loadScene(const std::string& path, SceneState& state, Camera& camera, std::string& message, bool areasLater) {
    try {
        const std::filesystem::path file = std::filesystem::absolute(MeshLibrary::toPath(path));
        std::ifstream               in(file, std::ios::binary);
        if (!in) throw std::runtime_error("the file could not be opened");
        json j = jsontext::parse<json>(files::rest(in));
        SceneState  loaded;
        std::string warning;
        SceneJson::read(j, loaded, file.parent_path(), warning, areasLater);

        Camera     cam = camera;
        const json jc  = j.value("camera", json::object());
        SceneJson::read(jc, "target", cam.target);
        SceneJson::read(jc, "yaw", cam.yaw, -1000.0f, 1000.0f);
        SceneJson::read(jc, "pitch", cam.pitch, -1.55f, 1.55f);
        SceneJson::read(jc, "distance", cam.distance, 0.2f, 200.0f);

        state   = std::move(loaded);
        camera  = cam;
        message = warning;
        return true;
    } catch (const std::exception& e) {
        message = e.what();
        return false;
    }
}
