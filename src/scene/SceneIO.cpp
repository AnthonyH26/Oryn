#include "scene/SceneIO.h"

#include "render/MeshLibrary.h"
#include "scene/Camera.h"
#include "scene/Scene.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

using SceneJson::json;

namespace {

constexpr int kVersion = 1;

const char* const kKinds[]  = {"mesh", "pointLight"};
const char* const kBodies[] = {"none", "static", "dynamic"};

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

const char* kindName(int i) { return kKinds[i]; }
const char* bodyName(int i) { return kBodies[i]; }
const char* shapeName(int i) { return primitiveName(static_cast<PrimitiveType>(i)); }
}  // namespace

json SceneJson::toJson(const glm::vec3& v) { return json::array({v.x, v.y, v.z}); }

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

json SceneJson::toJson(const Entity& e, const std::filesystem::path& sceneDir) {
    json j;
    j["name"]     = e.name;
    j["kind"]     = kindName(static_cast<int>(e.kind));
    j["position"] = toJson(e.position);
    j["rotation"] = toJson(e.rotation);
    j["scale"]    = toJson(e.scale);
    j["color"]    = toJson(e.color);
    if (e.kind == EntityKind::PointLight) {
        j["intensity"] = e.lightIntensity;
        j["range"]     = e.lightRange;
        return j;
    }
    j["shape"] = primitiveName(e.type);
    if (!e.meshPath.empty()) {
        const std::filesystem::path full = MeshLibrary::toPath(e.meshPath);
        const std::filesystem::path rel  = full.lexically_relative(sceneDir);  // empty on another drive
        const std::u8string         s    = (rel.empty() ? full : rel).generic_u8string();
        j["model"]                       = std::string(s.begin(), s.end());
    }
    j["gradient"]   = e.gradient;
    j["roughness"]  = e.roughness;
    j["metallic"]   = e.metallic;
    j["emissive"]   = e.emissive;
    j["body"]       = bodyName(static_cast<int>(e.body));
    j["mass"]       = e.mass;
    j["friction"]   = e.friction;
    j["bounciness"] = e.bounciness;
    j["player"]     = e.player;
    j["moveSpeed"]  = e.moveSpeed;
    j["jumpHeight"] = e.jumpHeight;
    return j;
}

void SceneJson::read(const json& j, Entity& e, const std::filesystem::path& sceneDir, std::string& warning) {
    ::read(j, "name", e.name);
    readEnum(j, "kind", e.kind, kindName);
    read(j, "position", e.position);
    read(j, "rotation", e.rotation);
    read(j, "scale", e.scale);
    e.scale = glm::max(e.scale, glm::vec3(0.01f));
    read(j, "color", e.color);
    if (e.kind == EntityKind::PointLight) {
        e.body = BodyType::None;
        read(j, "intensity", e.lightIntensity, 0.0f, 1000.0f);
        read(j, "range", e.lightRange, 0.1f, 1000.0f);
        return;
    }
    readEnum(j, "shape", e.type, shapeName);
    std::string model;
    ::read(j, "model", model);
    if (!model.empty()) {
        // operator/ keeps absolute paths as they are.
        e.meshPath = MeshLibrary::toUtf8((sceneDir / MeshLibrary::toPath(model)).lexically_normal().make_preferred());
        std::string error;
        e.meshId = MeshLibrary::load(e.meshPath, error);
        if (e.meshId < 0) warning = "Model \"" + model + "\" is missing or unreadable: " + error;
    }
    ::read(j, "gradient", e.gradient);
    read(j, "roughness", e.roughness, 0.0f, 1.0f);
    read(j, "metallic", e.metallic, 0.0f, 1.0f);
    read(j, "emissive", e.emissive, 0.0f, 100.0f);
    readEnum(j, "body", e.body, bodyName);
    read(j, "mass", e.mass, 0.01f, 100000.0f);
    read(j, "friction", e.friction, 0.0f, 2.0f);
    read(j, "bounciness", e.bounciness, 0.0f, 1.0f);
    ::read(j, "player", e.player);
    read(j, "moveSpeed", e.moveSpeed, 0.0f, 100.0f);
    read(j, "jumpHeight", e.jumpHeight, 0.0f, 100.0f);
}

json SceneJson::toJson(const Environment& env) {
    return {{"sunAzimuth", env.sunAzimuth},     {"sunElevation", env.sunElevation},
            {"sunColor", toJson(env.sunColor)}, {"sunIntensity", env.sunIntensity},
            {"ambient", env.ambient},           {"shadows", env.shadows},
            {"background", toJson(env.background)}, {"gravity", env.gravity},
            {"groundCollision", env.groundCollision}};
}

void SceneJson::read(const json& j, Environment& env) {
    read(j, "sunAzimuth", env.sunAzimuth, -360.0f, 360.0f);
    read(j, "sunElevation", env.sunElevation, 1.0f, 90.0f);
    read(j, "sunColor", env.sunColor);
    read(j, "sunIntensity", env.sunIntensity, 0.0f, 100.0f);
    read(j, "ambient", env.ambient, 0.0f, 100.0f);
    ::read(j, "shadows", env.shadows);
    read(j, "background", env.background);
    read(j, "gravity", env.gravity, -1000.0f, 1000.0f);
    ::read(j, "groundCollision", env.groundCollision);
}

bool saveScene(const std::string& path, const SceneState& state, const Camera& camera, std::string& message) {
    try {
        const std::filesystem::path file = std::filesystem::absolute(MeshLibrary::toPath(path));
        json                        j;
        j["version"]     = kVersion;
        j["camera"]      = {{"target", SceneJson::toJson(camera.target)}, {"yaw", camera.yaw}, {"pitch", camera.pitch},
                            {"distance", camera.distance}};
        j["environment"] = SceneJson::toJson(state.environment);
        j["entities"]    = json::array();
        for (const Entity& e : state.entities) j["entities"].push_back(SceneJson::toJson(e, file.parent_path()));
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
        return true;
    } catch (const std::exception& e) {
        message = e.what();
        return false;
    }
}

bool loadScene(const std::string& path, SceneState& state, Camera& camera, std::string& message) {
    try {
        const std::filesystem::path file = std::filesystem::absolute(MeshLibrary::toPath(path));
        std::ifstream               in(file, std::ios::binary);
        if (!in) throw std::runtime_error("the file could not be opened");
        const json j = json::parse(in);
        if (!j.is_object() || !j.contains("entities")) throw std::runtime_error("this is not a scene file");
        if (j.value("version", 0) > kVersion) throw std::runtime_error("the scene was made by a newer version");

        SceneState  loaded;
        std::string warning;
        for (const json& item : j.at("entities")) {
            Entity e;
            SceneJson::read(item, e, file.parent_path(), warning);
            loaded.entities.push_back(std::move(e));
        }

        SceneJson::read(j.value("environment", json::object()), loaded.environment);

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
