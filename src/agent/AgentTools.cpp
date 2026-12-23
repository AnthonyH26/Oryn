#include "agent/AgentTools.h"

#include "agent/EngineHost.h"
#include "render/MeshLibrary.h"
#include "scene/Camera.h"
#include "scene/Scene.h"
#include "scene/SceneJson.h"

#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace {

using json = AgentTools::json;

constexpr size_t kMaxBatch   = 500;
constexpr float  kMaxSeconds = 10.0f;

const std::vector<std::string> kKindKey    = {"kind"};
const std::vector<std::string> kCommonKeys = {"name", "position", "color"};
const std::vector<std::string> kLightKeys  = {"intensity", "range"};
const std::vector<std::string> kMeshKeys   = {"rotation", "scale", "shape", "model", "gradient", "roughness", "metallic", "emissive",
                                              "body", "mass", "friction", "bounciness", "player", "moveSpeed", "jumpHeight"};
const std::vector<std::string> kEnvironmentKeys = {"sunAzimuth", "sunElevation", "sunColor", "sunIntensity", "ambient",
                                                   "shadows", "background", "gravity", "groundCollision"};

// Misspelt properties are reported instead of silently ignored.
void checkKeys(const json& j, std::initializer_list<const std::vector<std::string>*> allowed) {
    if (!j.is_object()) throw std::runtime_error("expected an object");
    for (const auto& [key, value] : j.items()) {
        bool ok = false;
        for (const auto* list : allowed) ok |= std::find(list->begin(), list->end(), key) != list->end();
        if (ok) continue;
        std::string names;
        for (const auto* list : allowed) for (const std::string& n : *list) names += (names.empty() ? "" : ", ") + n;
        throw std::runtime_error("unknown property \"" + key + "\"; allowed: " + names);
    }
}

const json& batch(const json& args, const char* key) {
    const auto it = args.find(key);
    if (it == args.end() || !it->is_array() || it->empty()) throw std::runtime_error(std::string("\"") + key + "\" must be a non-empty array");
    if (it->size() > kMaxBatch) throw std::runtime_error("at most " + std::to_string(kMaxBatch) + " items per call");
    return *it;
}

// 0.30000001192092896 -> 0.3
void roundNumbers(json& j) {
    if (j.is_number_float()) j = std::round(j.get<double>() * 1e4) / 1e4;
    else if (j.is_structured()) for (json& child : j) roundNumbers(child);
}

json textResult(json value, bool isError = false) {
    std::string text;
    if (value.is_string()) text = value.get<std::string>();
    else {
        roundNumbers(value);
        text = value.dump(-1, ' ', false, json::error_handler_t::replace);
    }
    json result = {{"content", json::array({{{"type", "text"}, {"text", text}}})}};
    if (isError) result["isError"] = true;
    return result;
}

std::filesystem::path baseDir(const std::string& sceneFile) {
    return sceneFile.empty() ? std::filesystem::current_path() : MeshLibrary::toPath(sceneFile).parent_path();
}

json entityJson(const Scene& scene, int index, const std::filesystem::path& dir) {
    const Entity& e = scene.entities[static_cast<size_t>(index)];
    json          j = {{"index", index}};
    j.update(SceneJson::toJson(e, dir));
    if (e.meshId >= 0) j["size"] = SceneJson::toJson(MeshLibrary::get(e.meshId).halfExtents * 2.0f * e.scale);
    return j;
}

std::string plural(size_t n, const char* noun) { return std::to_string(n) + " " + noun + (n == 1 ? "" : "s"); }

std::string base64(const std::vector<uint8_t>& data) {
    static const char* const kChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        const size_t   n = std::min<size_t>(3, data.size() - i);
        const uint32_t v = uint32_t(data[i]) << 16 | (n > 1 ? uint32_t(data[i + 1]) << 8 : 0) | (n > 2 ? uint32_t(data[i + 2]) : 0);
        out += kChars[v >> 18 & 63];
        out += kChars[v >> 12 & 63];
        out += n > 1 ? kChars[v >> 6 & 63] : '=';
        out += n > 2 ? kChars[v & 63] : '=';
    }
    return out;
}

// Averages blocks of pixels, so thin lines survive.
CapturedImage shrink(const CapturedImage& in, int maxWidth) {
    if (in.width <= maxWidth) return in;
    CapturedImage out;
    out.width  = maxWidth;
    out.height = std::max(1, static_cast<int>(int64_t(in.height) * maxWidth / in.width));
    out.rgb.resize(size_t(out.width) * size_t(out.height) * 3);
    for (int y = 0; y < out.height; ++y) {
        const int y0 = static_cast<int>(int64_t(y) * in.height / out.height);
        const int y1 = std::max(y0 + 1, static_cast<int>(int64_t(y + 1) * in.height / out.height));
        for (int x = 0; x < out.width; ++x) {
            const int x0 = static_cast<int>(int64_t(x) * in.width / out.width);
            const int x1 = std::max(x0 + 1, static_cast<int>(int64_t(x + 1) * in.width / out.width));
            int       sum[3] = {};
            for (int sy = y0; sy < y1; ++sy) {
                const uint8_t* p = &in.rgb[(size_t(sy) * size_t(in.width) + size_t(x0)) * 3];
                for (int sx = x0; sx < x1; ++sx) for (int& c : sum) c += *p++;
            }
            const int n = (x1 - x0) * (y1 - y0);
            for (int c = 0; c < 3; ++c) out.rgb[(size_t(y) * size_t(out.width) + size_t(x)) * 3 + size_t(c)] = uint8_t(sum[c] / n);
        }
    }
    return out;
}

json tool(const char* name, const char* title, const char* description, json properties, json required, bool readOnly = false) {
    json schema = {{"type", "object"}, {"properties", properties.is_null() ? json::object() : std::move(properties)}};
    if (!required.empty()) schema["required"] = std::move(required);
    schema["additionalProperties"] = false;
    return {{"name", name},
            {"title", title},
            {"description", description},
            {"inputSchema", std::move(schema)},
            {"annotations", {{"readOnlyHint", readOnly}, {"openWorldHint", false}}}};
}

json number(const char* description, double min, double max) {
    return {{"type", "number"}, {"description", description}, {"minimum", min}, {"maximum", max}};
}
json vector3(const char* description) {
    return {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}, {"description", description}};
}
json text(const char* description) { return {{"type", "string"}, {"description", description}}; }
json flag(const char* description) { return {{"type", "boolean"}, {"description", description}}; }
json choice(const char* description, json values) { return {{"type", "string"}, {"enum", std::move(values)}, {"description", description}}; }
json entityRef() { return {{"type", {"string", "integer"}}, {"description", "Name, or index from get_scene"}}; }
json discard() { return flag("Required if there are unsaved changes, which will be lost. Ask the user first."); }

json entityProperties() {
    json shapes = json::array();
    for (int i = 0; i < kPrimitiveCount; ++i) shapes.push_back(primitiveName(static_cast<PrimitiveType>(i)));
    return {{"name", text("Unique name")},
            {"position", vector3("Centre in metres. An object of height h rests on the ground at y = h/2")},
            {"rotation", vector3("Euler angles in degrees")},
            {"scale", vector3("Size in metres along each axis: primitives are 1 m, except Torus, which is 0.3 m high")},
            {"color", vector3("sRGB, 0 to 1")},
            {"shape", choice("Primitive to use", std::move(shapes))},
            {"model", text("Path of a .obj file to use instead of a shape, absolute or relative to the scene file")},
            {"gradient", flag("Rainbow colours instead of `color`")},
            {"roughness", number("0 mirror-like, 1 matte", 0, 1)},
            {"metallic", number("0 plastic, 1 metal", 0, 1)},
            {"emissive", number("Glow strength; lights nothing else", 0, 100)},
            {"body", choice("Physics: none (no collision), static (never moves) or dynamic (falls and collides)", {"none", "static", "dynamic"})},
            {"mass", number("Kilograms", 0.01, 100000)},
            {"friction", number("Surface friction", 0, 2)},
            {"bounciness", number("0 no bounce, 1 full bounce", 0, 1)},
            {"player", flag("Controlled with WASD and Space while playing; the camera follows it. Without a shape, an upright cylinder of 0.6 x 1 x 0.6 m")},
            {"moveSpeed", number("Player speed in m/s", 0, 100)},
            {"jumpHeight", number("Player jump height in metres", 0, 100)},
            {"intensity", number("Point lights only", 0, 1000)},
            {"range", number("Point lights only: reach in metres", 0.1, 1000)}};
}

}  // namespace

const char* AgentTools::instructions() {
    return "Controls a running 3D game engine whose editor a person may be using at the same time; they see every change live.\n"
           "World: metres, Y up, ground at y = 0. Start with get_scene. After visual changes, call screenshot to check the result.\n"
           "Batch changes: each call to create_entities, update_entities or delete_entities is applied completely or not at all, and is one undo step.\n"
           "To test gameplay, use step_simulation, which advances physics by an exact time and reports what moved, then control_play with "
           "\"stop\" to restore the scene. The scene cannot be edited while playing.\n"
           "Nothing is written to disk until save_scene is called.";
}

json AgentTools::definitions() {
    json create       = entityProperties();
    create["kind"]    = choice("Default mesh", {"mesh", "pointLight"});
    json update       = entityProperties();
    update["entity"]  = entityRef();
    json createItem   = {{"type", "object"}, {"properties", create}, {"additionalProperties", false}};
    json updateItem   = {{"type", "object"}, {"properties", update}, {"required", {"entity"}}, {"additionalProperties", false}};
    const json none   = json::array();

    return json::array({
        tool("get_scene", "Get scene", "Returns all entities with their properties, the environment, the camera, and the play and file state.", {}, none, true),
        tool("screenshot", "Take screenshot", "Returns an image of the 3D viewport as the user sees it.",
             {{"full_window", flag("Include the editor's panels")}, {"max_width", {{"type", "integer"}, {"minimum", 64}, {"maximum", 1920}, {"description", "Default 1024"}}}},
             none, true),
        tool("create_entities", "Create entities",
             "Adds meshes, models, point lights or players. Omitted properties get defaults; without a position, a free spot on the ground is used. "
             "Meshes are dynamic by default, planes static. At most 16 point lights are rendered.",
             {{"entities", {{"type", "array"}, {"items", createItem}, {"minItems", 1}, {"maxItems", kMaxBatch}}}}, {"entities"}),
        tool("update_entities", "Update entities", "Changes the given properties of existing entities and leaves the others alone.",
             {{"updates", {{"type", "array"}, {"items", updateItem}, {"minItems", 1}, {"maxItems", kMaxBatch}}}}, {"updates"}),
        tool("delete_entities", "Delete entities", "Removes entities. Can be undone.",
             {{"entities", {{"type", "array"}, {"items", entityRef()}, {"minItems", 1}, {"maxItems", kMaxBatch}}}}, {"entities"}),
        tool("set_environment", "Set environment", "Changes the sun, sky, gravity and floor.",
             {{"sunAzimuth", number("Compass direction of the sun in degrees", -360, 360)},
              {"sunElevation", number("Degrees above the horizon", 1, 90)},
              {"sunColor", vector3("sRGB, 0 to 1")},
              {"sunIntensity", number("Default 1", 0, 100)},
              {"ambient", number("Strength of the sky light, default 1", 0, 100)},
              {"shadows", flag("Sun shadows")},
              {"background", vector3("Background colour, sRGB, 0 to 1")},
              {"gravity", number("m/s^2 downwards, default 9.81", -1000, 1000)},
              {"groundCollision", flag("Invisible endless floor at y = 0")}}, none),
        tool("set_camera", "Set camera", "Moves the user's viewport camera, which orbits a target point.",
             {{"focus", {{"type", {"string", "integer"}}, {"description", "Entity to frame; target and distance override it"}}},
              {"target", vector3("Point to look at")},
              {"yaw", number("Degrees: 0 looks from +Z towards -Z, 90 from +X towards -X", -36000, 36000)},
              {"pitch", number("Degrees above the target", -89, 89)},
              {"distance", number("Metres from the target", 0.2, 200)}}, none),
        tool("select_entity", "Select entity", "Highlights an entity in the editor to point it out to the user. Without an entity, clears the selection.",
             {{"entity", entityRef()}}, none),
        tool("control_play", "Control play mode", "Runs the game in real time for the user. Stopping restores the scene as it was before playing.",
             {{"action", choice("play also resumes", {"play", "pause", "stop"})}}, {"action"}),
        tool("step_simulation", "Step simulation",
             "Advances the game by an exact time, starting it if necessary, and leaves it paused. Returns the entities that moved.",
             {{"seconds", number("Simulated time", 0.01, kMaxSeconds)},
              {"move", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2},
                        {"description", "World direction [x, z] in which players walk; length 1 is full speed"}}},
              {"jump", flag("Players jump at the start")}}, {"seconds"}),
        tool("undo", "Undo", "Reverts the last edit, whether made by you or by the user.", {}, none),
        tool("redo", "Redo", "Repeats the last undone edit.", {}, none),
        tool("new_scene", "New scene", "Replaces the scene with an empty one.", {{"discard_changes", discard()}}, none),
        tool("open_scene", "Open scene", "Opens a .scene file.",
             {{"path", text("Absolute, or relative to the engine's working directory")}, {"discard_changes", discard()}}, {"path"}),
        tool("save_scene", "Save scene", "Saves the scene to its file, or to a new one.",
             {{"path", text("Only for the first save or to save a copy under a new name; must end in .scene")},
              {"overwrite", flag("Required to replace a different existing file")}}, none),
    });
}

void AgentTools::call(const std::string& name, const json& args, const Respond& respond) {
    std::string summary;
    json        result;
    try {
        const json tools = definitions();
        const auto def   = std::find_if(tools.begin(), tools.end(), [&](const json& t) { return t["name"] == name; });
        if (def == tools.end()) throw std::runtime_error("unknown tool \"" + name + "\"");
        if (readOnly && !(*def)["annotations"]["readOnlyHint"].get<bool>()) {
            throw std::runtime_error("the user has set agent access to read-only, so only get_scene and screenshot are available");
        }
        std::vector<std::string> keys;
        for (const auto& [key, value] : (*def)["inputSchema"]["properties"].items()) keys.push_back(key);
        checkKeys(args, {&keys});

        if (name == "screenshot") return screenshot(args, respond);
        result = textResult(run(name, args, summary));
    } catch (const std::exception& e) {
        summary = std::string("failed: ") + e.what();
        result  = textResult(std::string("Error: ") + e.what(), true);
    }
    respond(result, summary);
}

json AgentTools::run(const std::string& name, const json& args, std::string& summary) {
    if (name == "get_scene") { summary = "read the scene"; return getScene(); }
    if (name == "create_entities") return createEntities(args, summary);
    if (name == "update_entities") return updateEntities(args, summary);
    if (name == "delete_entities") return deleteEntities(args, summary);
    if (name == "set_camera") return setCamera(args, summary);
    if (name == "step_simulation") return stepSimulation(args, summary);
    if (name == "save_scene") return saveScene(args, summary);

    if (name == "set_environment") {
        requireEditable();
        checkKeys(args, {&kEnvironmentKeys});
        Environment env = host_.scene().environment;
        SceneJson::read(args, env);
        host_.commitEdit();
        host_.scene().environment = env;
        host_.commitEdit();
        summary = "changed the environment";
        return {{"environment", SceneJson::toJson(env)}};
    }
    if (name == "select_entity") {
        const int index        = args.contains("entity") ? findEntity(args["entity"]) : -1;
        host_.scene().selected = index;
        summary                = index < 0 ? "cleared the selection" : "selected " + host_.scene().entities[size_t(index)].name;
        return {{"selected", index < 0 ? json() : json(host_.scene().entities[size_t(index)].name)}};
    }
    if (name == "control_play") {
        const std::string action = args.value("action", "");
        if (action == "play") host_.play();
        else if (action == "pause") {
            if (!host_.isPlaying()) throw std::runtime_error("the game is not running");
            host_.pause();
        } else if (action == "stop") host_.stop();
        else throw std::runtime_error("\"action\" must be play, pause or stop");
        summary = action == "play" ? "started the game" : action == "pause" ? "paused the game" : "stopped the game";
        return state();
    }
    if (name == "undo" || name == "redo") {
        requireEditable();
        if (!(name == "undo" ? host_.undoEdit() : host_.redoEdit())) throw std::runtime_error("nothing to " + name);
        summary = name == "undo" ? "undid an edit" : "redid an edit";
        return state();
    }
    if (name == "new_scene") {
        requireNoUnsavedChanges(args);
        host_.newScene();
        summary = "started a new scene";
        return state();
    }
    if (name == "open_scene") {
        const std::string path = args.at("path").get<std::string>();
        requireNoUnsavedChanges(args);
        std::string message;
        if (!host_.openSceneFile(MeshLibrary::toUtf8(std::filesystem::absolute(MeshLibrary::toPath(path))), message)) {
            throw std::runtime_error("the scene could not be opened: " + message);
        }
        summary = "opened " + path;
        json result = getScene();
        if (!message.empty()) result["warning"] = message;
        return result;
    }
    throw std::runtime_error("unknown tool \"" + name + "\"");
}

json AgentTools::state() const {
    json j       = {{"play", !host_.isPlaying() ? "stopped" : host_.isPaused() ? "paused" : "playing"}};
    j["file"]    = host_.sceneFile().empty() ? json() : json(host_.sceneFile());
    j["unsaved"] = host_.hasUnsavedChanges();
    j["entityCount"] = host_.scene().entities.size();
    return j;
}

json AgentTools::getScene() const {
    const Scene&  scene = host_.scene();
    const Camera& cam   = host_.camera();
    const Entity* sel   = scene.selectedEntity();
    json          j     = state();
    j["selected"]       = sel ? json(sel->name) : json();
    j["camera"]         = {{"target", SceneJson::toJson(cam.target)}, {"yaw", glm::degrees(cam.yaw)},
                           {"pitch", glm::degrees(cam.pitch)},        {"distance", cam.distance}};
    j["environment"]    = SceneJson::toJson(scene.environment);
    j["entities"]       = json::array();
    for (int i = 0; i < static_cast<int>(scene.entities.size()); ++i) {
        j["entities"].push_back(entityJson(scene, i, baseDir(host_.sceneFile())));
    }
    return j;
}

int AgentTools::findEntity(const json& ref) const {
    const auto& entities = host_.scene().entities;
    if (ref.is_number_integer()) {
        const int64_t i = ref.get<int64_t>();
        if (i < 0 || i >= static_cast<int64_t>(entities.size())) throw std::runtime_error("there is no entity with index " + ref.dump());
        return static_cast<int>(i);
    }
    if (!ref.is_string()) throw std::runtime_error("an entity must be given by name or index");
    const std::string name  = ref.get<std::string>();
    int               found = -1;
    for (int i = 0; i < static_cast<int>(entities.size()); ++i) {
        if (entities[size_t(i)].name != name) continue;
        if (found >= 0) throw std::runtime_error("several entities are named \"" + name + "\"; use the index");
        found = i;
    }
    if (found < 0) throw std::runtime_error("there is no entity named \"" + name + "\"");
    return found;
}

void AgentTools::requireEditable() const {
    if (host_.isPlaying()) throw std::runtime_error("the scene cannot be changed while the game is running; use control_play with \"stop\" first");
}

void AgentTools::requireNoUnsavedChanges(const json& args) const {
    if (host_.hasUnsavedChanges() && !args.value("discard_changes", false)) {
        throw std::runtime_error("the scene has unsaved changes; save it, or ask the user whether to set discard_changes");
    }
}

namespace {

void checkName(const Scene& scene, int index) {
    const std::string& name = scene.entities[size_t(index)].name;
    if (name.empty()) throw std::runtime_error("names must not be empty");
    for (int i = 0; i < static_cast<int>(scene.entities.size()); ++i) {
        if (i != index && scene.entities[size_t(i)].name == name) throw std::runtime_error("the name \"" + name + "\" is already used");
    }
}

// Applies an edit completely, as one undo step, or not at all.
template <typename Edit>
void transaction(EngineHost& host, Edit edit) {
    host.commitEdit();
    const Scene before = host.scene();
    try {
        edit(host.scene());
    } catch (...) {
        host.scene() = before;
        throw;
    }
    host.commitEdit();
}

}  // namespace

json AgentTools::createEntities(const json& args, std::string& summary) {
    requireEditable();
    const json& items = batch(args, "entities");
    const auto  dir   = baseDir(host_.sceneFile());
    const auto  first = static_cast<int>(host_.scene().entities.size());

    transaction(host_, [&](Scene& scene) {
        const int selected = scene.selected;  // leave the user's selection alone
        for (size_t i = 0; i < items.size(); ++i) {
            try {
                const json& item  = items[i];
                const bool  light = item.is_object() && item.value("kind", "mesh") == "pointLight";
                checkKeys(item, {&kKindKey, &kCommonKeys, light ? &kLightKeys : &kMeshKeys});

                Entity      parsed;
                std::string warning;
                SceneJson::read(item, parsed, dir, warning);
                if (!warning.empty()) throw std::runtime_error(warning);

                int index;
                if (light) index = scene.addLight({host_.camera().target.x, 2.5f, host_.camera().target.z});
                else if (parsed.meshId >= 0) index = scene.addModel(parsed.meshId, host_.freeSpot(0.92f));
                else if (parsed.player && !item.contains("shape")) index = scene.addPlayer(host_.freeSpot(0.6f) + glm::vec3(0, 0.5f, 0));
                else {
                    const bool plane = parsed.type == PrimitiveType::Plane;
                    index = scene.add(parsed.type, host_.freeSpot(plane ? 2.9f : 0.92f) + glm::vec3(0, plane ? 0.001f : 0.5f, 0));
                }
                SceneJson::read(item, scene.entities[size_t(index)], dir, warning);
                checkName(scene, index);
            } catch (const std::exception& e) {
                throw std::runtime_error("entities[" + std::to_string(i) + "]: " + e.what() + " (nothing was created)");
            }
        }
        scene.selected = selected;
    });

    json created = json::array();
    for (int i = first; i < static_cast<int>(host_.scene().entities.size()); ++i) created.push_back(entityJson(host_.scene(), i, dir));
    summary = "created " + (created.size() == 1 ? host_.scene().entities.back().name : plural(created.size(), "object"));
    return {{"created", created}};
}

json AgentTools::updateEntities(const json& args, std::string& summary) {
    requireEditable();
    static const std::vector<std::string> kRef = {"entity"};
    const json&      items = batch(args, "updates");
    const auto       dir   = baseDir(host_.sceneFile());
    std::vector<int> changed;

    transaction(host_, [&](Scene& scene) {
        for (size_t i = 0; i < items.size(); ++i) {
            try {
                const json& item = items[i];
                if (!item.is_object() || !item.contains("entity")) throw std::runtime_error("\"entity\" is missing");
                if (item.contains("kind")) throw std::runtime_error("the kind of an entity cannot be changed");
                const int index = findEntity(item["entity"]);
                Entity&   e     = scene.entities[size_t(index)];
                checkKeys(item, {&kRef, &kCommonKeys, e.kind == EntityKind::PointLight ? &kLightKeys : &kMeshKeys});
                std::string warning;
                if (item.contains("shape") && !item.contains("model")) { e.meshPath.clear(); e.meshId = -1; }
                SceneJson::read(item, e, dir, warning);
                if (item.contains("model") && !warning.empty()) throw std::runtime_error(warning);
                if (item.contains("name")) checkName(scene, index);
                if (std::find(changed.begin(), changed.end(), index) == changed.end()) changed.push_back(index);
            } catch (const std::exception& e) {
                throw std::runtime_error("updates[" + std::to_string(i) + "]: " + e.what() + " (nothing was changed)");
            }
        }
    });

    json updated = json::array();
    for (int i : changed) updated.push_back(entityJson(host_.scene(), i, dir));
    summary = "changed " + (changed.size() == 1 ? host_.scene().entities[size_t(changed[0])].name : plural(changed.size(), "object"));
    return {{"updated", updated}};
}

json AgentTools::deleteEntities(const json& args, std::string& summary) {
    requireEditable();
    std::vector<int> indices;
    for (const json& ref : batch(args, "entities")) indices.push_back(findEntity(ref));
    std::sort(indices.rbegin(), indices.rend());  // from the back, so the remaining indices stay valid
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());

    json names = json::array();
    transaction(host_, [&](Scene& scene) {
        for (int i : indices) {
            names.push_back(scene.entities[size_t(i)].name);
            scene.remove(i);
        }
    });
    summary = "deleted " + (names.size() == 1 ? names[0].get<std::string>() : plural(names.size(), "object"));
    return {{"deleted", names}};
}

json AgentTools::setCamera(const json& args, std::string& summary) {
    Camera cam = host_.camera();
    if (args.contains("focus")) {
        const Entity& e = host_.scene().entities[size_t(findEntity(args["focus"]))];
        cam.focus(e.position, std::max({e.scale.x, e.scale.y, e.scale.z}) * 0.75f);
    }
    SceneJson::read(args, "target", cam.target);
    SceneJson::read(args, "distance", cam.distance, 0.2f, 200.0f);
    float yaw = glm::degrees(cam.yaw), pitch = glm::degrees(cam.pitch);
    SceneJson::read(args, "yaw", yaw, -36000.0f, 36000.0f);
    SceneJson::read(args, "pitch", pitch, -89.0f, 89.0f);
    cam.yaw        = glm::radians(yaw);
    cam.pitch      = glm::radians(pitch);
    host_.camera() = cam;
    summary        = "moved the camera";
    return {{"target", SceneJson::toJson(cam.target)}, {"yaw", yaw}, {"pitch", pitch}, {"distance", cam.distance}};
}

json AgentTools::stepSimulation(const json& args, std::string& summary) {
    const float seconds = args.at("seconds").get<float>();
    if (!(seconds >= 0.01f && seconds <= kMaxSeconds)) throw std::runtime_error("\"seconds\" must be between 0.01 and 10");
    PlayerInput input;
    if (args.contains("move")) {
        const auto move = args["move"].get<std::vector<float>>();
        if (move.size() != 2 || !std::isfinite(move[0]) || !std::isfinite(move[1])) throw std::runtime_error("\"move\" must have 2 numbers");
        input.move = {move[0], 0.0f, move[1]};
        if (glm::length(input.move) > 1.0f) input.move = glm::normalize(input.move);
    }
    input.jump = args.value("jump", false);

    const std::vector<Entity> before = host_.scene().entities;
    host_.step(seconds, input);
    const auto& after = host_.scene().entities;

    json moved = json::array();
    for (size_t i = 0; i < after.size() && i < before.size(); ++i) {
        if (glm::distance(before[i].position, after[i].position) < 1e-3f && glm::distance(before[i].rotation, after[i].rotation) < 0.05f) continue;
        moved.push_back({{"name", after[i].name},
                         {"from", SceneJson::toJson(before[i].position)},
                         {"position", SceneJson::toJson(after[i].position)},
                         {"rotation", SceneJson::toJson(after[i].rotation)}});
    }
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "simulated %.2f s", static_cast<double>(seconds));
    summary = buffer;
    return {{"play", "paused"}, {"moved", moved}};
}

json AgentTools::saveScene(const json& args, std::string& summary) {
    requireEditable();
    std::string path = host_.sceneFile();
    if (args.contains("path")) {
        std::filesystem::path file = std::filesystem::absolute(MeshLibrary::toPath(args["path"].get<std::string>())).lexically_normal();
        if (file.extension().empty()) file += ".scene";
        if (file.extension() != ".scene") throw std::runtime_error("the file name must end in .scene");
        std::error_code ec;
        const bool      same = !path.empty() && std::filesystem::equivalent(file, MeshLibrary::toPath(path), ec);
        if (!same && std::filesystem::exists(file) && !args.value("overwrite", false)) {
            throw std::runtime_error("the file already exists; set overwrite to replace it");
        }
        path = MeshLibrary::toUtf8(file);
    }
    if (path.empty()) throw std::runtime_error("the scene has not been saved before; give a path");
    std::string message;
    if (!host_.saveSceneFile(path, message)) throw std::runtime_error("the scene could not be saved: " + message);
    summary = "saved the scene";
    return {{"file", path}};
}

void AgentTools::screenshot(const json& args, const Respond& respond) {
    const int maxWidth = std::clamp(args.value("max_width", 1024), 64, 1920);
    host_.capture(args.value("full_window", false), [respond, maxWidth](const CapturedImage& image, const std::string& error) {
        if (!error.empty()) return respond(textResult("Error: " + error, true), "failed: " + error);
        const CapturedImage  small = shrink(image, maxWidth);
        std::vector<uint8_t> jpeg;
        stbi_write_jpg_to_func(
            [](void* out, void* data, int size) {
                const auto* p = static_cast<const uint8_t*>(data);
                static_cast<std::vector<uint8_t>*>(out)->insert(static_cast<std::vector<uint8_t>*>(out)->end(), p, p + size);
            },
            &jpeg, small.width, small.height, 3, small.rgb.data(), 88);
        respond({{"content", json::array({{{"type", "image"}, {"data", base64(jpeg)}, {"mimeType", "image/jpeg"}}})}}, "took a screenshot");
    });
}
