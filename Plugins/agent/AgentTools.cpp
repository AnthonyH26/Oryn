#include "agent/AgentTools.h"

#include "assets/JsonText.h"
#include "agent/EngineHost.h"
#include "animation/Animation.h"
#include "assets/Sound.h"
#include "assets/AssetDatabase.h"
#include "check/GameTest.h"
#include "check/SceneCheck.h"
#include "physics/Placement.h"
#include "project/GameTexts.h"
#include "project/Moves.h"
#include "project/Project.h"
#include "render/MeshLibrary.h"
#include "scene/Materials.h"
#include "scene/ModelParts.h"
#include "scene/Decals.h"
#include "scene/History.h"
#include "scene/Prefabs.h"
#include "runtime/Runtime.h"
#include "runtime/SavedGames.h"
#include "runtime/SharedWorld.h"
#include "runtime/TestPlayers.h"
#include "scene/Camera.h"
#include "scene/CameraDirector.h"
#include "scene/Scene.h"
#include "scene/SceneJson.h"
#include "script/Graph.h"
#include "script/Scripting.h"
#include "scene/SplitAreas.h"
#include "terrain/TerrainEdit.h"

#include <stb_image_write.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace {

using json = AgentTools::json;

constexpr size_t kMaxBatch   = 500;
constexpr float  kMaxSeconds = 10.0f;

// Checks property names against a tool's schema, including nested objects, so that misspelt ones are reported
// instead of silently ignored.
void checkKeys(const json& j, const json& schema, const std::string& path = "") {
    const json& properties = schema["properties"];
    if (!j.is_object()) throw std::runtime_error((path.empty() ? std::string("expected") : "\"" + path + "\" must be") + " an object");
    for (const auto& [key, value] : j.items()) {
        const auto known = properties.find(key);
        if (known == properties.end()) {
            std::string names;
            for (const auto& [name, unused] : properties.items()) names += (names.empty() ? "" : ", ") + name;
            throw std::runtime_error("unknown property \"" + (path.empty() ? "" : path + ".") + key + "\"; allowed: " + names);
        }
        const std::string here = path.empty() ? key : path + "." + key;
        if (known->contains("properties") && !value.is_null()) checkKeys(value, *known, here);
        if (const auto items = known->find("items"); items != known->end() && items->contains("properties") && value.is_array()) {
            for (size_t i = 0; i < value.size(); ++i) if (value[i].is_object()) checkKeys(value[i], *items, here + "[" + std::to_string(i) + "]");
        }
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

json boxJson(const WorldBox& b) { return {{"min", SceneJson::toJson(b.low)}, {"max", SceneJson::toJson(b.high)}}; }

json entityJson(const Scene& scene, entt::entity e, const std::filesystem::path& dir) {
    json j = {{"id", scene.id(e)}};
    j.update(SceneJson::toJson(scene.data(e), dir));
    if (scene.parent(e) != entt::null) {
        const Transform world = scene.world(e).asTransform();
        j["world"]            = {{"position", SceneJson::toJson(world.position)}, {"rotation", SceneJson::toJson(world.rotation)}, {"scale", SceneJson::toJson(world.scale)}};
    }
    if (const auto own = placement::box(scene, e, false)) j["box"] = boxJson(*own);
    if (scene.hasChildren(e)) if (const auto whole = placement::box(scene, e)) j["boxWithChildren"] = boxJson(*whole);
    if (const MeshRenderer* mesh = scene.find<MeshRenderer>(e); mesh && mesh->modelId >= 0) {
        const MeshLibrary::Asset& asset = MeshLibrary::get(mesh->modelId);
        j["size"]                       = SceneJson::toJson(asset.halfExtents * 2.0f * scene.world(e).scale);
        if (!asset.materials.empty()) {
            j["modelMaterials"] = json::array();
            for (const Material& m : asset.materials) j["modelMaterials"].push_back(m.name);
        }
        if (!asset.notes.empty()) j["importNotes"] = asset.notes;
        const Animator* animator = scene.find<Animator>(e);
        if (const Rig* rig = animation::rigOf(mesh, animator); rig && !rig->clips.empty()) {
            j["clips"] = json::array();
            for (const AnimationClip& c : rig->clips) j["clips"].push_back(c.name);
        }
        if (animator && !animator->clipFiles.empty()) {
            if (const auto* set = MeshLibrary::withClips(mesh->modelId, animator->clipFiles); set && !set->notes.empty()) j["clipNotes"] = set->notes;
        }
        if (const std::string playing = animation::current(scene, e); !playing.empty()) j["animationState"] = playing;
    }
    return j;
}

// In short, for an overview.
json outlineJson(const Scene& scene, entt::entity e) {
    json j = {{"id", scene.id(e)}, {"name", scene.name(e)}};
    if (scene.parent(e) != entt::null) j["parent"] = scene.id(scene.parent(e));
    if (!scene.has<UiElement>(e)) j["position"] = SceneJson::toJson(scene.world(e).position);
    j["has"] = SceneJson::keys(scene, e);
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
json vector2(const char* description) {
    return {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}, {"description", description}};
}
json choice(const char* description, json values) { return {{"type", "string"}, {"enum", std::move(values)}, {"description", description}}; }
json entityRef() { return {{"type", {"string", "integer"}}, {"description", "Name, or id from get_scene"}}; }
json discard() { return flag("Required if there are unsaved changes, which will be lost. Ask the user first."); }

json component(const char* description, json properties) {
    return {{"type", {"object", "null"}}, {"description", description}, {"properties", std::move(properties)}, {"additionalProperties", false}};
}

json objects(const char* description, const json& properties) {
    return {{"type", "array"}, {"items", {{"type", "object"}, {"properties", properties}, {"additionalProperties", false}}}, {"description", description}};
}

json animationLayer() {
    const json any   = json::object();  // no more to say about it than its name does
    const json point = {{"clip", any}, {"at", {{"description", "[x] or [x, y]"}}}};
    const json blend = {{"type", "object"}, {"description", "Mixes clips by parameters instead of `clip`, e.g. walk at [1.5] and run at [5]"},
                        {"properties", {{"x", text("Parameter")}, {"y", text("Parameter")}, {"points", objects("", point)}}}, {"additionalProperties", false}};
    return {{"name", any}, {"weight", any}, {"bone", text("Upper layers: only this bone and those beneath it")},
            {"states", objects("Starts with the first. In upper layers, a state without a clip lets the lower ones through", {{"name", any}, {"clip", any}, {"speed", any}, {"loop", any}, {"blend", blend}, {"place", {{"description", "[x, y] in the picture of the states that the user sees, 1 = a pixel; a state is 156 wide and 46 high. Without it, the editor arranges them"}}}})},
            {"transitions", objects("The first that applies is taken",
                {{"from", text("State; omitted = any")}, {"to", text("State")}, {"fade", {{"description", "Seconds, default 0.2"}}}, {"exit", {{"description", "Only after this part of the state, 1 = at its end"}}},
                 {"when", objects("All must be true: a parameter and one of the others", {{"parameter", any}, {"above", {{"type", "number"}}}, {"below", {{"type", "number"}}}, {"is", {{"type", "boolean"}}}})}})}};
}

json makeEntityProperties();
const json& entityProperties() {
    static const json properties = makeEntityProperties();
    return properties;
}

json makeEntityProperties() {
    json shapes = json::array();
    for (int i = 0; i < kPrimitiveCount; ++i) shapes.push_back(primitiveName(static_cast<PrimitiveType>(i)));
    return {{"name", text("Unique name")},
            {"parent", {{"type", {"string", "integer", "null"}}, {"description", "Name or id of the entity it is attached to, whose movement, rotation and scale it follows; null for none. May be one created earlier in the same call. An existing entity stays where it is in the world unless a position, rotation or scale is given"}}},
            {"before", {{"type", {"string", "integer"}}, {"description", "Name or id of the sibling to put it in front of in the hierarchy; the last one if omitted. Only for order"}}},
            {"space", choice("What the given position, rotation and scale are relative to: local (default) = the parent, if any; world", {"local", "world"})},
            {"position", vector3("Centre in metres. An object of height h rests on the ground at y = h/2")},
            {"rotation", vector3("Euler angles in degrees")},
            {"facing", vector3("Instead of rotation: direction in which its +Z points, with +Y as far up as possible. For a decal, the normal of the surface from raycast")},
            {"rest", {{"type", {"boolean", "string", "integer"}}, {"description", "Instead of calculating the height: true lets it down (or lifts it) onto what is below it; a name or id puts it on top of that entity, in the middle unless position is given. Uses the boxes and bodies of everything beneath it, too"}}},
            {"beside", {{"type", {"string", "integer"}}, {"description", "Name or id of an entity to put it flush with, on the given side; standing equally low and centred along that side, unless position is given. Can be combined with rest: true"}}},
            {"side", choice("Of the world, for beside. Default +x", {"+x", "-x", "+y", "-y", "+z", "-z"})},
            {"gap", number("Metres to leave between them, for beside", -1000, 1000)},
            {"scale", vector3("Size in metres along each axis: primitives are 1 m, except Torus, which is 0.3 m high. Omit it for models to keep the file's size")},
            {"mesh", component("What it looks like: a shape or a model",
                {{"shape", choice("Primitive", std::move(shapes))},
                 {"shadows", flag("Whether it casts shadows. Default true; false for what light should pass through, such as a lampshade around its light")},
                 {"block", {{"type", "object"}, {"additionalProperties", false}, {"description", "Instead of a shape: a part of a building, made from numbers in metres. Can be adjusted later by giving only what changes. Its position is its middle, so use rest: true to stand it on the ground"},
                    {"properties", {{"kind", choice("stairs and ramp lead up towards -Z; an arch is open along Z; a wall runs along X and can have openings; an outline is drawn on the ground and raised, for floors, platforms, roofs and rooms of any form", {"stairs", "ramp", "arch", "wall", "outline"})},
                                    {"size", vector3("Width, height and depth. Of a wall: length, height and thickness. Not for outlines")},
                                    {"steps", {{"type", "integer"}, {"minimum", 1}, {"maximum", BuildingBlock::kMaxSteps}, {"description", "Of stairs. Up to 0.35 m high each can be walked"}}},
                                    {"thickness", number("Of an arch, beside and above its opening", 0.01, 500)},
                                    {"height", number("Of an outline", 0.01, 1000)},
                                    {"openings", {{"type", "array"}, {"maxItems", BuildingBlock::kMaxOpenings}, {"description", "Doors (bottom 0) and windows of a wall. Replaces all of them"},
                                                  {"items", {{"type", "object"}, {"additionalProperties", false}, {"properties", {{"at", number("Its middle, along the wall from the middle of the wall", -500, 500)}, {"bottom", number("Above the foot of the wall", -100, 1000)},
                                                             {"width", number("", 0.01, 1000)}, {"height", number("", 0.01, 1000)}}}}}}},
                                    {"outline", {{"type", "array"}, {"minItems", 3}, {"maxItems", BuildingBlock::kMaxPoints}, {"description", "Corners [x, z] one after another, from the position of the entity. They may not cross"},
                                                 {"items", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}}}}}}}}},
                 {"model", text("Path of a .glb, .gltf (preferred) or .obj file to use instead of a shape, absolute or relative to the scene file; or its name in list_assets. \"house.glb#Door\" is only that part of it, see add_model_parts")}})},
            {"material", component("Material of the mesh",
                {{"color", vector3("sRGB, 0 to 1")},
                 {"gradient", flag("Rainbow colours instead of `color`")},
                 {"roughness", number("0 mirror-like, 1 matte", 0, 1)},
                 {"metallic", number("0 plastic, 1 metal", 0, 1)},
                 {"emissive", number("Glow strength; lights nothing else", 0, 100)},
                 {"imported", flag("Models only: use the materials of the file (default if it has any); `color` then tints them, and roughness, metallic and textures are ignored")},
                 {"colorMap", text("Image file, multiplied with `color`, which becomes white unless given. \"\" removes it. Paths work as for `model`")},
                 {"normalMap", text("Tangent-space normal map, +Y up as in glTF. \"\" removes it")},
                 {"metallicRoughnessMap", text("glTF layout: green = roughness, blue = metallic; multiplied with those values, which become 1 unless given. \"\" removes it")},
                 {"occlusionMap", text("Red = how much light of the sky reaches cracks. \"\" removes it")},
                 {"emissiveMap", text("The colours in which it glows, times `emissive`, which becomes 1 if it was 0. \"\" removes it")},
                 {"tiling", number("Texture repetitions, default 1", 0.01, 1000)},
                 {"mirror", flag("Reflects the scene, for flat things only: the large side of a thin box, or a Plane. Looks like a mirror with metallic 1, roughness 0.05 and a white color; like a polished floor with metallic 0 and roughness 0.1 to 0.4. Draws the scene once more for each plane, and only the 1 to 4 largest in view (by picture quality) do it: use it sparingly")},
                 {"opacity", number("Default 1. Glass: 0.05 to 0.3, with refraction 1.5 and roughness 0.05 (more = frosted); color then tints what is behind", 0, 1)},
                 {"refraction", number("How much what is behind it is bent: 1 (default) not at all, 1.33 water, 1.5 glass", 1, 3)},
                 {"clarity", number("Metres that one can see into it, after which its color covers all. Water: opacity 0, clarity 2 to 10, refraction 1.33, roughness 0.05, waves 0.3, on a Plane; with mirror for calm water. 0 (default) = any distance", 0, 10000)},
                 {"waves", number("Small moving waves on its upper side: 0 (default) none, 0.3 a lake, 1 rough. They bend light, but the surface stays flat", 0, 1)},
                 {"pattern", choice("On top of the material without a texture, also on the materials of models. Dirt: patches, amount 0.35, sharpness 0.2. Rust: patches, color [0.42,0.2,0.1], sharpness 0.7, height 0.002. Snow or moss: patches, upward 1, amount 0.7 to 1, height 0.02. Marble: veins, amount 0.3, sharpness 0.3, patternRoughness like roughness. Terrazzo, pebbles: specks. Large soft patches of nearly the same color keep big surfaces from looking dull. Default none", {"none", "patches", "veins", "specks"})},
                 {"patternColor", vector3("sRGB, 0 to 1")}, {"patternAmount", number("How much of the surface it covers, default 0.5", 0, 1)}, {"patternSize", number("Metres, default 1", 0.001, 1000)}, {"patternSharpness", number("Of its edges, default 0.6; 0 = like clouds", 0, 1)},
                 {"patternRoughness", number("Default 0.9", 0, 1)}, {"patternMetallic", number("Default 0", 0, 1)}, {"patternHeight", number("Metres that it seems to stand out, default 0; negative = deeper", -1, 1)}, {"patternUpward", number("1 = only where the surface faces up; default 0 = everywhere", 0, 1)},
                 {"scatter", number("Light that passes through it, also on models: 0 (default) none, 0.5 skin, 0.8 wax, jade and leaves. Best seen with a light behind it that has shadows", 0, 1)}, {"scatterColor", vector3("sRGB, of that light. Default [1,0.38,0.22] for skin; else about the own color")},
                 {"scatterDepth", number("Metres that it gets into it: default 0.02 for skin, 0.05 to 0.2 for wax and leaves", 0.0001, 100)},
                 {"file", text("Shares the material of this .material file; give no other values with it. Changing values of an entity that has one changes the file and everything that uses it. \"\" gives the entity its own copy. See the tool material")}})},
            {"light", component("Light at the entity",
                {{"type", choice("Default point. spot (a cone) and directional (evenly; the oldest one is the sun) shine along the entity's -Z: rotation [-90,0,0] is straight down, [0,0,0] towards -Z", {"point", "spot", "directional"})},
                 {"color", vector3("sRGB, 0 to 1")},
                 {"intensity", number("Default 4; for directional, 1 is a normal sun", 0, 1000)},
                 {"range", number("Reach in metres, default 8; not for directional", 0.1, 1000)},
                 {"angle", number("Spot only: whole cone in degrees, default 50", 1, 170)},
                 {"softness", number("Spot only: 0 sharp edge, 1 fades from the centre, default 0.3", 0, 1)},
                 {"shadows", flag("Default true. There are 48 shadow maps for the lights in view: point uses 6, the others 1")},
                 {"size", number("Of the lamp in metres, such as 0.1 for a bulb and 0.5 for a large shade; directional: degrees in the sky, 0.5 is the real sun, 1 is what new suns have, 5 a hazy day. Shadows are sharp where things touch and get softer farther away. Default 0 = equally soft everywhere, which is faster", 0, 20)}})},
            {"animation", component("Moves a model that has clips; added by itself to those. Give clip, speed and loop to play one clip, or layers for a state machine. Lists replace the old ones. See get_model for clips, bones and morph targets",
                {{"preset", choice("Sets up everything here for a character, from its clips with such names: standing, walking, running and jumping by how it moves, feet on the ground. Other properties given are applied on top", {"locomotion"})},
                 {"clipFiles", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Further .glb or .gltf files whose clips can be used, for the same bones by name. Paths work as for `model`. Clips are then called like the file or, if it has several, \"file/clip\""}}},
                 {"rootMotion", flag("Default false. true: clips that lead somewhere (`travels` in get_model), such as a roll, move the entity itself; players do not follow the controls meanwhile")},
                 {"clip", text("Name of a clip; \"\" = the first one")},
                 {"speed", number("Of this clip, default 1; negative = backwards", -100, 100)},
                 {"loop", flag("Default true")},
                 {"parameters", objects("Values that decide between states",
                    {{"name", json::object()}, {"kind", choice("Default number", {"number", "bool", "trigger"})}, {"value", json::object()},
                     {"source", text("Fills it automatically: \"speed\" (horizontal, m/s), \"verticalSpeed\", \"grounded\" (stands on something), \"crouching\" (players), or \"input:\" and an action such as \"input:Jump\"; without one, game code or change_game sets it")}})},
                 {"layers", objects("Played on top of each other. The first covers the whole body", animationLayer())},
                 {"events", objects("Reported when a clip reaches a time, e.g. for footsteps", {{"clip", json::object()}, {"time", {{"description", "Seconds"}}}, {"name", json::object()}})},
                 {"ik", objects("Bends limbs after the clips",
                    {{"kind", choice("reach: hand to target; look: head towards target; ground: foot onto the floor below, only while playing", {"reach", "look", "ground"})}, {"bone", json::object()},
                     {"target", {{"description", "Entity"}}}, {"weight", json::object()}})},
                 {"morphs", {{"type", "object"}, {"description", "Weights of morph targets by name, 0 to 1, e.g. {\"smile\": 0.5}"}}}})},
            {"sound", component("Plays a sound file while the game runs",
                {{"file", text(".wav, .ogg, .mp3 or .flac, absolute or relative to the scene file, or its name in list_assets")},
                 {"start", choice("When it plays. game (default): from the start of the game, or when the entity is created. collision: when something hits the entity, louder if harder. enter: when something enters its trigger area. animation: with an event of its animation. code: only when told to. The entity may also be the parent, so that one can have several sounds", {"game", "collision", "enter", "animation", "code"})},
                 {"event", text("animation only: name of the event; \"\" = any")},
                 {"volume", number("Default 1", 0, 10)},
                 {"pitch", number("Default 1; 2 is an octave higher and twice as fast", 0.05, 10)},
                 {"loop", flag("Default false")},
                 {"group", text("Whose volume also applies: Effects (default), Music, Speech or another one of set_environment")},
                 {"spatial", flag("Default true: comes from the entity and fades with the distance. false: heard everywhere, such as music")},
                 {"fullDistance", number("Metres up to which it has its full volume, default 2", 0.01, 10000)},
                 {"range", number("Metres from which on it cannot be heard, default 30", 0.1, 100000)}})},
            {"network", component("For projects with multiplayer (see set_project): the entity is the same for everybody. The server decides about it and runs its scripts; the others see it move, with its animations and all changes of its components, also when a script on the server creates or destroys it. Attributes that a script lists in `shared` reach everybody. The same goes for everything beneath it. It can belong to a player, who then moves its player component without delay, and whose keys its scripts get from self.entity.input: a script on the server sets the owner when somebody joins",
                {{"movement", flag("Default true: its place, rotation and scale")}, {"animation", flag("Default true: states and parameters of its animation")},
                 {"owner", {{"type", "integer"}, {"minimum", 0}, {"description", "While playing: the number of the player it belongs to, see multiplayer; 0 = the server"}}},
                 {"stays", flag("Default false: it is removed when its owner leaves; true: it belongs to the server again")}})},
            {"scripts", component("Game code in Python that the entity runs while playing; see get_script_api",
                {{"files", {{"type", "array"}, {"maxItems", 100}, {"description", "Replaces the whole list"},
                            {"items", {{"type", "object"}, {"required", {"file"}}, {"additionalProperties", false},
                                       {"properties", {{"file", text(".py or .graph, absolute or relative to the scene file; see list_assets")},
                                                       {"values", {{"type", "object"}, {"description", "Properties of the script (see read_script) that differ from its defaults: numbers, texts, true/false, [x, y, z], {\"entity\": name or id}, or for a list {\"list\": [...]} with several of one of these"}}}}}}}}}})},
            {"listener", component("The game is heard from here, instead of from the camera", json::object())},
            {"attachment", component("Follows a bone of its parent, such as a sword a hand. position, rotation and scale are then relative to the bone", {{"bone", text("Name from get_model")}})},
            {"rigidBody", component("Collides while playing, in the shape of the mesh; without a mesh, as an invisible box of size `scale`",
                {{"type", choice("static never moves, dynamic falls and can be pushed, trigger is an area that things pass through and that reports what enters and leaves (see step_simulation). Bodies beneath a dynamic one become part of it and move with it, whatever their type", {"static", "dynamic", "trigger"})},
                 {"mass", number("Kilograms", 0.01, 100000)},
                 {"friction", number("Surface friction", 0, 2)},
                 {"bounciness", number("0 no bounce, 1 full bounce", 0, 1)},
                 {"layer", text("Collision layer, default \"Default\"; see collisionLayers in set_environment")},
                 {"shape", choice("What it collides as. mesh (default): like the mesh (within 1 cm above 2,000 triangles), or its convex hull if dynamic. hull: always the convex hull. Simple shapes are faster and roll and slide better. Check with collision_shapes of screenshot", {"mesh", "box", "sphere", "capsule", "cylinder", "hull"})},
                 {"shapeSize", vector3("Not for mesh: as parts of the size of the entity, default [1,1,1] = just as large. The trunk of a tree: a cylinder with [0.15,1,0.15]")},
                 {"shapeOffset", vector3("Not for mesh: from the middle of the entity, also as parts of its size; [0,-0.25,0] is a quarter of its height lower")},
                 {"shapeAxis", choice("capsule and cylinder: along which axis of the entity it lies, default y", {"x", "y", "z"})},
                 {"lockMove", text("dynamic: directions of the world in which it cannot move, such as \"z\" for a game seen from the side; \"\" = free")},
                 {"lockTurn", text("dynamic: axes of the world around which it cannot turn; \"xz\" stays upright, \"xyz\" never turns")}})},
            {"joint", component("Connects the rigidBody of the entity (or of the one it is part of) with another one. They keep their place relative to each other from the start of the game, except for what the type allows. A car: wheels with hinges, axis along the axle, motor speed",
                {{"type", choice("hinge (default) turns around axis, slider moves along it, ball turns freely around anchor, spring keeps the distance between anchor and targetAnchor, fixed is glued", {"fixed", "hinge", "slider", "ball", "spring"})},
                 {"target", {{"type", {"string", "integer", "null"}}, {"description", "Name or id of the other entity; null = the world"}}},
                 {"anchor", vector3("Where the joint is: metres from the centre of the entity, turned with it. For a door, its edge")},
                 {"axis", vector3("Direction, turned with the entity; default [0,1,0]")},
                 {"limited", flag("hinge, slider: only from min to max; true if these are given")},
                 {"min", number("Degrees or metres from the start, 0 or less", -100000, 0)}, {"max", number("0 or more", 0, 100000)},
                 {"motor", choice("hinge, slider: off (default), speed = keeps `speed`, position = goes to `goal` like a spring, for doors, steering and suspensions", {"off", "speed", "position"})},
                 {"speed", number("Degrees or metres per second", -100000, 100000)}, {"goal", number("Degrees or metres from the start", -100000, 100000)},
                 {"force", number("The most that the motor can do in N or Nm; 0 (default) = no limit", 0, 1e9)}, {"friction", number("N or Nm that slow it down, default 0", 0, 1e9)},
                 {"stiffness", number("spring, and motor position: swings per second, default 2; 0 = rigid", 0, 30)}, {"damping", number("0 swings forever, 1 not at all; default 0.5", 0, 10)},
                 {"targetAnchor", vector3("spring: the other end, from the centre of the target or in the world")}, {"length", number("spring: metres; 0 (default) = as at the start", 0, 100000)},
                 {"breakForce", number("N at which it breaks and is gone, with the event jointBreak; 0 (default) = never", 0, 1e9)},
                 {"collide", flag("Whether the two can touch each other, default false")}})},
            {"player", component("Controlled with WASD, Space, Shift (sprint), C (crouch) and Alt (walk) while playing. Climbs stairs and slopes. Models with a skeleton collide as an upright capsule. Seen by an orbiting view unless the scene has a camera",
                {{"moveSpeed", number("m/s, default 5. New players that are characters get the speeds that suit their clips", 0, 100)},
                 {"sprintSpeed", number("m/s while the action Sprint is held, default 8", 0, 100)}, {"walkSpeed", number("m/s while Walk is held, default 1.5", 0, 100)},
                 {"crouchSpeed", number("m/s while Crouch is held, default 2", 0, 100)}, {"crouchHeight", number("Part of its height that is left when crouching, default 0.65. It stays down where there is no room to stand up", 0.2, 1)},
                 {"acceleration", number("m/s² to start, stop and change direction, default 40", 0.1, 10000)}, {"airControl", number("Part of the acceleration that is left in the air, default 0.3", 0, 1)},
                 {"jumpHeight", number("Metres, default 1.2", 0, 100)}, {"jumpBuffer", number("Seconds before landing in which pressing jump still counts, default 0.12", 0, 1)},
                 {"coyoteTime", number("Seconds after walking over an edge in which it can still jump, default 0.1", 0, 1)},
                 {"stepHeight", number("Metres; walks up steps of up to this height, default 0.35", 0, 10)}, {"maxSlope", number("Degrees; slides down what is steeper, default 50", 0, 89)},
                 {"pushForce", number("Newtons against dynamic bodies in its way, default 300", 0, 1000000)},
                 {"turnSpeed", number("Degrees per second at which it turns its +Z to where it walks; default 0 = keeps its direction, but 720 for new players that are characters", 0, 100000)}})},
            {"ui", component("A part of the game's menus and displays, over the picture. It lies within its parent, if that has a ui too, and otherwise on the screen, which is 1080 units high whatever its size (and usually 1920 wide). A menu is a panel with buttons as children, which it puts in a column. The kind sets fitting looks and a size. Clicks cause the event click, and on_click in a script of the button or anything above it. While something can be clicked, the pointer is free and the mouse doesn't turn the view. See get_ui",
                {{"kind", choice("Default panel. A bar shows a value; a slider and a toggle change theirs. A field is a text that the player writes: on_change, and on_click after Enter", {"panel", "text", "image", "button", "slider", "toggle", "bar", "field"})},
                 {"visible", flag("Default true; with everything in it")}, {"enabled", flag("Default true; otherwise it is dim and doesn't react")},
                 {"order", {{"type", "integer"}, {"description", "Higher ones are in front, or come later in a column; default 0: as in the hierarchy"}}},
                 {"anchor", vector2("Where in the parent or on the screen: [0,0] upper left corner, [0.5,0.5] centre (default), [1,1] lower right corner. In a column, only the first number counts, in a row the second")},
                 {"offset", vector2("Units to the right and down from there")}, {"size", vector2("Width and height in units; 0 = as large as its contents")},
                 {"stretch", vector2("Added to the size: this part of the parent's width and height, so [1,1] fills it; along a column or row its share of the room that is left")},
                 {"layout", choice("How those within it are placed: each by its anchor and offset, or one after the other (default for panels: column)", {"free", "column", "row"})},
                 {"gap", number("Between those in a column or row", -10000, 10000)}, {"padding", number("Around the contents or text", 0, 10000)},
                 {"color", vector3("sRGB, 0 to 1: background, or tint of the image")}, {"opacity", number("Of the background or image", 0, 1)}, {"radius", number("Of the corners", 0, 10000)},
                 {"text", text("On anything; may have several lines")}, {"textColor", vector3("sRGB, 0 to 1")}, {"fontSize", number("Default 32", 1, 1000)}, {"font", text("A font file (.ttf, .otf); paths work as for `model`. \"\" = the font of the engine. Characters that a font lacks come from others, so any language can be shown that is written from left to right")},
                 {"scroll", flag("For panels of a fixed height (or width, for a row): if there is more in it than fits, players can scroll with the wheel, a bar, keys and gamepads. A list is a panel with this, a size and any number of children")},
                 {"scrolled", number("How far, in units from the start; more than there is means the end", 0, 1e9)}, {"align", choice("Of the text", {"left", "center", "right"})},
                 {"image", text("Image file; paths work as for `model`")},
                 {"value", {{"type", {"number", "boolean"}}, {"description", "Of a slider or bar, from min to max; of a toggle, true or false"}}}, {"min", number("Default 0", -1e9, 1e9)}, {"max", number("Default 1", -1e9, 1e9)},
                 {"step", number("Slider: only multiples of this; 0 = any value", 0, 1e9)}, {"fillColor", vector3("sRGB: of a bar or slider up to its value, or of a toggle that is on")},
                 {"setting", text("Shows and changes this setting of the player by itself, without a script; see set_project. slider: a number, toggle: on or off, button: the next of several, or \"key:Jump/Space\" (action and key of the input mapping) to wait for another key, \"defaults\" to set everything back, \"close\" to hide the menu that it is in; text and bar: only show it. \"\" = none. add_settings_menu makes a whole menu of these")}})},
            {"particles", component("Sends out particles along the +Y of the entity: fire, smoke, sparks, and with other values rain, snow, dust or explosions. The effect sets everything else to what suits it. Fire does not light its surroundings, so give the entity a light as well. For something short, such as a hit: rate 0 and a burst, or in a script entity.burst(count)",
                {{"effect", choice("Default fire", {"fire", "smoke", "sparks"})}, {"active", flag("Default true. false: sends out no more; those that are there live on")},
                 {"rate", number("Per second", 0, 100000)}, {"burst", {{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}, {"description", "So many at once when it becomes active"}}},
                 {"duration", number("Seconds after which it stops; 0 = never", 0, 1e6)}, {"warm", flag("Starts as if it had been running for a while")},
                 {"lifetime", number("Seconds that a particle lives, at most", 0.02, 120)}, {"variation", number("How much lifetimes, speeds and sizes differ", 0, 1)},
                 {"area", vector3("Metres: the box around the entity in which they start; multiplied by its scale")}, {"speed", number("m/s", 0, 1000)},
                 {"spread", number("Degrees: whole angle of the cone; 360 = in all directions", 0, 360)}, {"gravity", number("1 = falls like everything else, negative = rises", -100, 100)},
                 {"drag", number("How fast the air slows them down, per second", 0, 100)}, {"turbulence", number("m/s²: swirls them around", 0, 1000)},
                 {"hit", choice("When they hit a surface that is in the picture: nothing = they go through it (default), bounce (default of sparks), stick = they stay there, such as snow, vanish, such as rain", {"nothing", "bounce", "stick", "vanish"})},
                 {"bounce", number("How much of their speed they keep, default 0.4", 0, 1)},
                 {"size", number("Metres, at first", 0, 1000)}, {"endSize", number("Metres, at last", 0, 1000)},
                 {"stretch", number("Seconds: they are as long as the way they go in this time, such as 0.03 for sparks and rain", 0, 10)}, {"spin", number("Degrees per second, at most", 0, 10000)},
                 {"color", vector3("sRGB, 0 to 1, at first")}, {"endColor", vector3("sRGB, 0 to 1, at last")}, {"opacity", number("They always fade out at the end", 0, 1)},
                 {"fadeIn", number("Part of the life in which they appear", 0, 1)}, {"brightness", number("Multiplies the colours", 0, 1000)},
                 {"additive", flag("true: adds its light to what is behind it, like fire; false: covers it, like smoke")}, {"lit", flag("By the lights of the scene; without any it is black")},
                 {"detail", number("0 = smooth and round, 1 = ragged", 0, 1)}, {"attached", flag("The particles move along with the entity")},
                 {"texture", text("Image file instead of the round spot; paths work as for `model`; \"\" = none")}})},
            {"decal", component("Puts the material of the entity onto the surfaces within its box, without a mesh: dirt, signs, cracks, markings. The colorMap says with its opacity where something is. Position: a point of the surface, facing: its normal (see raycast), "
                                "scale: width, height and depth of the box in metres, default [1, 1, 0.5]. With a parent that moves, it only covers that",
                {{"opacity", number("Default 1", 0, 1)}, {"angle", number("Degrees, default 70: surfaces that are turned away further are not covered", 1, 90)}, {"distance", number("Metres from which on it is not seen; 0 (default) = never", 0, 100000)},
                 {"order", {{"type", "integer"}, {"minimum", -1000}, {"maximum", 1000}, {"description", "Higher ones cover lower ones. Default 0"}}}, {"moving", flag("Also covers whatever moves through its box, such as players. Default false")}})},
            {"tags", {{"type", {"array", "null"}}, {"items", {{"type", "string"}}}, {"maxItems", 100}, {"description", "What it is, such as [\"enemy\"], for scripts to find all of a kind: game.tagged(\"enemy\"). Replaces those that it has"}}},
            {"hidden", component("In the editor, the entity and everything beneath it is not drawn and cannot be clicked, so that it is not in the way: {} hides, null shows it. Games show it, and pictures through cameras of the scene, too.", json::object())},
            {"area", component("For large worlds: in a game, what is beneath this entity is only in the scene while the camera or a player is near; its files are loaded in the background, and freed afterwards. Its scripts pause meanwhile and keep their values. The editor always shows everything. The tool `split_into_areas` makes them for a whole scene",
                {{"distance", number("Metres from the outermost things in it, default 150", 1, 100000)}})},
            {"terrain", component("Ground with hills and several materials, around the entity. A new one is flat and 255 m long, and gets a static rigidBody. The tool `terrain` shapes and paints it",
                {{"tiles", {{"type", "integer"}, {"minimum", 1}, {"maximum", TerrainData::kMostTiles}, {"description", "Along each side, default 4; one has 64 heights along its side. With another number, the landscape around the middle stays"}}},
                 {"spacing", number("Metres from one height to the next, default 1: the terrain is (64 * tiles - 1) * spacing long. 2 for large landscapes, 0.5 for fine ones", 0.05, 50)},
                 {"layers", {{"type", "array"}, {"minItems", 1}, {"maxItems", TerrainData::kLayers}, {"description", "All its materials; what is not painted has the first. Default: Grass, Rock, Earth, Sand, without textures. Those with a name that is there already keep what is not given"},
                             {"items", {{"type", "object"}, {"required", {"name"}}, {"additionalProperties", false}, {"properties", {{"name", text("Such as Snow")}, {"color", vector3("sRGB, 0 to 1; multiplied with the texture, so white for one with its own colours")},
                                        {"colorMap", text("Image file; paths work as for `model`")}, {"normalMap", text("OpenGL style normal map")}, {"metallicRoughnessMap", text("Green = roughness, blue = metallic")},
                                        {"size", number("Metres after which the textures repeat, default 4", 0.05, 1000)}, {"roughness", number("Default 0.95", 0, 1)}, {"metallic", number("Default 0", 0, 1)},
                                        {"variation", number("How much brighter and darker some places are, default 0.35", 0, 1)}}}}}}},
                 {"plants", {{"type", "array"}, {"maxItems", Terrain::kMostPlants}, {"description", "All kinds of plants on it. They stand at places that follow from these numbers, so no entity is needed for each one. Those with a name that is there already keep what is not given; [] removes all"},
                             {"items", {{"type", "object"}, {"required", {"name"}}, {"additionalProperties", false}, {"properties", {{"name", text("Such as Meadow")}, {"kind", choice("Default grass. The defaults of the others suit the kind", {"grass", "tree", "conifer", "bush", "rock", "model"})},
                                        {"model", text("kind model: file, as for `model`")}, {"layer", text("Name of the material that they grow on; painting with it makes them grow, with another one vanish. \"\" (default) = all")},
                                        {"amount", number("So many on 100 m², where they grow. Default for grass 1600, for trees 0.4, bushes 1.5; other than grass at most 100", 0, 10000)}, {"height", number("Metres. Default for grass 0.35, trees 8, conifers 12, bushes 1.1, rocks 0.8, a model 0 = its own size", 0, 200)},
                                        {"variation", number("How much their heights differ", 0, 0.95)}, {"color", vector3("sRGB; multiplied with the colours of a model")}, {"tipColor", vector3("Of grass, sRGB")}, {"maxSlope", number("Degrees; none on steeper ground", 0, 90)},
                                        {"patches", number("Only on this part of the ground, in irregular patches such as woods; 1 = everywhere", 0, 1)}, {"wind", number("How much the wind of the scene moves them, 1 = usual", 0, 10)},
                                        {"distance", number("Metres up to which they are seen. Less is faster: grass 70, trees 700", 1, 10000)}, {"trunk", number("Metres: the radius that is solid for bodies and characters; 0 = one can walk through. Not for grass. Default for trees 0.25, rocks 0.5", 0, 50)},
                                        {"seed", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000000000}, {"description", "Another number puts them at other places"}}}}}}}}}})},
            {"navigator", component("Walks by itself, climbing stairs and avoiding others: to where change_game (goTo) or a script (entity.go_to) sends it, or after target. The way is found on the ground and on static bodies; see find_path. For characters such as enemies; the keyboard doesn't control it. New models with walking clips get suitable animations and speed. When it is there: event arrive",
                {{"speed", number("m/s, default 3.5", 0, 100)}, {"acceleration", number("m/s², default 20", 0.1, 10000)}, {"turnSpeed", number("Degrees per second at which its +Z turns to where it walks, default 720; 0 = keeps its direction", 0, 100000)},
                 {"stopDistance", number("Metres from the goal at which it stops, default 0.3", 0, 1000)},
                 {"target", {{"type", {"string", "integer", "null"}}, {"description", "Name or id of an entity that it follows all the time; null = none"}}},
                 {"avoid", flag("Default true: walks around others who walk")}})},
            {"camera", component("Shows the game while playing. For a cutscene, use several fixed cameras with startTime and duration; the camera that started last is used",
                {{"mode", choice("fixed (default): at the entity, looking along its -Z. follow: target + offset, looking at the target. firstPerson: at target + offset, turned with the mouse, target hidden. thirdPerson: orbits target + offset. The entity's rotation is where the last two look at first", {"fixed", "follow", "firstPerson", "thirdPerson"})},
                 {"target", {{"type", {"string", "integer", "null"}}, {"description", "Name or id of the entity to follow or, if fixed, to keep turning towards. null: the player, or nothing if fixed"}}},
                 {"offset", vector3("From the target, in world directions. Set by mode if omitted")},
                 {"distance", number("thirdPerson only, default 5", 0.1, 1000)},
                 {"avoidWalls", flag("thirdPerson only, default true: comes closer while a static body is in between")},
                 {"focus", {{"type", {"string", "integer", "null"}}, {"description", "thirdPerson only: name or id of an entity that the view keeps in sight by itself, such as an enemy that is locked on. null (default): the player turns the view"}}},
                 {"sensitivity", number("firstPerson and thirdPerson: how far the mouse or stick turns the view, default 1", 0.01, 100)},
                 {"invertX", flag("Turns the other way, default false")}, {"invertY", flag("Looks up when the mouse is moved down, or down when the stick is pushed up; default false")},
                 {"fov", number("Vertical field of view in degrees, default 60", 1, 170)},
                 {"near", number("Default 0.05", 0.001, 100)},
                 {"far", number("Default 500", 0.1, 100000)},
                 {"orthographic", number("Without perspective, as in a map or a 2D game: so many metres from the top to the bottom of the picture, instead of fov. 0 (default) = with perspective", 0, 100000)},
                 {"picture", text("Name. The camera then never shows the game by itself, but draws what it sees into a picture, for screens, mirrors at a corner and minimaps: use \"camera:NAME\" in the place of an image file, as colorMap or emissiveMap of a material or image of a ui. Drawn only while something in view uses it. \"\" = none")},
                 {"pictureWidth", {{"type", "integer"}, {"description", "Pixels, default 512. Small ones are faster"}, {"minimum", 16}, {"maximum", 4096}}},
                 {"pictureHeight", {{"type", "integer"}, {"description", "Pixels, default 512"}, {"minimum", 16}, {"maximum", 4096}}},
                 {"pictureRate", number("Times per second; 0 (default) = in each frame. 10 to 20 are often enough, and faster", 0, 1000)},
                 {"automatic", flag("Default true: takes over by itself at startTime. false: only through view_camera")},
                 {"startTime", number("Seconds after the start of the game, default 0", 0, 100000)},
                 {"duration", number("Seconds until the camera before it returns; 0 (default) = until another one starts", 0, 100000)},
                 {"blend", number("Seconds to glide here from the previous camera; 0 (default) = cut", 0, 1000)}})}};
}

json gameItem(bool existing) {
    json properties = entityProperties();
    if (existing) {
        properties["entity"] = entityRef();
        for (const char* key : {"before", "rest", "beside", "side", "gap"}) properties.erase(key);
    }
    properties["velocity"]        = vector3("m/s in world directions");
    properties["angularVelocity"] = vector3("Radians per second around the world axes");
    properties["play"]            = text("Animation state or clip to fade to at once");
    properties["fade"]            = number("Seconds for play, default 0.2", 0, 60);
    properties["parameters"]      = {{"type", "object"}, {"description", "Animation parameters to set, by name: numbers or true/false"}};
    properties["playSound"]       = flag("true plays its sound from the beginning, false stops it");
    properties["goTo"]            = {{"type", {"array", "null"}}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}, {"description", "Sends an entity with a navigator to this place in the world; null stops it"}};
    properties["burst"]           = {{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}, {"description", "So many particles at once, from an entity with particles"}};
    properties["impulse"]         = vector3("Push in newton seconds: the speed changes by impulse / mass");
    json item = {{"type", "object"}, {"properties", std::move(properties)}, {"additionalProperties", false}};
    if (existing) item["required"] = {"entity"};
    return item;
}

json inputAction() {
    return {{"type", "object"},
            {"properties", {{"name", text("Unique name")},
                            {"kind", choice("button (default): on or off. axis: -1 to 1. stick: two directions", {"button", "axis", "stick"})},
                            {"bindings", {{"type", "array"}, {"description", "Replaces all triggers of the action"},
                                          {"items", {{"type", {"string", "object"}}, {"description", "Name from get_input, or an object"},
                                                     {"properties", {{"source", text("Name from get_input")},
                                                                     {"direction", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 1}, {"maxItems", 2},
                                                                                    {"description", "What it stands for. axis: [1] or [-1]; stick: [right, forward]. Default [1]"}}}}}}}}}}},
            {"required", {"name"}},
            {"additionalProperties", false}};
}

std::string lowerCase(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

const char* AgentTools::instructions() {
    return "Controls a running 3D game engine whose editor a person may be using at the same time; they see every change live.\n"
           "World: metres, Y up, ground at y = 0. Entities are made of components (mesh, material, animation, light, rigidBody, joint, player, navigator, camera, sound, listener, attachment, ui, particles, terrain, scripts), which can be combined freely, and can have a parent; their position, rotation and scale are then relative to it. An entity without components can group others. Start with get_scene. After visual changes, call screenshot to check the result.\n"
           "Batch changes: each call to create_entities, update_entities or delete_entities is applied completely or not at all, and is one undo step.\n"
           "To test gameplay, use step_simulation, which advances physics by an exact time and reports what moved, then control_play with "
           "\"stop\" to restore the scene. The scene cannot be edited while playing, but change_game acts on the running game. saved_games keeps a moment of it to go on from there again.\n"
           "Use list_assets to find models, textures and sounds, and preview_asset to look at one before using it.\n"
           "Game logic is written in Python: read get_script_api, then use write_script, give the file to an entity with its scripts component, and try it with "
           "step_simulation, which reports what scripts print and their errors. Changed scripts take effect at once, even while playing.\n"
           "A game is a project: a file <name>.oryn with its settings, and beside it its assets and scenes. Scripts go from one scene to another with game.load_scene. build_game makes a program of it that runs without the editor; save the scene before.\n"
           "Nothing is written to disk until save_scene is called, except by write_script and the tools for projects.";
}

namespace {
json makeDefinitions() {
    const json create = entityProperties();
    json       update = create;
    update["entity"]  = entityRef();
    json createItem   = {{"type", "object"}, {"properties", create}, {"additionalProperties", false}};
    json updateItem   = {{"type", "object"}, {"properties", update}, {"required", {"entity"}}, {"additionalProperties", false}};
    const json none   = json::array();

    return json::array({
        tool("get_scene", "Get scene", "Returns the entities with their properties, each directly followed by its children, the environment, the camera, and the play and file state. box is the space that an entity takes up in the world, for example to put something beside it. In large scenes, begin with outline, or use the filters; they can be combined.",
             {{"outline", flag("Only id, name, parent, position in the world and the names of the components, and no environment")}, {"search", text("Only entities whose name contains this")},
              {"has", {{"type", "array"}, {"items", {{"type", "string"}, {"enum", SceneJson::keys()}}}, {"description", "Only entities with all of these components"}}}, {"tag", text("Only entities with this tag")},
              {"beneath", {{"type", {"string", "integer"}}, {"description", "Only this entity and everything beneath it"}}},
              {"near", {{"type", {"array", "string", "integer"}}, {"items", {{"type", "number"}}}, {"description", "Only entities that reach within `radius` of this place or entity"}}}, {"radius", number("Metres, default 5", 0, 100000)}, {"offset", {{"type", "integer"}, {"minimum", 0}, {"description", "Skip this many"}}},
              {"limit", {{"type", "integer"}, {"minimum", 0}, {"maximum", 5000}, {"description", "Default 500; \"omitted\" tells how many more there are"}}}},
             none, true),
        tool("get_performance", "Get performance",
             "Returns frame rate, CPU and GPU time per frame in milliseconds, how much is drawn, and memory use. Averages and counts of the last half second.", {}, none, true),
        tool("set_quality", "Set picture quality", "Chooses how well the user's viewport is drawn, for example to see what a game looks like on weak computers, or how much time it takes; see get_performance. It is not saved in the scene or game: what players can choose is the setting quality in set_project.",
             {{"quality", choice("Automatic suits the graphics card", {"Automatic", "Low", "Medium", "High", "Very high"})},
              {"steady", flag("Default stays as it is, at first true: mixes each picture with those before it, so that edges are smooth and nothing shimmers. Players have the setting steady_picture")},
              {"scale", number("Resolution of the scene compared with the window, on top of what the quality asks for; less is faster. Default stays as it is, at first 1. Players have render_scale", 0.25, 1)},
              {"fsr", flag("Default stays as it is, at first false: AMD FSR 2 makes the picture large again, if it is steady. Sharper than the engine's own way at a scale of about 0.5, but takes the graphics card longer. Players have upscaling")}}, {"quality"}),
        tool("screenshot", "Take screenshot", "Returns an image of the 3D viewport as the user sees it, or of the scene from anywhere else, without moving the view of the user. Also while the window is minimized. Look at your work from several sides.",
             {{"full_window", flag("Include the editor's panels; not together with another view")},
              {"camera", {{"type", {"string", "integer"}}, {"description", "Another view: what this camera of the scene sees"}}}, {"player", text("What this test player sees in their copy of the game, without particles; see multiplayer")},
              {"focus", {{"type", {"string", "integer"}}, {"description", "Another view: this entity with everything beneath it, as large as it fits, from yaw and pitch"}}},
              {"target", vector3("Another view: towards this place, from position, or from yaw, pitch and distance")}, {"position", vector3("Where to look from")},
              {"yaw", number("Compass direction in degrees; 0 looks along -Z. Default that of the user", -36000, 36000)}, {"pitch", number("Degrees downwards; 89 is a map from above", -89, 89)},
              {"distance", number("Metres from the target", 0.2, 10000)},
              {"explain", {{"type", "array"}, {"items", {{"type", "string"}, {"enum", {"names", "boxes", "collision", "walkable", "lights"}}}},
                           {"description", "Draw into it: names with ids, the boxes of entities, what bodies collide as, the ground that characters can walk on, how far lights reach"}}}, {"collision_shapes", flag("Also draw what bodies collide as: green = static, orange = dynamic, yellow = trigger, blue = players; faint behind other things")}, {"max_width", {{"type", "integer"}, {"minimum", 64}, {"maximum", 1920}, {"description", "Default 1024"}}}},
             none, true),
        tool("list_assets", "List assets",
             "Returns the models, textures, sounds, scripts, prefabs and materials in the asset folder, which is watched for changes. Sizes are in metres as stored in the file.",
             {{"search", text("Only names that contain this")}, {"type", choice("Default all", {"model", "texture", "sound", "script", "prefab", "material", "font"})},
              {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}, {"description", "Default 200"}}}}, none, true),
        tool("add_model_parts", "Add model parts",
             "Adds a .glb or .gltf file as several entities, one for each of its objects, beneath a new one and placed as in the file, so that parts such as the door of a house can be moved, changed and removed one by one. "
             "Their bodies are static, with the shape of the mesh. For one entity with the whole model, use create_entities. A single part can also be used like a file: mesh.model = \"house.glb#Door\".",
             {{"model", text("Name or path from list_assets")}, {"position", vector3("Of the middle of its bottom. Default: a free spot")}, {"name", text("Of the top. Default: that of the file")}}, {"model"}),
        tool("preview_asset", "Preview asset", "Returns the thumbnail of an asset; for a material, a ball made of it; for a sound, its loudness from start to end.", {{"asset", text("Name or path from list_assets")}}, {"asset"}, true),
        tool("get_script_api", "Get script API", "Returns everything that scripts in Python can use, as a stub file with explanations and an example. Read this before writing scripts.", {}, none, true),
        tool("get_graph_nodes", "Get graph nodes",
             "Explains .graph files, scripts that are drawn with nodes and lines, and lists all kinds of nodes with their inputs and outputs. For people who do not write code: they can see and change such a graph in the editor. "
             "Read this before writing one with write_script; everything else can be done better in Python.",
             {{"search", text("Only nodes with this in their name, category or explanation, such as sound")}}, none, true),
        tool("read_script", "Read script", "Returns the text of a script, the properties that can be set for each entity, and mistakes in it. For a .graph also the Python that it becomes.", {{"file", text("Name or path from list_assets")}}, {"file"}, true),
        tool("write_script", "Write script",
             "Writes a script in the asset folder, Python (.py) or a graph (.graph, see get_graph_nodes), and checks it. If the game is running, it goes on with the new code, and entities keep the values of their scripts. "
             "Needs the permission of the user, as scripts can do anything on this computer that the user can.",
             {{"file", text("Relative to the asset folder, such as scripts/door.py or scripts/door.graph")}, {"source", text("The whole file")}, {"overwrite", flag("Required to replace a file that exists; read it first")}}, {"file", "source"}),
        tool("set_asset_folder", "Set asset folder", "Changes the folder that list_assets and the editor's asset browser show. Remembered for the next start.",
             {{"path", text("Existing folder; in a project, one inside of it")}}, {"path"}),
        tool("move_asset", "Move asset",
             "Renames or moves a file or folder in the asset folder of the project, or renames a scene. Everything that refers to it is corrected: all scenes, prefabs, materials, models, the project file and the open scene, also what undo brings back. "
             "Of a scene, those are the project file, game tests, load_scene nodes and properties of scripts with \"scene\" in their name; the open scene can be renamed as well, and keeps its unsaved changes. "
             "Scripts are not changed: `byHand` says which lines name it. Not covered by undo; moving it back is possible. Never move assets in any other way, as references to them would break.",
             {{"asset", text("Name or path from list_assets, a folder such as \"textures/old\", or a scene as get_project lists it, such as \"scenes/Main.scene\"")}, {"to", text("The new name in the asset folder with its folder, such as \"textures/wall.png\", or a folder with / at the end; of a scene only the new name, such as \"Level 1\"")},
              {"only_look", flag("Only says what would change")}},
             {"asset", "to"}),
        tool("get_project", "Get project", "Returns the settings of the open project, its scenes, and the finished game that was made last or is being made.", {}, none, true),
        tool("create_project", "Create project",
             "Makes a folder for a new game, with the project file <name>.oryn, assets/, scenes/ and a first scene that has a floor, light and a player, and opens it. Before scripts in it can run, the user has to allow them in the editor.",
             {{"folder", text("Existing folder to make it in, absolute")}, {"name", text("Of the game, and of its folder")}, {"discard_changes", discard()}}, {"folder", "name"}),
        tool("open_project", "Open project", "Opens a project with its assets and its latest or first scene.",
             {{"path", text("Its .oryn file, absolute or relative to the engine's working directory")}, {"discard_changes", discard()}}, {"path"}),
        tool("set_project", "Set project", "Changes the given settings of the open project and saves them at once. This is not covered by undo. Paths are relative to the project folder.",
             {{"name", text("Also of the finished program")}, {"startScene", text("Such as scenes/Main.scene")},
              {"window", {{"type", "object"}, {"properties", {{"width", {{"type", "integer"}}}, {"height", {{"type", "integer"}}}, {"fullscreen", flag("Covers the whole display")}}}, {"additionalProperties", false}}},
              {"version", text("Of the finished program, such as 1.2; Windows shows it in its properties")}, {"author", text("A person or team; also shown there")},
              {"icon", text("A picture in the project for the finished program and its window, best 256 x 256 pixels or more. \"\" for none")},
              {"loadingScreen", text("What is seen while another scene loads: a prefab with parts of menus, where bars and texts with the setting \"loading\" show how far it is; \"\" for a simple one, none for the last picture")},
              {"texts", text("The .csv table with the texts in several languages; the tool texts makes and changes it")},
              {"hdr", flag("Whether the game can use HDR screens. Where there is none, or HDR is off in Windows, it looks as usual")},
              {"multiplayer", {{"type", "object"}, {"additionalProperties", false}, {"description", "Whether players can play together. Only the given values change"},
                               {"properties", {{"kind", choice("off, peerToPeer: players connect directly and one of them hosts, dedicated: they join a server on which nobody plays (the finished game or OrynPlayer with --server), or both", {"off", "peerToPeer", "dedicated", "both"})},
                                               {"maxPlayers", {{"type", "integer"}, {"minimum", 2}, {"maximum", network::kMaxPlayers}}}, {"port", {{"type", "integer"}, {"minimum", 1024}, {"maximum", 65535}}},
                                               {"version", text("Of the game; only players with the same one can play together")}}}}},
              {"include", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "All files and folders for the finished game that no scene uses and no script names, such as those whose names scripts put together"}}},
              {"leaveOut", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "All scenes that do not belong to the finished game"}}},
              {"settings", {{"type", "array"}, {"description", "Adds or changes settings of the players, which are kept for each of them. Known to the engine, which does what they say: fullscreen and resolution (they start as in window), vsync, fps_limit (\"None\", 30, 60...), quality (Automatic, Low, Medium, High, Very high; options says which of them there are), render_scale (0.5 to 1), steady_picture (true: mixes several pictures, so that nothing shimmers), upscaling (Built in, or AMD FSR 2: sharper with a render_scale of about 0.5, but takes longer; only with steady_picture), hdr and hdr_brightness (only if hdr of the project is true), volume and volume:<sound group> (0 to 1), sensitivity (0.1 to 3), invert_x, invert_y, keys (whether players can change the input mapping; no start). Others are the game's own, such as difficulty, for scripts: game.settings[\"difficulty\"]"},
                            {"items", {{"type", "object"}, {"required", {"name"}}, {"additionalProperties", false},
                                       {"properties", {{"name", text("Such as volume or difficulty")}, {"label", text("For people, in menus")},
                                                       {"kind", choice("Own settings; otherwise as start and options say", {"toggle", "number", "choice"})},
                                                       {"start", {{"type", {"boolean", "number", "string"}}, {"description", "What it is until a player changes it"}}}, {"min", number("number", -1e9, 1e9)}, {"max", number("number", -1e9, 1e9)},
                                                       {"options", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "choice: what there is to choose from"}}},
                                                       {"players", flag("Whether players can change it. Default false for those of the engine, true for others")}}}}}}},
              {"removeSettings", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Names. Those of the engine are then as usual, and players cannot change them"}}},
              {"input", choice("scene: the input mapping of the current scene becomes that of all scenes without one of their own. default: back to that of the engine", {"scene", "default"})}}, none),
        tool("add_settings_menu", "Add settings menu",
             "Adds a menu with everything that players can change: sliders, toggles and buttons that work without a script, and can be changed like other entities. If players of the open project cannot change anything yet, "
             "they can change everything that the engine knows from then on. The menu is visible at once; set visible of its ui to false, and to true in a script when the game should open it (its Back button hides it again).", {}, none),
        tool("texts", "Texts in several languages",
             "Reads and changes the table with what the texts of the open project are called in other languages. Texts in scenes and scripts stay in the first language: menus look up whole texts by themselves when they are drawn, scripts use game.translate(\"Points: {}\").format(n). "
             "The game starts in the language of the player's Windows; player_settings and settings menus change it with the setting language. The first change makes the table. Saved at once; not covered by undo here, but in the window View > Languages.",
             {{"find", flag("Adds all texts that the table doesn't have yet: of menus in saved scenes and prefabs, of game.translate in scripts, and of settings menus")},
              {"languages", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Adds these, as their speakers call them, such as Deutsch. For a new table, the first one is that of the game as it is; default English"}}},
              {"set", {{"type", "array"}, {"items", {{"type", "object"}}}, {"description", "Adds or changes rows: {\"text\": \"Play\", \"Deutsch\": \"Spielen\"}. text is exactly as in the scene or script"}}},
              {"remove", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Rows, by their text"}}},
              {"removeLanguages", {{"type", "array"}, {"items", {{"type", "string"}}}}},
              {"missing", text("Answer only with rows that have nothing in this language; \"*\": in any")}, {"search", text("Answer only with rows that contain this in any language")},
              {"offset", {{"type", "integer"}, {"minimum", 0}, {"description", "Of the rows in the answer, which has up to 200"}}}}, none),
        tool("player_settings", "Player settings",
             "Returns what the player has set in this project, such as volumes and keys, and changes it if asked to, as if in the settings menu of the game; also while it is running. Which settings there are is decided by set_project.",
             {{"set", {{"type", "object"}, {"description", "Values by name, such as {\"volume:Music\": 0.3, \"invert_y\": true}"}}},
              {"keys", {{"type", "object"}, {"description", "Another key for one of the input mapping: {\"Jump/Space\": \"F\"}. An action that uses it already gets the old one. \"Jump/Space#2\" is a second key that does the same; \"\" takes it away"}}},
              {"reset", flag("First sets everything back to how the game starts")}}, none),
        tool("build_game", "Build game",
             "Makes a finished game from the open project: a folder with a program that runs without the editor, and only the assets that are used, prepared for fast loading. Only what has been saved is in it. "
             "Answers when it is done, or after `wait` seconds; then ask get_project for the rest.",
             {{"wait", {{"type", "integer"}, {"minimum", 1}, {"maximum", 600}, {"description", "Seconds after which it answers even if it isn't done, default 40"}}}, {"server", {{"type", "boolean"}, {"description", "Make a dedicated server instead: a program without a window that others can join. The project's multiplayer kind has to be dedicated or both"}}},
              {"folder", text("Relative to the project folder; default build/<name>, or build/<name> Server. Has to be new, empty, or an earlier build, which is replaced")}}, none),
        tool("game_tests", "Tests of the game",
             "Files in tests/ of the project that say what to do in a scene and what has to happen then, to prove that a game works and still does after later changes. list; read; write one; run them, in exact steps without a window, much "
             "faster than the game itself. Only what has been saved counts, and the editor's scene stays as it is. A test: {\"about\": \"The door opens\", \"scene\": \"scenes/Level.scene\", \"steps\": [...]}. Steps, one after another: "
             "{\"hold\": {\"Move\": [0, 1], \"Jump\": true}, \"seconds\": 2} plays with actions of the input mapping, {\"move\": [x, z], \"seconds\": 2} walks in the world, {\"seconds\": 1} waits, {\"until\": expectation, \"seconds\": 5} (with hold or move, too) goes on until it "
             "is so and fails if it takes longer, {\"click\": \"Play button\"}, {\"type\": \"text\"}, {\"expect\": expectation}, {\"picture\": \"fight\"} keeps what the player sees at this moment as a PNG, whose path is in the result: look at it to judge what numbers don't tell. Expectations: {\"entity\": name, \"exists\": false}, {\"entity\", \"near\": name or [x, y, z], \"within\": 1}, "
             "{\"entity\", \"property\": \"position\" (rotation, velocity, speed, animation, or of a component like ui.text), COMPARE}, {\"entity\", \"script\": \"gems\" (self.gems of its scripts), COMPARE}, "
             "{\"value\": \"level\" (game.data), COMPARE}, {\"event\": \"triggerEnter\", \"entity\", \"text\", \"count\": 1} (since the start; count 0: never), {\"scene\": \"Level 2\"}, {\"quit\": true}. COMPARE: is, isNot, atLeast, atMost, contains. "
             "Errors in scripts fail a test, unless it has \"allowErrors\": true. In a multiplayer project, \"players\": [\"Ben\"] beside \"steps\" lets others join before the first step, and \"player\": \"Ben\" in a step plays or expects something in Ben's copy of the game; without \"seconds\", "
             "Ben goes on holding the actions during the following steps. \"delay\" (ms) and \"loss\" (%) make the connection worse. Such a test takes as long as it plays.",
             {{"action", choice("", {"list", "read", "write", "run"})}, {"file", text("For read and write, such as tests/Door.test")}, {"test", {{"type", "object"}, {"description", "For write; replaces the file"}}},
              {"files", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "For run; default all"}}}, {"wait", {{"type", "integer"}, {"minimum", 1}, {"maximum", 600}, {"description", "Seconds after which it answers even if it isn't done, default 40"}}}}, {"action"}),
        tool("create_entities", "Create entities",
             "Adds entities made of the given components; {} adds one with defaults. Omitted properties get defaults; without a position, a free spot on the ground is used. "
             "Anything with a mesh also gets a material and a rigidBody (dynamic, but static for Plane) unless that is null. A player without a mesh gets a human "
             "character of 1.8 m (centre at 0.9 m) that walks, runs and jumps, unless mesh is null; one with a model that has such clips is set up in the same way unless animation is given. With a parent but no position, it is placed at the origin of the parent.",
             {{"entities", {{"type", "array"}, {"items", createItem}, {"minItems", 1}, {"maxItems", kMaxBatch}}}}, {"entities"}),
        tool("update_entities", "Update entities", "Changes the given properties of existing entities and leaves the others alone. Giving a component that an entity lacks adds it; null removes it.",
             {{"updates", {{"type", "array"}, {"items", updateItem}, {"minItems", 1}, {"maxItems", kMaxBatch}}}}, {"updates"}),
        tool("duplicate_entities", "Duplicate entities", "Copies an entity with everything beneath it, also many times in a row, grid or at given places. References within it lead to the copies. The copies get names with a number.",
             {{"entity", entityRef()}, {"count", {{"type", "array"}, {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", placement::kMostCopies}}}, {"minItems", 3}, {"maxItems", 3}, {"description", "How many there are then along x, y and z of the world, with the original as the first: [10, 1, 1] is a row of ten"}}},
              {"distance", vector3("From one to the next along each axis, in metres. Omitted or 0: side by side")},
              {"positions", {{"type", "array"}, {"items", vector3("Position in the world")}, {"maxItems", placement::kMostCopies}, {"description", "Instead of count: one copy at each"}}},
              {"rest", flag("Lets each copy down onto what is below it, such as uneven ground")}}, {"entity"}),
        tool("copy_entities", "Copy entities", "Remembers entities with everything beneath them, so that paste_entities can add them to this or another scene, also after opening another one or another project. Not the clipboard of the user.",
             {{"entities", {{"type", "array"}, {"items", entityRef()}, {"minItems", 1}, {"maxItems", kMaxBatch}}}}, {"entities"}),
        tool("paste_entities", "Paste entities", "Adds what copy_entities has remembered, where it was in the world. References to entities that are not part of the copy stay if they are in this scene, too.",
             {{"parent", entityRef()}, {"position", vector3("In the world, for the first of them; the others keep their places around it")}}, none),
        tool("split_into_areas", "Split into areas", "For large worlds: puts what stands around by itself into new entities with an `area`, by squares, so that games only load what is near. Players, cameras, suns, terrains, menus, shared and locked entities, very large ones and those that others refer to stay as they are.",
             {{"size", number("Side of a square in metres, default 100", 5, 10000)}, {"distance", number("Of each area, default 150", 1, 100000)},
              {"large", number("Things that are at least so long in metres, such as houses, get areas of their own that are seen from farther away. Default 5; 0 = all alike", 0, 10000)},
              {"far_distance", number("Of the areas with large things, default 600", 1, 100000)}}, none),
        tool("prefab", "Prefabs", "An entity with everything beneath it as a file, which can be placed many times: a house, a lamp, an enemy with its scripts. All copies follow when the file changes, except in what was changed about a copy itself; its name and place are always its own. "
             "make: saves an entity as a new prefab and turns it into the first copy. place: adds copies. apply: saves a copy, with what you changed and added, as its prefab, so that all copies in all scenes follow. revert: makes a copy like the file again. unlink: makes a copy ordinary entities. changes: what differs from the file in each part of a copy. "
             "To change a prefab, change one copy and apply it. Undo brings back the scene, but not the file. Scripts place them with game.place().",
             {{"action", choice("", {"make", "place", "apply", "revert", "unlink", "changes"})}, {"entity", {{"type", {"string", "integer"}}, {"description", "For all but place: name or id of the entity, or of any part of a copy"}}},
              {"file", text("For make (optional) and place: a .prefab in the asset folder, such as \"prefabs/house.prefab\"")},
              {"positions", {{"type", "array"}, {"items", vector3("Position in the world")}, {"minItems", 1}, {"maxItems", placement::kMostCopies}, {"description", "For place: one copy at each. Default: one at a free spot"}}},
              {"position", vector3("For place: instead of positions, for a single copy")},
              {"rest", flag("For place: lets each copy down onto what is below it")}}, {"action"}),
        tool("material", "Materials", "Materials as files, which many entities share: change it once, and all of them change, in all scenes. make: writes a new file from the material of an entity, which then uses it, or from values. change: changes values in a file, also if nothing in the scene uses it. show: its values and who uses it. "
             "To use one, set material: {\"file\": …} with create_entities or update_entities. Undo brings back a change if something in the scene uses the material.",
             {{"action", choice("", {"make", "change", "show"})}, {"file", text("A .material in the asset folder, such as \"materials/brick.material\"")}, {"entity", {{"type", {"string", "integer"}}, {"description", "For make: name or id of the entity whose material it is"}}},
              {"values", {{"type", "object"}, {"description", "For make and change: color, roughness, metallic, emissive, gradient, tiling, mirror, opacity, refraction, clarity, waves, pattern, scatter and what belongs to them, colorMap, normalMap, metallicRoughnessMap, occlusionMap, emissiveMap, as in create_entities"}}}}, {"action", "file"}),
        tool("check_scene", "Check scene",
             "Looks for mistakes: missing files, references to entities that are gone, scripts with errors or values that don't fit, bodies inside of each other, things that float a little or lie below the floor, cameras inside of something, mirrors that are not flat, no light, areas and goals that nobody can walk to, parts of menus that cannot be clicked or reach out of the screen. Call it after building a level. A hint may be intended.",
             nullptr, none, true),
        tool("delete_entities", "Delete entities", "Removes entities with everything beneath them in the hierarchy. Can be undone.",
             {{"entities", {{"type", "array"}, {"items", entityRef()}, {"minItems", 1}, {"maxItems", kMaxBatch}}}}, {"entities"}),
        tool("set_environment", "Set environment", "Changes the sky, gravity, floor, fog, exposure, collision layers, walkable ground and sound volumes. The sun is an entity: the oldest directional light, \"Sun\" in new scenes. Change it with update_entities; its rotation is [-degrees above the horizon, compass direction, 0]. Without any light, a scene is dark.",
             {{"ambient", number("Strength of the sky light, default 1. Without a sky picture, it only shines while the scene has a directional light, even one of intensity 0", 0, 100)},
              {"background", vector3("Background colour, sRGB, 0 to 1")},
              {"gravity", number("m/s^2 downwards, default 9.81", -1000, 1000)},
              {"groundCollision", flag("Invisible endless floor at y = 0")},
              {"exposure", number("Brightness of the picture, default 1", 0, 100)},
              {"toneMapping", choice("How light that is brighter than the screen is shown. neutral (default) keeps colours, filmic has more contrast and softer highlights, none cuts it off", {"neutral", "filmic", "none"})},
              {"contrast", number("Default 1", 0, 3)}, {"saturation", number("Of all colours, default 1; 0 is black and white", 0, 3)},
              {"bloom", number("Glow around what is very bright, such as flames and materials with a high emissive. 0 = none; 0.3 is usual and what new scenes have", 0, 5)},
              {"reflections", number("How much smooth surfaces (roughness below 0.5, metals above all) of any shape reflect what else is in the picture. 0 = only the sky; 1 is natural and what new scenes have. What is outside of the picture or hidden in it is missing: for a real mirror or a shiny floor, use mirror of its material", 0, 1)},
              {"occlusion", number("How much darker corners and places where things touch are. 0 = none; 1 is natural and what new scenes have", 0, 4)},
              {"shadowDistance", number("Metres up to which the sun casts shadows, default 120. The farther, the less sharp", 5, 5000)},
              {"wind", number("m/s, default 3; moves the plants of terrains", 0, 100)}, {"windDirection", number("Degrees: where it blows to; 0 = along -Z, 90 = along +X", -360, 360)},
              {"sky", text("Picture of all directions, twice as wide as high, best a .hdr file. It is seen behind everything, lights the scene even without a sun, and is reflected. \"\" = none. Absolute or relative to the scene file")},
              {"skyBrightness", number("Default 1", 0, 1000)}, {"skyRotation", number("Degrees around the vertical axis", -36000, 36000)},
              {"dayNight", flag("A sky with sun, clouds, stars and moon by the time of day, instead of a picture or a plain colour. It lights the scene, and turns and colours the light of the sun of the scene (the oldest directional light; its rotation then does not matter, its intensity does, 2 to 3 looks sunny). Needs no files")},
              {"time", number("With dayNight: hours. 6 sunrise in the east (+X), 12 noon in the south (+Z), 18 sunset, 0 midnight with moonlight", 0, 24)},
              {"dayLength", number("With dayNight: minutes that a whole day takes while the game runs. 0 = the time stands still", 0, 100000)},
              {"clouds", number("With dayNight: 0 none, 0.3 some (default), 1 the whole sky, which dims the sun", 0, 1)},
              {"fog", number("Density per metre, default 0 = none; 0.03 is light", 0, 10)},
              {"fogColor", vector3("sRGB; use the background colour to let things fade into it")},
              {"fogHeight", number("Metres over which it gets three times thinner towards the top, for mist on the ground, such as 2. 0 = the same everywhere", 0, 10000)},
              {"fogBase", number("With fogHeight: up to this height the fog is as dense as `fog` says", -100000, 100000)},
              {"fogLight", number("Beams of the sun and glow around lamps in the fog, with their shadows. 0 = none, 1 is natural and what new scenes have, more is stronger. Needs fog (0.02 to 0.1) and lights with shadows, such as a sun through a window; the ambient light and a dark fogColor make it stand out", 0, 10)},
              {"collisionLayers", {{"type", "object"}, {"description", "At most 16. For each name the layers that it passes through, such as {\"Debris\": [\"Debris\", \"Player\"]}; [] = collides with all. Adds or changes these; null removes one. A rigidBody is in one layer"}}},
              {"navigation", {{"type", "object"}, {"description", "Whom the walkable ground is made for"}, {"additionalProperties", false},
                              {"properties", {{"radius", number("Metres to keep from walls, default 0.4", 0.1, 10)}, {"height", number("Room that is needed above the ground, default 1.8", 0.2, 50)},
                                              {"climb", number("Highest step, default 0.35", 0.05, 10)}, {"slope", number("Steepest slope in degrees, default 45", 0, 85)}}}}},
              {"audio", {{"type", "object"}, {"description", "Volumes of the scene"}, {"additionalProperties", false},
                         {"properties", {{"volume", number("Of everything, default 1", 0, 10)},
                                         {"groups", {{"type", "object"}, {"description", "Volume by name, such as {\"Music\": 0.5}. Adds or changes these; null removes one"}}}}}}}}, none),
        tool("get_audio", "Get sounds", "Tells what the running game sounds like: which sounds are playing, how loud each is for the listener, and the loudness of the whole. "
             "Since you cannot hear: use step_simulation, whose events tell when sounds start and end, and preview_asset for the shape of a file.", {}, none, true),
        tool("set_camera", "Set camera", "Moves the user's viewport camera, which looks at a target point. Either say what it looks at (focus, or target with yaw, pitch and distance), or where it is with position; then it looks at focus or target, or in the direction of yaw and pitch. While playing in first or third person, yaw and pitch turn the view.",
             {{"focus", {{"type", {"string", "integer"}}, {"description", "Entity to frame; target and distance override it"}}},
              {"target", vector3("Point to look at")},
              {"position", vector3("Where the camera is, e.g. inside of a building")},
              {"yaw", number("Degrees: 0 looks from +Z towards -Z, 90 from +X towards -X", -36000, 36000)},
              {"pitch", number("Degrees above the target", -89, 89)},
              {"distance", number("Metres from the target", 0.2, 200)}}, none),
        tool("view_camera", "View through camera",
             "Shows the scene through one of its cameras, for example before a screenshot. While playing, switches to it. Without a camera, returns to "
             "the user's view or, while playing, to the cameras' start times.",
             {{"camera", entityRef()}, {"blend", number("While playing: seconds to glide there; the camera's own if omitted", 0, 1000)}}, none),
        tool("select_entity", "Select entity", "Highlights an entity in the editor to point it out to the user. Without an entity, clears the selection.",
             {{"entity", entityRef()}, {"entities", {{"type", "array"}, {"items", entityRef()}, {"maxItems", kMaxBatch}, {"description", "Instead, several at once"}}}}, none),
        tool("control_play", "Control play mode", "Runs the game in real time for the user. Stopping restores the scene as it was before playing.",
             {{"action", choice("play also resumes", {"play", "pause", "stop"})}}, {"action"}),
        tool("step_simulation", "Step simulation",
             "Advances the game by an exact time, starting it if necessary, and leaves it paused. Returns the entities that moved, in world coordinates (those that only follow their parent are not listed), what the players do, and the events.",
             {{"seconds", number("Simulated time", 0.01, kMaxSeconds)},
              {"move", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2},
                        {"description", "World direction [x, z] in which players walk; length 1 is full speed"}}},
              {"jump", flag("Players jump at the start")},
              {"actions", {{"type", "object"}, {"description", "Actions of the input mapping to hold down for the whole time, by name: {\"Fire\": true, \"Sprint\": true, \"Throttle\": 0.5, \"Move\": [0, 1]}. Move is relative to the camera"}}},
              {"graph", text("A .graph script to watch meanwhile, relative to the asset folder. The answer then says which of its nodes were done, how often and when last, those that were not, and what their outputs were worth last")},
              {"graph_entity", {{"type", {"integer", "string"}}, {"description", "Whose script to look at, if several have it. Otherwise one that ran lately"}}}}, {"seconds"}),
        tool("change_game", "Change running game",
             "Acts on the game while it is playing or paused, for example to try out what game code would do. Nothing of this is kept when it stops. "
             "Works through the lists in this order and stops at the first mistake; what came before it stays.",
             {{"create", {{"type", "array"}, {"items", gameItem(false)}, {"maxItems", kMaxBatch}, {"description", "Like create_entities, plus velocity, angularVelocity and impulse"}}},
              {"change", {{"type", "array"}, {"items", gameItem(true)}, {"maxItems", kMaxBatch}, {"description", "Like update_entities, plus velocity, angularVelocity and impulse. A new position moves things there at once"}}},
              {"destroy", {{"type", "array"}, {"items", entityRef()}, {"maxItems", kMaxBatch}}},
              {"volumes", {{"type", "object"}, {"description", "Of sound groups by name; Master is that of everything"}}},
              {"click", {{"type", "array"}, {"items", entityRef()}, {"maxItems", kMaxBatch}, {"description", "Buttons, toggles and fields of the game's user interface that the player clicks, one after the other; see get_ui"}}},
              {"type", text("What the player then types into the field that was clicked; \\n = Enter, \\b = backspace")}}, none),
        tool("saved_games", "Saved games",
             "Saves the running game with everything that goes on in it, or goes on in a saved one, such as to try out the same moment again and again, or to test that the scripts of a game can be saved. "
             "Loading starts the game if it is not running, and leaves it paused. Returns the list of saved games, and in `warning` what scripts have that cannot be saved.",
             {{"action", choice("", {"list", "save", "load", "delete"})}, {"name", text("Such as Slot 1; a game that is there already gets replaced")}}, {"action"}),
        tool("multiplayer", "Multiplayer",
             "Lets others join the running game, or joins another one, if the project allows it (set_project). Returns the state and all players. Joining takes a moment: ask for the status again, or look for the events connected and disconnected. Scripts do the same with game.network. "
             "To try out a game that is played together, add_player gives it another player in this program, with a copy of the game and a connection of their own; the running game is hosted for them if it isn't yet. control makes them hold actions, click and type, look tells what there is in "
             "their copy, and screenshot with `player` shows it. They go on together with the game, also in step_simulation, which then takes as long as it simulates. connection makes all messages slower, or loses some.",
             {{"action", choice("Default status", {"status", "host", "join", "leave", "add_player", "remove_player", "control", "look", "connection"})}, {"name", text("host and join: of the player here. Otherwise: of the test player")}, {"address", text("join: such as 192.168.1.20 or example.com:7777; 127.0.0.1 is this computer")},
              {"dedicated", flag("host: nobody plays here, as with --server")}, {"everybody", flag("host: true lets other computers join, about which the firewall may ask the user. Default false: only this computer")},
              {"actions", {{"type", "object"}, {"description", "control: what they hold from now on, as in step_simulation; {} lets go"}}}, {"move", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}, {"description", "control: instead of the action Move, the direction in the world [x, z]"}}},
              {"click", {{"type", {"string", "integer"}}, {"description", "control: a button, toggle or field of their user interface"}}}, {"type", text("control: into the field that was clicked")},
              {"delay", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000}, {"description", "connection: milliseconds for each message, so twice as much there and back"}}}, {"loss", number("connection: percent of messages that get lost and have to be sent again", 0, 50)}}, none),
        tool("terrain", "Shape terrain",
             "Shapes and paints an entity with a terrain, and tells how high it is. All changes are applied one after the other, completely or not at all, as one undo step; also while playing, for that game only. "
             "A good order: landscape or heightMap for the whole, cover for the materials (rock on steep slopes, sand near the water, earth in patches), `plants` of the component (with update_entities) for grass and trees on some of them, flatten for places to build on and for roads, paint along the same path, then screenshot. "
             "Things that stand there already don't move along: place them afterwards, with `rest`. Without changes, it only answers.",
             {{"entity", {{"type", {"string", "integer"}}, {"description", "Name, or id from get_scene. Can be left out if there is only one terrain"}}},
              {"changes", {{"type", "array"}, {"maxItems", kMaxBatch}, {"items", {{"type", "object"}, {"required", {"op"}}, {"additionalProperties", false}, {"properties",
                  {{"op", choice("landscape: new hills everywhere. heightMap: heights from a picture. cover: paints a layer by slope and height. The others are a brush at a place or along a path: raise (strength in metres, negative digs), smooth, flatten (to `height`), roughen (bumps of `strength` metres), paint", {"landscape", "heightMap", "cover", "raise", "smooth", "flatten", "roughen", "paint"})},
                   {"at", vector2("Brush: [x, z] in the world")},
                   {"path", {{"type", "array"}, {"minItems", 1}, {"maxItems", 1000}, {"items", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 3}}}, {"description", "Brush, instead of at: places [x, z] that a line leads through, such as a road, river or ridge; or [x, y, z] with the height that flatten makes there, for a road that rises evenly"}}},
                   {"radius", number("Brush: metres, default 8", 0.1, 10000)}, {"falloff", number("Brush: the part of the radius over which it fades out, default 0.7; 0 = hard edge", 0, 1)},
                   {"strength", number("raise and roughen: metres, default 1. Others: 0 to 1 = all the way (default)", -5000, 5000)},
                   {"height", number("flatten: world height; without it, as high as the ground is at each place now. landscape: metres from the lowest to the highest places, default 30", -10000, 10000)},
                   {"grain", number("roughen: metres of a bump, default 6", 0.1, 1000)}, {"layer", {{"type", {"string", "integer"}}, {"description", "paint and cover: name of the material"}}},
                   {"slope", vector2("cover: [from, to] in degrees; 0 = level")}, {"heights", vector2("cover: [from, to] in the world")}, {"patches", number("cover: only this part of it, in irregular patches; default 1", 0, 1)},
                   {"seed", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000000000}, {"description", "landscape and cover: another number gives another result"}}},
                   {"hills", number("landscape: metres from one hill to the next, default 150", 1, 20000)}, {"roughness", number("landscape: default 0.45", 0, 1)}, {"ridges", number("landscape: 0 = round hills (default), 1 = mountains with sharp crests", 0, 1)},
                   {"erosion", number("landscape: how long rain has washed valleys into it, default 0.3", 0, 1)}, {"flat", number("landscape: metres around the middle that stay flat", 0, 10000)},
                   {"file", text("heightMap: greyscale picture, best with 16 bits: .png, .r16, .raw; paths work as for `model`")}, {"low", number("heightMap: world height of black, default 0", -10000, 10000)}, {"high", number("heightMap: world height of white, default 100", -10000, 10000)}}}}}}},
              {"ask", {{"type", "array"}, {"maxItems", 1000}, {"items", vector2("[x, z]")}, {"description", "Places of which you want to know height, slope and material"}}},
              {"overview", {{"type", "integer"}, {"minimum", 2}, {"maximum", 64}, {"description", "Also returns the heights of a grid of so many places along each side"}}}}, none),
        tool("raycast", "Cast ray",
             "Returns the first body that a ray hits, such as to find the ground below a point; with radius or box, what a ball or box of this size meets on the way, or everything whose body is there if there is neither direction nor to. Only entities with a rigidBody or player count, not triggers. To put something on the ground, `rest` of create_entities is easier.",
             {{"rays", {{"type", "array"}, {"maxItems", kMaxBatch}, {"items", {{"type", "object"}, {"additionalProperties", false}, {"properties", {{"from", vector3("")}, {"direction", vector3("")}, {"to", vector3("")}, {"distance", {{"type", "number"}}}}}}}, {"description", "Several at once instead of from, direction and to; the answer has them in the same order"}}},
              {"from", vector3("Start in the world")}, {"direction", vector3("Of any length")}, {"to", vector3("Instead of direction: end in the world")},
              {"distance", number("Default 1000, or as far as `to`", 0.001, 100000)}, {"ignore", entityRef()},
              {"radius", number("Of a ball instead of a ray, in metres", 0.001, 1000)}, {"box", vector3("Instead: metres along each side of a box")}, {"rotation", vector3("Of the box, in degrees")},
              {"layers", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Only bodies in these collision layers"}}}}, none, true),
        tool("find_path", "Find path",
             "Tells whether and how a character can walk from one place to another, around walls, up stairs and slopes; also to check that a level can be completed. Works while editing, too. Only static bodies and the floor count as ground.",
             {{"from", {{"type", {"array", "string", "integer"}}, {"items", {{"type", "number"}}}, {"description", "Position in the world, or an entity"}}},
              {"to", {{"type", {"array", "string", "integer"}}, {"items", {{"type", "number"}}}, {"description", "Position in the world, or an entity"}}}}, {"from", "to"}, true),
        tool("get_ui", "Get user interface",
             "Lists the parts of the game's user interface that are shown, in the order in which they are drawn, with the place and size that they really have on the screen, in units; also while editing. Tells which ones can be clicked and what is wrong, such as something outside of the screen. Click with change_game.",
             nullptr, none, true),
        tool("get_events", "Get game events", "Returns the latest collisions, triggers, animation events, created and destroyed entities and log messages of the running game.",
             {{"since", {{"type", "integer"}, {"minimum", 0}, {"description", "Only those after this number, which is `last` of an earlier answer"}}},
              {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}, {"description", "Default 100"}}}}, none, true),
        tool("get_model", "Get model details", "Returns the clips, bones and morph targets of a model that can move. groundSpeed is the speed in m/s at which the feet of a walking or running clip do not slide, for blend points and moveSpeed; travels means that the clip leads away from its start (see rootMotion).",
             {{"entity", entityRef()}, {"model", text("Instead of entity: path from list_assets")}}, none, true),
        tool("preview_animation", "Preview animation",
             "Shows a moment of an animation without playing the game, for example before a screenshot. Without a name, ends the preview. Changes nothing in the scene. Answers how much of which clip is played, to try out blends.",
             {{"entity", entityRef()}, {"name", text("State or clip")}, {"time", number("0 = start, 1 = end", 0, 1)}, {"parameters", {{"type", "object"}, {"description", "Values to try, e.g. {\"speed\": 2.5}"}}},
              {"next", text("A state of the same layer that is just fading in")}, {"fade", number("How far, 0 to 1, default 0.5", 0, 1)}, {"nextTime", number("Of the next state", 0, 1)}}, {"entity"}),
        tool("get_input", "Get input mapping", "Returns the actions of the scene, what triggers them, and the names of all keys, buttons and sticks.", {}, none, true),
        tool("set_input", "Set input mapping",
             "Changes which keys, buttons and sticks trigger which actions. Can be undone. Move (stick), Look (stick), Jump, Sprint, Crouch and Walk (buttons) control players and cameras; others are for game code.",
             {{"actions", {{"type", "array"}, {"items", inputAction()}, {"maxItems", kMaxBatch}, {"description", "Adds these, or changes those that exist"}}},
              {"remove", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Names"}}},
              {"reset", flag("Start from the defaults")}}, none),
        tool("undo", "Undo", "Reverts the last edit, whether made by you or by the user.", {{"mine", flag("Instead, all the latest edits that agents have made since the user last changed something, together")}, {"to", {{"type", "integer"}, {"minimum", 0}, {"description", "Instead, goes back or forth to after this step of undo_list; 0 = before the first one"}}}}, none),
        tool("undo_list", "Undo list", "What each of the latest edits has done, and whether the user or an agent made it. Those after the current one have been undone.", {}, none, true),
        tool("redo", "Redo", "Repeats the last undone edit.", {}, none),
        tool("new_scene", "New scene", "Replaces the scene with one that contains only a sun.", {{"discard_changes", discard()}}, none),
        tool("recover_scene", "Recover scene", "Opens the unsaved changes that were kept when the editor crashed, if get_scene tells of a `recoverable` scene. The user is asked about them, too; leave the decision to them unless they want you to go on with that scene. It stays unsaved until save_scene.",
             {{"discard_changes", flag("Allow losing unsaved changes of the current scene")}}, none),
        tool("open_scene", "Open scene", "Opens a .scene file.",
             {{"path", text("Relative to the folder of the project, such as \"scenes/Main.scene\", or absolute")}, {"discard_changes", discard()}}, {"path"}),
        tool("save_scene", "Save scene", "Saves the scene to its file, or to a new one.",
             {{"path", text("Only for the first save or to save a copy under a new name, such as \"scenes/Level 2.scene\" in the folder of the project; must end in .scene")},
              {"overwrite", flag("Required to replace a different existing file")}}, none),
    });
}
}  // namespace

AgentTools::AgentTools(EngineHost& host) : host_(host) {}
AgentTools::~AgentTools() = default;

const json& AgentTools::definitions() {
    static const json tools = makeDefinitions();
    return tools;
}

const PhysicsWorld& AgentTools::bodies() const {
    const Scene& scene = host_.scene();
    // Entities get other handles when a scene is restored, which the snapshot doesn't notice but the structure does.
    if (!bodies_.world || bodies_.structure != scene.structure() || bodies_.reloads != MeshLibrary::reloads() || !bodies_.scene.matches(scene)) {
        bodies_.world.reset();
        bodies_.scene     = SceneSnapshot(scene, bodies_.scene);
        bodies_.structure = scene.structure();
        bodies_.reloads   = MeshLibrary::reloads();
        bodies_.world     = std::make_unique<PhysicsWorld>(scene);
    }
    bodies_.used = std::chrono::steady_clock::now();
    return *bodies_.world;
}

void AgentTools::call(const std::string& name, const json& args, const Respond& respond, const Progress& progress) {
    std::string summary;
    json        result;
    struct Acting {  // so that the user can tell the steps of agents from their own
        EngineHost& host;
        bool        on = false;
        ~Acting() { end(); }
        void begin() { host.commitEdit(), host.agentActs(on = true); }
        void end() { if (std::exchange(on, false)) host.commitEdit(), host.agentActs(false); }
    } acting{host_};
    try {
        const json& tools = definitions();
        const auto def   = std::find_if(tools.begin(), tools.end(), [&](const json& t) { return t["name"] == name; });
        if (def == tools.end()) throw std::runtime_error("unknown tool \"" + name + "\"");
        if (readOnly && !(*def)["annotations"]["readOnlyHint"].get<bool>()) {
            throw std::runtime_error("the user has set agent access to read-only, so only the tools that look at things are available");
        }
        checkKeys(args, (*def)["inputSchema"]);
        if (!(*def)["annotations"]["readOnlyHint"].get<bool>()) acting.begin();

        if (name == "screenshot") return screenshot(args, respond);
        if (name == "preview_asset") return previewAsset(args, respond);
        if (name == "build_game") return buildGame(args, respond, progress);
        if (name == "game_tests") return gameTests(args, respond, progress);
        result = textResult(run(name, args, summary));
    } catch (const std::exception& e) {
        summary = std::string("failed: ") + e.what();
        result  = textResult(std::string("Error: ") + e.what(), true);
    }
    placing_.reset();
    acting.end();
    respond(result, summary);
}

namespace {

// What the user has locked is as it was, or the edit doesn't count. Moving what it belongs to would move it, too.
class Locks {
public:
    explicit Locks(const Scene& scene) {
        if (scene.registry().view<const Locked>().empty()) return;
        for (const entt::entity e : scene.entities()) if (scene.locked(e)) all_.push_back({scene.data(e), scene.world(e)});
    }
    std::string problem(const Scene& scene) const {
        for (const auto& [was, place] : all_) {
            const entt::entity e = scene.findById(was.id);
            bool               same = e != entt::null && scene.data(e) == was;
            if (same) {
                const WorldTransform now = scene.world(e);
                same = glm::distance(now.position, place.position) < 1e-3f && std::abs(glm::dot(now.rotation, place.rotation)) > 0.99999f && glm::distance(now.scale, place.scale) < 1e-3f;
            }
            if (!same) return "\"" + was.name + "\" is locked by the user, so it cannot be changed, moved or deleted; ask them to unlock it in the hierarchy, or leave it as it is";
        }
        return "";
    }

private:
    std::vector<std::pair<EntityData, WorldTransform>> all_;
};

json graphNodes(const std::string& search);

}  // namespace

json AgentTools::run(const std::string& name, const json& args, std::string& summary) {
    if (name == "get_scene") { summary = "read the scene"; return getScene(args); }
    if (name == "set_quality") {
        std::string message;
        if (!host_.setPictureQuality(args.at("quality").get<std::string>(), message)) throw std::runtime_error(message);
        if (args.contains("steady")) host_.steadyPicture(args["steady"].get<bool>());
        if (args.contains("scale") || args.contains("fsr")) host_.scalePicture(args.value("scale", host_.pictureScale()), args.value("fsr", host_.fsrPicture()));
        summary = "set the picture quality to " + host_.pictureQuality();
        return {{"quality", host_.pictureQuality()}, {"steady", host_.steadyPicture()}, {"scale", host_.pictureScale()}, {"fsr", host_.fsrPicture()}};
    }
    if (name == "get_performance") {
        summary = "read the performance";
        const PerformanceStats p  = host_.performance();
        const RenderStats&     r  = p.render;
        auto                   mb = [](uint64_t bytes) { return std::round(static_cast<double>(bytes) / 1048576.0 * 10.0) / 10.0; };
        auto                   ms = [](float v) { return std::round(static_cast<double>(v) * 1000.0) / 1000.0; };
        return {{"fps", ms(p.fps)}, {"frameMs", ms(p.frameMs)}, {"cpuRenderMs", ms(r.cpuMs)},
                {"gpuMs", {{"total", ms(r.gpuMs)}, {"cameraPictures", ms(r.gpuPicturesMs)}, {"culling", ms(r.gpuCullMs)}, {"shadows", ms(r.gpuShadowMs)}, {"scene", ms(r.gpuSceneMs)}, {"effects", ms(r.gpuEffectsMs)}}},
                {"picture", {{"quality", p.quality}, {"width", p.width}, {"height", p.height}, {"antiAliasing", p.samples}}},
                {"objects", r.objects}, {"objectsDrawn", r.drawn}, {"trianglesDrawn", r.triangles}, {"drawCalls", r.drawCalls},
                {"particles", r.particles}, {"lightsInView", r.lights}, {"decalsInView", r.decals}, {"cameraPicturesDrawn", r.pictures}, {"mirrorsDrawn", r.mirrors}, {"shadowMapsRedrawn", r.shadowMaps}, {"cpuThreads", p.threads},
                {"memoryMB", {{"ram", mb(p.processMemory)}, {"gpuUsed", mb(r.gpuMemoryUsed)}, {"gpuReserved", mb(r.gpuMemoryReserved)}, {"gpuAllocations", r.gpuAllocations},
                               {"textures", mb(r.textureMemory)}, {"texturesInFullSize", mb(r.textureMemoryWhole)}}}};
    }
    if (name == "list_assets") return listAssets(args, summary);
    if (name == "get_script_api") {
        summary = "read the script API";
        return scripting::api();
    }
    if (name == "get_graph_nodes") {
        summary = "read about graphs";
        return graphNodes(args.value("search", ""));
    }
    if (name == "read_script") {
        const std::string path = scriptPath(args.at("file").get<std::string>());
        summary                = "read " + files::fileName(path);
        return readScript(path);
    }
    if (name == "write_script") return writeScript(args, summary);
    if (name == "set_asset_folder") {
        std::string message;
        if (!host_.setAssetFolder(args.at("path").get<std::string>(), message)) throw std::runtime_error(message);
        summary = "changed the asset folder";
        return {{"folder", host_.assets().folder()}};
    }
    if (name == "move_asset") {
        moves::Plan plan;
        std::string message;
        const bool  look = args.value("only_look", false);
        if (!host_.moveAsset(args.at("asset").get<std::string>(), args.at("to").get<std::string>(), look, plan, message)) throw std::runtime_error(message);
        summary = (look ? "looked at what uses " : "moved ") + files::fileName(plan.moved.from);
        return {{look ? "wouldMoveTo" : "movedTo", plan.project.relative(plan.moved.to)}, {"path", plan.moved.to}, {"corrected", plan.corrected}, {"byHand", plan.notes}};
    }
    if (name == "get_project") {
        summary = "read the project";
        return project();
    }
    if (name == "set_project") return setProject(args, summary);
    if (name == "player_settings") return playerSettings(args, summary);
    if (name == "texts") return gameTexts(args, summary);
    if (name == "add_settings_menu") {
        if (host_.isPlaying()) throw std::runtime_error("stop the game first");
        std::string        message;
        const entt::entity menu = host_.addSettingsMenu(message);
        if (menu == entt::null) throw std::runtime_error(message);
        host_.commitEdit();
        summary = "added a settings menu";
        return {{"id", host_.scene().id(menu)}, {"name", host_.scene().name(menu)}, {"entities", host_.scene().subtree(menu).size()}, {"note", message}};
    }
    if (name == "create_project" || name == "open_project") {
        requireNoUnsavedChanges(args);
        std::string message;
        const bool  create = name == "create_project";
        const bool  done   = create ? host_.createProject(args.at("folder").get<std::string>(), args.at("name").get<std::string>(), message) : host_.openProject(args.at("path").get<std::string>(), message);
        if (!done) throw std::runtime_error(message);
        summary     = (create ? "created the project " : "opened the project ") + host_.project()->name;
        json result = project();
        result["scene"] = state();
        if (!message.empty()) result["warning"] = message;
        return result;
    }
    if (name == "create_entities") return createEntities(args, summary);
    if (name == "add_model_parts") {
        const std::string  asked = args.at("model").get<std::string>();
        const AssetInfo*   asset = host_.assets().find(asked);
        glm::vec3          at    = host_.freeSpot(1.0f);
        std::string        problem;
        if (host_.isPlaying()) throw std::runtime_error("stop the game first");
        SceneJson::read(args, "position", at);
        Scene&             scene = host_.scene();
        const entt::entity top   = modelparts::add(scene, asset ? asset->path : files::toUtf8(baseDir(host_.sceneFile()) / files::toPath(asked)), at, problem);
        if (top == entt::null) throw std::runtime_error(problem);
        if (args.contains("name")) scene.name(top) = args["name"].get<std::string>();
        host_.commitEdit();
        json list = json::array();
        const auto all = scene.subtree(top);
        for (size_t i = 1; i < all.size() && list.size() < 100; ++i) list.push_back({{"id", scene.id(all[i])}, {"name", scene.name(all[i])}, {"parent", scene.id(scene.parent(all[i]))}});
        summary = "added " + files::fileName(asked) + " in " + std::to_string(all.size() - 1) + " parts";
        json result = {{"id", scene.id(top)}, {"name", scene.name(top)}, {"parts", all.size() - 1}, {"entities", std::move(list)}};
        if (!problem.empty()) result["note"] = problem;
        return result;
    }
    if (name == "update_entities") return updateEntities(args, summary);
    if (name == "duplicate_entities") return duplicateEntities(args, summary);
    if (name == "copy_entities") return copyEntities(args, summary);
    if (name == "paste_entities") return pasteEntities(args, summary);
    if (name == "undo_list") return undoList(summary);
    if (name == "split_into_areas") return splitIntoAreas(args, summary);
    if (name == "prefab") return prefab(args, summary);
    if (name == "material") return material(args, summary);
    if (name == "check_scene") return checkScene(args, summary);
    if (name == "delete_entities") return deleteEntities(args, summary);
    if (name == "set_camera") return setCamera(args, summary);
    if (name == "step_simulation") return stepSimulation(args, summary);
    if (name == "save_scene") return saveScene(args, summary);
    if (name == "change_game") return changeGame(args, summary);
    if (name == "saved_games") return savedGames(args, summary);
    if (name == "multiplayer") return multiplayer(args, summary);
    if (name == "raycast") return raycast(args, summary);
    if (name == "terrain") return terrain(args, summary);
    if (name == "find_path") return findPath(args, summary);
    if (name == "get_ui") return getUi(summary);
    if (name == "get_model") {
        MeshRenderer    mesh;
        const Animator* animator = nullptr;
        float           size     = 0.0f;
        if (args.contains("entity")) {
            const entt::entity  e = findEntity(args["entity"]);
            const MeshRenderer* m = host_.scene().find<MeshRenderer>(e);
            animator              = host_.scene().find<Animator>(e);
            size                  = host_.scene().world(e).scale.y;
            if (!m || m->modelId < 0) throw std::runtime_error("the entity has no model");
            mesh = *m;
        } else {
            std::string       error;
            const std::string path  = args.value("model", "");
            const AssetInfo*  asset = host_.assets().find(path);
            mesh.modelId = MeshLibrary::load(asset ? asset->path : MeshLibrary::toUtf8(baseDir(host_.sceneFile()) / MeshLibrary::toPath(path)), error);
            if (mesh.modelId < 0) throw std::runtime_error("the model cannot be loaded: " + error);
        }
        const MeshLibrary::Asset& asset = MeshLibrary::get(mesh.modelId);
        const Rig*                found = animation::rigOf(&mesh, animator);
        const Rig&                rig   = found ? *found : asset.rig;
        json                      clips = json::array(), bones = json::array();
        const float               scale = rig.toModel[0].x * (size > 0.0f ? size : asset.originalSize);
        for (const AnimationClip& c : rig.clips) {
            clips.push_back({{"name", c.name}, {"seconds", c.duration}});
            if (const float speed = clips::speed(rig, c) * scale; speed > 0.05f) clips.back()["groundSpeed"] = speed;
            if (c.mover >= 0) clips.back()["travels"] = true;
        }
        for (const RigNode& n : rig.nodes) {
            json bone = {{"name", n.name}};
            if (n.parent >= 0) bone["parent"] = rig.nodes[static_cast<size_t>(n.parent)].name;
            bones.push_back(std::move(bone));
        }
        summary = "looked at a model";
        return {{"model", asset.path}, {"triangles", asset.data.indices.size() / 3}, {"clips", clips}, {"bones", bones}, {"morphs", rig.morphs}};
    }
    if (name == "preview_animation") {
        const entt::entity e = findEntity(args.at("entity"));
        if (host_.isPlaying()) throw std::runtime_error("the game is running; use change_game with \"play\"");
        if (!args.contains("name")) {
            animation::endPreview(host_.scene(), e);
            animation::refresh(host_.scene());
            summary = "ended the preview";
            return {{"preview", false}};
        }
        const std::string state = args["name"].get<std::string>();
        if (!host_.scene().has<Animator>(e)) throw std::runtime_error("the entity has no animation component");
        const Animator& a = host_.scene().registry().get<Animator>(e);
        animation::Look look{state, std::min(args.value("time", 0.0f), 0.9999f), {}, args.value("next", std::string())};
        look.nextPhase = std::min(args.value("nextTime", 0.0f), 0.9999f);
        look.fade      = args.value("fade", 0.5f);
        if (args.contains("parameters")) for (const auto& [parameter, value] : args["parameters"].items()) {
            if (std::none_of(a.parameters.begin(), a.parameters.end(), [&](const AnimationParameter& p) { return p.name == parameter; })) throw std::runtime_error("the animation has no parameter \"" + parameter + "\"");
            look.values[parameter] = value.is_boolean() ? (value.get<bool>() ? 1.0f : 0.0f) : value.get<float>();
        }
        const Rig* rig = animation::rigOf(host_.scene().find<MeshRenderer>(e), &a);
        if (rig && !look.next.empty()) {
            const auto in = [&](const AnimationLayer& l, const std::string& n) { return std::any_of(l.states.begin(), l.states.end(), [&](const AnimationState& s) { return animation::stateName(s, *rig) == n; }); };
            const auto layer = std::find_if(a.layers.begin(), a.layers.end(), [&](const AnimationLayer& l) { return in(l, state); });
            if (layer == a.layers.end() || !in(*layer, look.next)) throw std::runtime_error("there is no state \"" + look.next + "\" in the layer of \"" + state + "\"");
        }
        if (!animation::preview(host_.scene(), e, look)) throw std::runtime_error("there is no state or clip \"" + state + "\"; see get_model");
        summary    = "previewed " + state;
        json clips = json::object();
        for (const auto& [clip, share] : animation::shares(*rig, a, state, look.values)) clips[clip] = std::round(share * 1000.0f) / 1000.0f;
        return {{"preview", true}, {"entity", host_.scene().name(e)}, {"name", state}, {"clips", clips}, {"seconds", animation::duration(*rig, a, state, look.values)}};
    }
    if (name == "set_input") return setInput(args, summary);
    if (name == "get_input") {
        summary      = "read the input mapping";
        json sources = json::array();
        for (int i = 0; i < kInputSources; ++i) sources.push_back(inputSourceName(static_cast<InputSource>(i)));
        return {{"actions", SceneJson::toJson(host_.scene().environment.input)}, {"sources", sources}};
    }
    if (name == "get_events") {
        summary = "read the game events";
        if (!host_.runtime()) throw std::runtime_error("the game is not running");
        return gameEvents(args.value("since", uint64_t{0}), static_cast<size_t>(std::clamp(args.value("limit", 100), 1, 1000)));
    }

    if (name == "set_environment") {
        requireEditable();
        Environment env = host_.scene().environment;
        std::string warning;
        SceneJson::read(args, env, baseDir(host_.sceneFile()), warning);
        if (!warning.empty()) throw std::runtime_error(warning);
        host_.commitEdit();
        host_.scene().environment = env;
        host_.commitEdit();
        summary = "changed the environment";
        return {{"environment", SceneJson::toJson(env, baseDir(host_.sceneFile()))}};
    }
    if (name == "get_audio") {
        summary = "listened to the game";
        if (!host_.runtime()) throw std::runtime_error("the game is not running; use step_simulation first");
        return audio(1000);
    }
    if (name == "select_entity") {
        if (args.contains("entities")) {
            std::vector<entt::entity> all;
            json                      names = json::array();
            for (const json& one : args["entities"]) if (const entt::entity x = findEntity(one); std::ranges::find(all, x) == all.end()) all.push_back(x), names.push_back(host_.scene().name(x));
            host_.scene().select(all);
            summary = "selected " + plural(all.size(), "object");
            return {{"selected", std::move(names)}};
        }
        const entt::entity e   = args.contains("entity") ? findEntity(args["entity"]) : entt::entity{entt::null};
        host_.scene().selected = e;
        summary                = e == entt::null ? "cleared the selection" : "selected " + host_.scene().name(e);
        return {{"selected", e == entt::null ? json() : json(host_.scene().name(e))}};
    }
    if (name == "view_camera") {
        const entt::entity e = args.contains("camera") ? findEntity(args["camera"]) : entt::entity{entt::null};
        if (e != entt::null && !host_.scene().has<GameCamera>(e)) throw std::runtime_error("\"" + host_.scene().name(e) + "\" has no camera component");
        host_.viewCamera(e, args.value("blend", -1.0f));
        summary = e == entt::null ? "stopped choosing the camera" : "looked through " + host_.scene().name(e);
        return {{"camera", e == entt::null ? json() : json(host_.scene().name(e))}};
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
        if (args.contains("to")) {
            host_.commitEdit();
            History* history = host_.undoHistory();
            if (!history) throw std::runtime_error("not possible here");
            const size_t to = args["to"].get<size_t>(), from = history->place();
            if (to >= history->count()) throw std::runtime_error("there are only " + std::to_string(history->count() - 1) + " steps");
            const Locks locks(host_.scene());
            history->go(host_.scene(), to);
            if (const std::string problem = locks.problem(host_.scene()); !problem.empty()) {
                history->go(host_.scene(), from);
                throw std::runtime_error(problem);
            }
            summary = "went to step " + std::to_string(to) + " of the undo list";
            return state();
        }
        int steps = 1;
        if (args.value("mine", false) && (steps = host_.agentSteps()) == 0) throw std::runtime_error("the last edit is not one of an agent");
        for (int i = 0; i < steps; ++i) {
            const Locks locks(host_.scene());
            if (!(name == "undo" ? host_.undoEdit() : host_.redoEdit())) throw std::runtime_error("nothing to " + name);
            if (const std::string problem = locks.problem(host_.scene()); !problem.empty()) {
                name == "undo" ? host_.redoEdit() : host_.undoEdit();
                throw std::runtime_error(problem);
            }
        }
        summary = steps > 1 ? "undid " + std::to_string(steps) + " edits" : name == "undo" ? "undid an edit" : "redid an edit";
        return state();
    }
    if (name == "new_scene") {
        requireNoUnsavedChanges(args);
        host_.newScene();
        summary = "started a new scene";
        return state();
    }
    if (name == "recover_scene") {
        requireNoUnsavedChanges(args);
        std::string message;
        if (!host_.recoverScene(message)) throw std::runtime_error("the scene could not be recovered: " + message);
        summary     = "recovered unsaved changes";
        json result = getScene();
        if (!message.empty()) result["warning"] = message;
        return result;
    }
    if (name == "open_scene") {
        const std::string path = args.at("path").get<std::string>();
        requireNoUnsavedChanges(args);
        std::string message;
        if (!host_.openSceneFile(MeshLibrary::toUtf8(scenePath(path)), message)) {
            throw std::runtime_error("the scene could not be opened: " + message);
        }
        summary = "opened " + path;
        json result = getScene();
        if (!message.empty()) result["warning"] = message;
        return result;
    }
    throw std::runtime_error("unknown tool \"" + name + "\"");
}

static json cameraJson(const Camera& cam);

json AgentTools::state() const {
    json j       = {{"play", !host_.isPlaying() ? "stopped" : host_.isPaused() ? "paused" : "playing"}};
    j["file"]    = host_.sceneFile().empty() ? json() : json(host_.sceneFile());
    j["unsaved"] = host_.hasUnsavedChanges();
    if (const Project* p = host_.project()) j["project"] = p->name;
    if (const auto lost = host_.recoverable()) j["recoverable"] = lost->empty() ? "an untitled scene" : *lost;
    j["entityCount"] = host_.scene().entities().size();
    return j;
}

json AgentTools::getScene(const json& args) const {
    const Scene&  scene = host_.scene();
    const Camera& cam   = host_.camera();
    json          j     = state();
    j["selected"]       = scene.selected != entt::null ? json(scene.name(scene.selected)) : json();
    const entt::entity viewed = host_.viewedCamera();
    j["viewedCamera"]   = viewed != entt::null ? json(scene.name(viewed)) : json();
    j["camera"]         = cameraJson(cam);
    const bool outline = args.value("outline", false);
    if (!outline) {
        j["environment"] = SceneJson::toJson(scene.environment, baseDir(host_.sceneFile()));
        json actions     = json::array();
        for (const InputAction& a : scene.environment.input.actions) actions.push_back(a.name);
        j["inputActions"] = std::move(actions);
    }
    j["entities"]       = json::array();
    const int         offset = std::max(args.value("offset", 0), 0), limit = std::clamp(args.value("limit", 500), 0, 5000);
    const std::string search = lowerCase(args.value("search", ""));
    const auto        base   = baseDir(host_.sceneFile());
    int               total  = 0;
    const auto        has    = args.value("has", std::vector<std::string>{});
    const std::string tag    = args.value("tag", "");
    const auto        known  = SceneJson::keys();
    for (const std::string& key : has) if (std::ranges::find(known, key) == known.end()) throw std::runtime_error("there is no component \"" + key + "\"");
    const entt::entity beneath = args.contains("beneath") ? findEntity(args["beneath"]) : entt::entity{entt::null};
    std::optional<glm::vec3> near_;
    if (args.contains("near")) {
        if (args["near"].is_array()) SceneJson::read(args, "near", near_.emplace(0.0f));
        else near_ = scene.world(findEntity(args["near"])).position;
    }
    float radius = 5.0f;
    SceneJson::read(args, "radius", radius, 0.0f, 100000.0f);
    const std::vector<entt::entity> all(scene.entities());
    for (const entt::entity e : all) {
        if (beneath != entt::null && !scene.isWithin(e, beneath)) continue;
        if (!std::ranges::all_of(has, [&](const std::string& key) { return SceneJson::has(scene, e, key); })) continue;
        if (!tag.empty()) if (const Tags* tags = scene.find<Tags>(e); !tags || !tags->has(tag)) continue;
        if (near_) {
            const auto own = placement::box(scene, e, false);
            if (scene.has<UiElement>(e) || (own ? own->distance(*near_) : glm::distance(scene.world(e).position, *near_)) > radius) continue;
        }
        if (!search.empty() && lowerCase(scene.name(e)).find(search) == std::string::npos) continue;
        const int index = total++;
        if (index >= offset && index - offset < limit) j["entities"].push_back(outline ? outlineJson(scene, e) : entityJson(scene, e, base));
    }
    if (total - offset > limit) j["omitted"] = total - offset - limit;
    return j;
}

entt::entity AgentTools::findEntity(const json& ref) const {
    const Scene& scene = host_.scene();
    if (ref.is_number_integer()) {
        const int64_t      id    = ref.get<int64_t>();
        const entt::entity found = id > 0 && id <= UINT32_MAX ? scene.findById(static_cast<EntityId>(id)) : entt::entity{entt::null};
        if (found == entt::null) throw std::runtime_error("there is no entity with id " + ref.dump());
        return found;
    }
    if (!ref.is_string()) throw std::runtime_error("an entity must be given by name or id");
    const std::string name  = ref.get<std::string>();
    entt::entity      found = entt::null;
    for (const entt::entity e : scene.entities()) {
        if (scene.name(e) != name) continue;
        if (found != entt::null) throw std::runtime_error("several entities are named \"" + name + "\"; use the id");
        found = e;
    }
    if (found == entt::null) throw std::runtime_error("there is no entity named \"" + name + "\"");
    return found;
}

json AgentTools::resolveTarget(json item) const {
    // Files can be called as list_assets does, unless there is one with that path beside the scene.
    const auto file = [&](json& name) {
        if (!name.is_string()) return;
        const std::string           asked = name.get<std::string>();
        const PartPath              part  = splitPart(asked);
        const std::filesystem::path path  = files::toPath(part.file);
        std::error_code             ec;
        if (asked.empty() || path.is_absolute() || std::filesystem::exists(baseDir(host_.sceneFile()) / path, ec)) return;
        if (const AssetInfo* asset = host_.assets().find(part.file)) name = asset->path + (part.part.empty() ? "" : "#" + part.part);
    };
    const auto fileIn = [&](const char* component, const char* key) {
        const auto c = item.find(component);
        if (c != item.end() && c->is_object() && c->contains(key)) file((*c)[key]);
    };
    fileIn("mesh", "model");
    fileIn("sound", "file");
    if (const auto s = item.find("scripts"); s != item.end() && s->is_object() && s->contains("files") && (*s)["files"].is_array()) {
        for (json& f : (*s)["files"]) if (f.is_object() && f.contains("file")) file(f["file"]); else file(f);
    }
    if (const auto f = item.find("facing"); f != item.end()) {
        if (item.contains("rotation")) throw std::runtime_error("give either \"rotation\" or \"facing\"");
        glm::vec3 to(0.0f);
        SceneJson::read(item, "facing", to);
        if (glm::dot(to, to) < 1e-12f) throw std::runtime_error("\"facing\" must be a direction");
        Transform t;
        t.setFromMatrix(glm::mat4_cast(decals::facing(to)));
        item["rotation"] = SceneJson::toJson(t.rotation);
        item.erase("facing");
    }
    auto resolve = [&](json& owner) {
        if (!owner.is_object()) return;
        for (const char* key : {"target", "focus"}) if (const auto it = owner.find(key); it != owner.end() && !it->is_null()) *it = host_.scene().id(findEntity(*it));
    };
    for (const char* key : {"camera", "joint", "navigator"}) if (const auto it = item.find(key); it != item.end()) resolve(*it);
    if (const auto animator = item.find("animation"); animator != item.end() && animator->is_object()) {
        if (const auto ik = animator->find("ik"); ik != animator->end() && ik->is_array()) for (json& x : *ik) resolve(x);
    }
    if (const auto scripts = item.find("scripts"); scripts != item.end() && scripts->is_object() && scripts->contains("files") && (*scripts)["files"].is_array()) {
        for (json& script : (*scripts)["files"]) {
            if (!script.is_object()) continue;
            for (const auto& [key, unused] : script.items()) if (key != "file" && key != "values") throw std::runtime_error("unknown property \"" + key + "\" of a script; allowed: file, values");
            if (!script.contains("values") || !script["values"].is_object()) continue;
            for (auto& [key, value] : script["values"].items()) {
                const auto resolved = [&](json& v) { if (v.is_object() && v.contains("entity") && !v["entity"].is_null()) v["entity"] = host_.scene().id(findEntity(v["entity"])); };
                resolved(value);
                if (value.is_object() && value.contains("list") && value["list"].is_array()) for (json& x : value["list"]) resolved(x);
                else if (value.is_array()) for (json& x : value) resolved(x);
            }
        }
    }
    return item;
}

void AgentTools::place(entt::entity e, json& item, bool created) const {
    Scene&             scene = host_.scene();
    const auto         ref   = item.find("parent");
    const bool         given = ref != item.end();
    entt::entity       parent = given ? ref->is_null() ? entt::entity{entt::null} : findEntity(*ref) : scene.parent(e), before = entt::null;
    if (item.contains("before")) {
        before = findEntity(item["before"]);
        if (given && scene.parent(before) != parent) throw std::runtime_error("\"before\" must be a child of the given parent");
        parent = scene.parent(before);
    }
    if (given || before != entt::null) {
        if (scene.isWithin(parent, e)) throw std::runtime_error("an entity cannot be placed beneath itself");
        // Without this, an update that only repeats the current parent would change the order.
        if (created || before != entt::null || parent != scene.parent(e)) scene.setParent(e, parent, before, !created);
        if (created && parent != entt::null) scene.transform(e).position = glm::vec3(0.0f);
    }
    const std::string space = item.value("space", "local");
    if (space != "local" && space != "world") throw std::runtime_error("\"space\" must be local or world");
    if (space == "world" && scene.parent(e) != entt::null && (item.contains("position") || item.contains("rotation") || item.contains("scale"))) {
        WorldTransform world = scene.world(e);
        Transform      t     = world.asTransform();
        SceneJson::read(item, "position", t.position);
        SceneJson::read(item, "rotation", t.rotation);
        SceneJson::read(item, "scale", t.scale);
        scene.setWorld(e, {t.position, item.contains("rotation") ? t.orientation() : world.rotation, glm::max(t.scale, glm::vec3(kMinScale))});
        for (const char* key : {"position", "rotation", "scale"}) item.erase(key);
    }
    for (const char* key : {"parent", "before", "space"}) item.erase(key);
}

AgentTools::Spot AgentTools::takeSpot(json& item) const {
    Spot       spot;
    const bool placed = item.contains("position");
    if (const auto rest = item.find("rest"); rest != item.end()) {
        if (rest->is_boolean()) spot.drop = rest->get<bool>();
        else spot.on = findEntity(*rest);
    }
    if (item.contains("beside")) spot.beside = findEntity(item["beside"]);
    if (spot.on != entt::null && spot.beside != entt::null) throw std::runtime_error("with \"beside\", \"rest\" can only be true");
    if ((item.contains("side") || item.contains("gap")) && spot.beside == entt::null) throw std::runtime_error("\"side\" and \"gap\" are for \"beside\"");
    const std::string side = item.value("side", "+x");
    if (side.size() != 2 || (side[0] != '+' && side[0] != '-') || side[1] < 'x' || side[1] > 'z') throw std::runtime_error("\"side\" must be +x, -x, +y, -y, +z or -z");
    spot.axis   = side[1] - 'x';
    spot.higher = side[0] == '+';
    spot.centre = !placed;
    SceneJson::read(item, "gap", spot.gap, -1000.0f, 1000.0f);
    for (const char* key : {"rest", "beside", "side", "gap"}) item.erase(key);
    return spot;
}

void AgentTools::settle(entt::entity e, const Spot& spot) {
    Scene& scene = host_.scene();
    for (const entt::entity other : {spot.on, spot.beside}) if (other != entt::null && scene.isWithin(other, e)) throw std::runtime_error("an entity cannot be placed relative to itself");
    if (spot.on != entt::null) placement::beside(scene, e, spot.on, 1, true, 0.0f, spot.centre);
    if (spot.beside != entt::null) placement::beside(scene, e, spot.beside, spot.axis, spot.higher, spot.gap, spot.centre);
    if (spot.drop && !placing_) placing_ = std::make_unique<PhysicsWorld>(scene);
    else if (placing_) placing_->refresh(scene, e);
    if (!spot.drop) return;
    if (!placement::box(scene, e)) throw std::runtime_error("\"" + scene.name(e) + "\" has no size, so it cannot rest on something");
    if (!placement::drop(scene, *placing_, e)) throw std::runtime_error("there is nothing below \"" + scene.name(e) + "\" that it could rest on");
    placing_->refresh(scene, e);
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

void checkName(const Scene& scene, entt::entity entity) {
    const std::string& name = scene.name(entity);
    if (name.empty()) throw std::runtime_error("names must not be empty");
    for (const entt::entity e : scene.entities()) {
        if (e != entity && scene.name(e) == name) throw std::runtime_error("the name \"" + name + "\" is already used");
    }
}

// Applies an edit completely, as one undo step, or not at all.
template <typename Edit>
void transaction(EngineHost& host, Edit edit) {
    host.commitEdit();
    Scene&           scene    = host.scene();
    const SceneState before   = scene.state();
    const EntityId   selected = scene.selectedId();
    const Locks      locks(scene);
    try {
        edit(scene);
        materials::follow(scene);
        if (const std::string problem = locks.problem(scene); !problem.empty()) throw std::runtime_error(problem);
    } catch (...) {
        scene.setState(before, selected);
        materials::follow(scene);  // those that were changed already are as before, too
        throw;
    }
    std::string problem;
    const bool  written = materials::write(problem);
    host.commitEdit();
    if (!written) throw std::runtime_error("the scene has changed, but a material could not be saved: " + problem);
}

// Changes the entity as described; throws if a file cannot be loaded.
void change(Scene& scene, entt::entity e, const json& item, const std::filesystem::path& dir) {
    if (const auto m = item.find("material"); m != item.end() && m->is_object() && m->size() > 1 && m->contains("file") && (*m)["file"].is_string() && !(*m)["file"].get_ref<const std::string&>().empty()) {
        throw std::runtime_error("a material file has its own values: give only \"file\", and change the values with the tool material");
    }
    EntityData  data = scene.data(e);
    std::string warning;
    SceneJson::read(item, data, dir, warning);
    if (!warning.empty()) throw std::runtime_error(warning);
    scene.setData(e, data);
    // Animations refer to things in the model by name, where mistakes would otherwise go unnoticed.
    const Rig* rig = animation::rigOf(scene.find<MeshRenderer>(e), scene.find<Animator>(e));
    if (const Animator* animator = scene.find<Animator>(e); animator && item.contains("animation")) {
        if (const std::string problem = animation::problem(*animator, rig); !problem.empty()) throw std::runtime_error(problem + "; see get_model");
    }
    // So do scripts to their properties.
    if (Scripts* scripts = scene.find<Scripts>(e); scripts && item.contains("scripts")) {
        for (ScriptFile& file : scripts->files) {
            const scripting::ScriptInfo& info = scripting::describe(file.path);
            if (!info.error.empty()) throw std::runtime_error(files::fileName(file.path) + ": " + info.error);
            for (auto& [name, value] : file.values) {
                const scripting::Property* p = info.find(name);
                // Three numbers look like a vector.
                if (const glm::vec3* v = std::get_if<glm::vec3>(&value); v && p && std::holds_alternative<ScriptList>(p->value) && std::holds_alternative<double>(p->item)) value = ScriptList{{double(v->x), double(v->y), double(v->z)}};
                if (p && p->fits(value)) continue;
                if (p && !p->options.empty() && p->value.index() == value.index()) {
                    std::string options;
                    for (const std::string& o : p->options) options += (options.empty() ? "" : ", ") + o;
                    throw std::runtime_error("\"" + name + "\" of " + files::fileName(file.path) + " must be one of: " + options);
                }
                if (p && std::holds_alternative<ScriptList>(p->value)) throw std::runtime_error("\"" + name + "\" of " + files::fileName(file.path) + " must be a list whose items are like " + SceneJson::toJson(toValue(p->item)).dump());
                std::string names;
                for (const auto& x : info.properties) names += (names.empty() ? "" : ", ") + x.name;
                if (p) throw std::runtime_error("\"" + name + "\" of " + files::fileName(file.path) + " must be like " + SceneJson::toJson(p->value).dump());
                throw std::runtime_error(files::fileName(file.path) + " has no property \"" + name + "\"; it has: " + (names.empty() ? "none" : names));
            }
        }
    }
    if (const BoneAttachment* attachment = scene.find<BoneAttachment>(e); attachment && item.contains("attachment")) {
        const entt::entity parent = scene.parent(e);
        const Rig*         other  = parent == entt::null ? nullptr : animation::rigOf(scene.find<MeshRenderer>(parent));
        if (!other || other->findNode(attachment->bone) < 0) throw std::runtime_error("the parent has no bone \"" + attachment->bone + "\"; see get_model");
    }
}

// The same, with presets.
void apply(Scene& scene, entt::entity e, json item, const std::filesystem::path& dir) {
    const auto animation = item.find("animation");
    if (animation != item.end() && animation->is_object() && animation->contains("preset")) {
        if ((*animation)["preset"] != "locomotion") throw std::runtime_error("the only preset is \"locomotion\"");
        animation->erase("preset");
        // It depends on the model, its size and all of its clips.
        json first         = item;
        first["animation"] = json::object();
        if (animation->contains("clipFiles")) first["animation"]["clipFiles"] = (*animation)["clipFiles"];
        change(scene, e, first, dir);
        if (!animation::setUpWalking(scene, e)) throw std::runtime_error("the preset needs clips whose names contain idle, and walk, jog, run or sprint; see get_model");
    }
    change(scene, e, item, dir);
}

}  // namespace

entt::entity AgentTools::makeEntity(const json& description, const std::filesystem::path& dir) {
    Scene& scene = host_.scene();
    static const json schema = {{"properties", entityProperties()}};
    checkKeys(description, schema);
    json       item  = resolveTarget(description);
    const Spot spot  = takeSpot(item);
    auto       given = [&](const char* key) { return item.contains(key) && !item[key].is_null(); };

    EntityData  parsed;  // to know which defaults to start from
    std::string warning;
    SceneJson::read(item, parsed, dir, warning);
    if (!warning.empty()) throw std::runtime_error(warning);

    entt::entity e;
    const bool   character = given("player") && !given("animation");
    int          human     = -1;
    if (given("player") && !item.contains("mesh") && !given("material")) {
        if (const std::string path = host_.playerModel(); !path.empty()) human = MeshLibrary::load(path, warning);
    }
    if (const auto& mesh = parsed.get<MeshRenderer>()) {
        const bool plane = mesh->shape == PrimitiveType::Plane;
        if (mesh->block) e = scene.addBlock(*mesh->block, host_.freeSpot(2.0f));
        else if (mesh->modelId >= 0) e = scene.addModel(mesh->modelId, host_.freeSpot(0.92f));
        else e = scene.add(mesh->shape, host_.freeSpot(plane ? 2.9f : 0.92f) + glm::vec3(0, plane ? 0.001f : 0.5f, 0));
    } else if (human >= 0) {
        e = scene.addModel(human, host_.freeSpot(0.6f), "Player");
    } else if (given("decal")) {
        Transform t;
        t.position = host_.freeSpot(0.6f);
        t.rotation = {-90.0f, 0.0f, 0.0f};
        t.scale    = {1.0f, 1.0f, 0.5f};
        e          = scene.addDecal(t);
    } else if (given("material")) {
        throw std::runtime_error("a material needs a mesh or a decal");
    } else if (given("player")) {
        e = scene.addPlayer(host_.freeSpot(0.6f) + glm::vec3(0, 0.5f, 0));
    } else if (given("light")) {
        e = scene.addLight({host_.camera().target.x, 2.5f, host_.camera().target.z}, parsed.get<Light>()->type);
    } else if (given("camera")) {
        Transform t;
        t.position = {0, 2, 5};
        e          = scene.addCamera(parsed.get<GameCamera>()->mode, t);
    } else if (given("terrain")) {
        e = scene.addTerrain({0, 0, 0});
    } else if (given("sound")) {
        e = scene.addSound(parsed.get<AudioSource>()->path, parsed.get<AudioSource>()->soundId, {host_.camera().target.x, 1.0f, host_.camera().target.z});
    } else if (const auto& ui = parsed.get<UiElement>()) {
        e              = scene.addUi(ui->kind);
        UiElement& own = *scene.find<UiElement>(e);
        own.text.clear();  // without the samples
        own.value = 0.0f;
        if (!item.contains("position")) item["position"] = {0, 0, 0};
    } else if (const auto& particles = parsed.get<ParticleEmitter>()) {
        e = scene.addEffect(particles->effect, host_.freeSpot(0.6f) + glm::vec3(0, 0.1f, 0));
        scene.registry().remove<Light>(e);  // that is for the agent to say
    } else {
        e = scene.addEmpty(host_.freeSpot(0.92f) + glm::vec3(0, 0.5f, 0));
    }
    place(e, item, true);
    apply(scene, e, item, dir);
    // Explicit values win over those that suit the clips.
    if (character && !item.contains("animation") && animation::setUpPlayer(scene, e)) change(scene, e, {{"player", item["player"]}}, dir);
    if (given("navigator") && !given("player") && !item.contains("animation") && animation::setUpNavigator(scene, e)) change(scene, e, {{"navigator", item["navigator"]}}, dir);
    settle(e, spot);
    checkName(scene, e);
    return e;
}

json AgentTools::createEntities(const json& args, std::string& summary) {
    requireEditable();
    const json&               items  = batch(args, "entities");
    const auto                dir    = baseDir(host_.sceneFile());
    std::vector<entt::entity> created;

    transaction(host_, [&](Scene& scene) {
        const entt::entity selected = scene.selected;  // leave the user's selection alone
        for (size_t i = 0; i < items.size(); ++i) {
            try {
                const entt::entity e = makeEntity(items[i], dir);
                created.push_back(e);
            } catch (const std::exception& e) {
                throw std::runtime_error("entities[" + std::to_string(i) + "]: " + e.what() + " (nothing was created)");
            }
        }
        scene.selected = selected;
    });

    json result = json::array();
    for (const entt::entity e : created) result.push_back(entityJson(host_.scene(), e, dir));
    summary = "created " + (created.size() == 1 ? host_.scene().name(created[0]) : plural(created.size(), "object"));
    return {{"created", result}};
}

json AgentTools::updateEntities(const json& args, std::string& summary) {
    requireEditable();
    const json& items = batch(args, "updates");
    json        schema = {{"properties", entityProperties()}};
    schema["properties"]["entity"] = entityRef();
    const auto                dir = baseDir(host_.sceneFile());
    std::vector<entt::entity> changed;

    transaction(host_, [&](Scene& scene) {
        for (size_t i = 0; i < items.size(); ++i) {
            try {
                checkKeys(items[i], schema);
                json item = resolveTarget(items[i]);
                if (!item.contains("entity")) throw std::runtime_error("\"entity\" is missing");
                const entt::entity e    = findEntity(item["entity"]);
                const Spot         spot = takeSpot(item);
                place(e, item, false);
                apply(scene, e, item, dir);
                settle(e, spot);
                materials::follow(scene, scene.id(e));
                if (item.contains("name")) checkName(scene, e);
                if (std::find(changed.begin(), changed.end(), e) == changed.end()) changed.push_back(e);
            } catch (const std::exception& e) {
                throw std::runtime_error("updates[" + std::to_string(i) + "]: " + e.what() + " (nothing was changed)");
            }
        }
    });

    json updated = json::array();
    for (const entt::entity e : changed) updated.push_back(entityJson(host_.scene(), e, dir));
    summary = "changed " + (changed.size() == 1 ? host_.scene().name(changed[0]) : plural(changed.size(), "object"));
    return {{"updated", updated}};
}

json AgentTools::duplicateEntities(const json& args, std::string& summary) {
    requireEditable();
    const entt::entity        e = findEntity(args.at("entity"));
    std::vector<entt::entity> made;
    transaction(host_, [&](Scene& scene) {
        const entt::entity selected = scene.selected;
        if (args.contains("positions")) {
            if (args.contains("count") || args.contains("distance")) throw std::runtime_error("give either \"positions\" or \"count\"");
            const json& list = args["positions"];
            if (!list.is_array() || list.empty() || list.size() > placement::kMostCopies) throw std::runtime_error("\"positions\" must be a list of 1 to " + std::to_string(placement::kMostCopies) + " places");
            for (const json& at : list) {
                glm::vec3 to(0.0f);
                SceneJson::read({{"positions", at}}, "positions", to);
                const entt::entity copy = scene.duplicate(e);
                placement::move(scene, copy, to - scene.world(copy).position);
                made.push_back(copy);
            }
        } else if (args.contains("count")) {
            const auto n = args["count"].get<std::vector<int64_t>>();
            const auto most = static_cast<int64_t>(placement::kMostCopies);
            if (n.size() != 3 || std::ranges::any_of(n, [&](int64_t v) { return v < 1 || v > most; }) || n[0] * n[1] > most || n[0] * n[1] * n[2] > most) throw std::runtime_error("\"count\" must be 3 numbers from 1, for at most " + std::to_string(most) + " in all");
            glm::vec3 distance(0.0f);
            SceneJson::read(args, "distance", distance);
            made = placement::repeat(scene, e, {n[0], n[1], n[2]}, distance);
        } else {
            glm::vec3 distance(0.0f);
            SceneJson::read(args, "distance", distance);
            made.push_back(scene.duplicate(e));
            if (args.contains("distance")) placement::move(scene, made[0], scene.world(e).position + distance - scene.world(made[0]).position);
        }
        if (args.value("rest", false)) for (const entt::entity copy : made) settle(copy, {.drop = true});
        scene.selected = selected;
    });
    json list = json::array();
    for (const entt::entity copy : made) list.push_back({{"id", host_.scene().id(copy)}, {"name", host_.scene().name(copy)}, {"position", SceneJson::toJson(host_.scene().world(copy).position)}});
    summary = "duplicated " + host_.scene().name(e) + (made.size() == 1 ? "" : " " + std::to_string(made.size()) + " times");
    return {{"created", std::move(list)}};
}

json AgentTools::copyEntities(const json& args, std::string& summary) {
    Scene&                    scene = host_.scene();
    const std::vector<EntityId> selected = scene.selectedIds();
    std::vector<entt::entity> all;
    for (const json& one : args.at("entities")) all.push_back(findEntity(one));
    scene.select(all);  // finds those that are beneath others
    all = scene.selectedTops();
    scene.selectIds(selected);
    copied_ = editing::copy(scene, all);
    summary = "copied " + (all.size() == 1 ? scene.name(all[0]) : plural(all.size(), "object"));
    return {{"copied", all.size()}, {"withThoseBeneath", copied_.entities.size()}};
}

json AgentTools::pasteEntities(const json& args, std::string& summary) {
    requireEditable();
    if (copied_.entities.empty()) throw std::runtime_error("nothing has been copied yet; use copy_entities");
    const entt::entity        parent = args.contains("parent") ? findEntity(args["parent"]) : entt::entity{entt::null};
    std::vector<entt::entity> made;
    transaction(host_, [&](Scene& scene) {
        const std::vector<EntityId> selected = scene.selectedIds();
        made = editing::paste(scene, copied_, parent);
        if (args.contains("position")) {
            glm::vec3 to(0.0f);
            SceneJson::read(args, "position", to);
            const glm::vec3 by = to - scene.world(made.at(0)).position;
            for (const entt::entity e : made) placement::move(scene, e, by);
        }
        scene.selectIds(selected);
    });
    json list = json::array();
    for (const entt::entity e : made) list.push_back({{"id", host_.scene().id(e)}, {"name", host_.scene().name(e)}, {"position", SceneJson::toJson(host_.scene().world(e).position)}});
    summary = "pasted " + (made.size() == 1 ? host_.scene().name(made[0]) : plural(made.size(), "object"));
    return {{"created", std::move(list)}};
}

json AgentTools::undoList(std::string& summary) {
    History* history = host_.undoHistory();
    if (!history) throw std::runtime_error("not possible here");
    json steps = json::array();
    for (size_t i = 1; i < history->count(); ++i) steps.push_back({{"step", i}, {"what", history->at(i).what}, {"by", history->at(i).agent ? "agent" : "user"}});
    summary = "read the undo list";
    return {{"now", history->place()}, {"steps", std::move(steps)}};
}

json AgentTools::splitIntoAreas(const json& args, std::string& summary) {
    requireEditable();
    areas::Split s;
    transaction(host_, [&](Scene& scene) { s = areas::split(scene, std::clamp(args.value("size", 100.0f), 5.0f, 10000.0f), std::clamp(args.value("distance", 150.0f), 1.0f, 100000.0f),
                                                                std::clamp(args.value("large", 5.0f), 0.0f, 10000.0f), std::clamp(args.value("far_distance", 600.0f), 1.0f, 100000.0f)); });
    summary = "split the scene into " + std::to_string(s.areas) + " areas";
    return {{"areas", s.areas}, {"entities", s.objects}};
}

json AgentTools::material(const json& args, std::string& summary) {
    requireEditable();
    const std::string action = args.at("action").get<std::string>(), file = args.at("file").get<std::string>();
    std::string       problem;
    const AssetInfo*  asset  = host_.assets().find(file);
    const auto        folder = files::toPath(files::normalized(host_.assets().folder()));
    const std::string path   = asset ? asset->path : files::normalized(files::toUtf8(folder / files::toPath(file)));
    const auto        inside = files::toPath(path).lexically_relative(folder);
    if (!materials::isMaterialFile(path) || inside.empty() || *inside.begin() == "..") throw std::runtime_error("a material is a .material file in the asset folder");
    const auto dir = baseDir(host_.sceneFile());
    // As for a scene: paths are relative to the scene file.
    const auto read = [&](Surface& s) {
        if (!args.contains("values")) return;
        static const json schema = [] {
            json s = {{"properties", entityProperties()["material"]["properties"]}};
            for (const char* key : {"file", "imported"}) s["properties"].erase(key);
            return s;
        }();
        checkKeys(args["values"], schema);
        std::string warning;
        SceneJson::readMaterial(args["values"], s, dir, warning);
        if (!warning.empty()) throw std::runtime_error(warning);
    };
    const auto result = [&](const Surface& s) {
        json users = json::array();
        for (const entt::entity e : host_.scene().entities()) if (const Surface* own = host_.scene().find<Surface>(e); own && own->file == path && users.size() < 100) users.push_back(host_.scene().name(e));
        return json{{"file", path}, {"values", SceneJson::materialValues(s, dir)}, {"usersInScene", materials::users(host_.scene(), path)}, {"users", std::move(users)}};
    };
    std::error_code ec;
    if (action == "make") {
        if (std::filesystem::exists(files::toPath(path), ec)) throw std::runtime_error("there is a file with this name already; use change");
        const entt::entity e = args.contains("entity") ? findEntity(args["entity"]) : entt::entity{entt::null};
        if (e == entt::null && !args.contains("values")) throw std::runtime_error("make needs \"entity\" or \"values\"");
        Surface s;
        if (e != entt::null) {
            const Surface* own = host_.scene().find<Surface>(e);
            if (!own) throw std::runtime_error("\"" + host_.scene().name(e) + "\" has no material");
            if (own->imported) throw std::runtime_error("\"" + host_.scene().name(e) + "\" has the materials of its model file; give values instead, or set imported to false first");
            s = *own;
        }
        s.file.clear();
        read(s);
        transaction(host_, [&](Scene& scene) {
            if (e != entt::null && scene.locked(e)) throw std::runtime_error("\"" + scene.name(e) + "\" is locked by the user");
            if (!materials::save(scene, path, s, problem)) throw std::runtime_error(problem);
            if (e != entt::null && !materials::use(*scene.find<Surface>(e), path, problem)) throw std::runtime_error(problem);
        });
        summary = "made the material " + files::fileName(path);
        return result(s);
    }
    const materials::ContentPtr content = materials::load(path, problem);
    if (!content) throw std::runtime_error(problem);
    if (action == "show") {
        summary = "looked at the material " + files::fileName(path);
        return result(*content);
    }
    if (action != "change") throw std::runtime_error("\"action\" must be make, change or show");
    if (!args.contains("values")) throw std::runtime_error("\"values\" is missing");
    Surface s = *content;
    read(s);
    bool used = false;
    transaction(host_, [&](Scene& scene) {
        // Through one of those who use it, so that it can be undone and the locks are looked at.
        for (auto [e, own] : scene.registry().view<Surface>().each()) {
            if (own.file != path) continue;
            own = s, own.file = path;
            materials::loadTextures(own, problem);
            used = true;
            materials::follow(scene, scene.id(e));
            break;
        }
    });
    if (!used && !materials::save(host_.scene(), path, s, problem)) throw std::runtime_error(problem);
    summary = "changed the material " + files::fileName(path);
    return result(s);
}

json AgentTools::prefab(const json& args, std::string& summary) {
    requireEditable();
    const std::string action = args.at("action").get<std::string>();
    std::string       file   = args.value("file", ""), problem;
    // Before the file is written, which nothing could take back.
    const auto requireUnlocked = [&](entt::entity e, const std::string& path) {
        const Scene& scene = host_.scene();
        auto         all   = scene.registry().view<const PrefabPart>();
        const auto   refuse = [&](entt::entity x) { if (scene.locked(x)) throw std::runtime_error("\"" + scene.name(x) + "\" is locked by the user, and would change, too"); };
        for (const entt::entity x : scene.subtree(e)) refuse(x);
        for (const entt::entity x : all) if (all.get<const PrefabPart>(x).file == path) refuse(x);
    };
    if (action == "place") {
        if (file.empty()) throw std::runtime_error("\"file\" is missing");
        const AssetInfo* asset = host_.assets().find(file);
        const std::string path = asset ? asset->path : files::normalized(files::toUtf8(files::toPath(host_.assets().folder()) / files::toPath(file)));
        if (!prefabs::isPrefabFile(path)) throw std::runtime_error("a prefab is a .prefab file");
        if (!prefabs::load(path, problem)) throw std::runtime_error(problem);
        std::vector<EntityId> made;
        transaction(host_, [&](Scene& scene) {
            const auto add = [&](const std::optional<glm::vec3>& at) {
                const entt::entity e = prefabs::place(scene, path, at.value_or(glm::vec3(0.0f)), problem);
                if (e == entt::null) throw std::runtime_error(problem);
                if (!at) {
                    scene.transform(e).position = host_.freeSpot(1.0f);
                    if (const auto box = placement::box(scene, e)) placement::move(scene, e, {0.0f, -box->low.y, 0.0f});
                }
                if (args.value("rest", false)) settle(e, {.drop = true});
                made.push_back(scene.id(e));
            };
            if (args.contains("position")) {
                if (args.contains("positions")) throw std::runtime_error("give either \"position\" or \"positions\"");
                glm::vec3 at(0.0f);
                SceneJson::read(args, "position", at);
                return add(at);
            }
            if (!args.contains("positions")) return add(std::nullopt);
            const json& list = args["positions"];
            if (!list.is_array() || list.empty() || list.size() > placement::kMostCopies) throw std::runtime_error("\"positions\" must be a list of 1 to " + std::to_string(placement::kMostCopies) + " places");
            for (const json& p : list) {
                glm::vec3 at(0.0f);
                SceneJson::read({{"positions", p}}, "positions", at);
                add(at);
            }
        });
        const Scene& scene = host_.scene();
        json         list  = json::array();
        for (const EntityId id : made) {
            const entt::entity e = scene.findById(id);
            list.push_back({{"id", id}, {"name", scene.name(e)}, {"position", SceneJson::toJson(scene.world(e).position)}});
        }
        summary = "placed " + files::fileName(path) + (made.size() == 1 ? "" : " " + std::to_string(made.size()) + " times");
        return {{"created", std::move(list)}};
    }
    if (!args.contains("entity")) throw std::runtime_error("\"entity\" is missing");
    const entt::entity e  = findEntity(args["entity"]);
    const std::string  of = host_.scene().name(e);
    if (action == "make") {
        if (file.empty()) {
            file = of.empty() ? "prefab" : of;
            for (char& c : file) if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 32) c = '_';
            file = "prefabs/" + file + prefabs::kExtension;
        }
        const std::filesystem::path folder = files::toPath(files::normalized(host_.assets().folder()));
        const std::string           path   = files::normalized(files::toUtf8(folder / files::toPath(file)));
        const auto                  inside = files::toPath(path).lexically_relative(folder);
        if (!prefabs::isPrefabFile(path) || inside.empty() || *inside.begin() == "..") throw std::runtime_error("a prefab is a .prefab file in the asset folder");
        requireUnlocked(e, path);
        transaction(host_, [&](Scene& scene) { if (!prefabs::save(scene, e, path, problem)) throw std::runtime_error(problem); });
        summary = "made a prefab of " + of;
        return {{"file", path}, {"entity", host_.scene().id(findEntity(args["entity"]))}};
    }
    const entt::entity top = prefabs::root(host_.scene(), e);
    if (top == entt::null) throw std::runtime_error("\"" + of + "\" is not part of a copy of a prefab");
    const EntityId    id   = host_.scene().id(top);
    const std::string path = host_.scene().find<PrefabPart>(top)->file;
    if (action == "apply") {
        requireUnlocked(top, path);
        transaction(host_, [&](Scene& scene) { if (!prefabs::save(scene, top, path, problem)) throw std::runtime_error(problem); });
        int copies = 0;
        for (const auto [x, link] : host_.scene().registry().view<const PrefabPart>().each()) copies += link.file == path;
        summary = "changed the prefab " + files::fileName(path);
        return {{"file", path}, {"copiesInScene", copies}};
    }
    if (action == "revert") {
        transaction(host_, [&](Scene& scene) { prefabs::revert(scene, top); });
        summary = "reverted " + of;
        return {{"entity", id}};
    }
    if (action == "unlink") {
        transaction(host_, [&](Scene& scene) { prefabs::unlink(scene, top); });
        summary = "unlinked " + of;
        return {{"entity", id}};
    }
    if (action != "changes") throw std::runtime_error("\"action\" must be make, place, apply, revert, unlink or changes");
    const Scene& scene = host_.scene();
    json         list  = json::array();
    for (const entt::entity x : scene.subtree(top)) {
        const bool part = prefabs::root(scene, x) == top;
        const auto own  = part ? prefabs::changes(scene, x) : std::vector<std::string>{};
        if (!part) list.push_back({{"id", scene.id(x)}, {"name", scene.name(x)}, {"added", true}});
        else if (!own.empty()) list.push_back({{"id", scene.id(x)}, {"name", scene.name(x)}, {"changed", own}});
    }
    summary = "looked at what is different about " + of;
    return {{"file", path}, {"changes", std::move(list)}};
}

json AgentTools::checkScene(const json&, std::string& summary) const {
    json list = json::array();
    for (const check::Finding& f : check::scene(host_.scene(), scripting::describe)) {
        json j = {{"level", check::levelName(f.level)}, {"kind", f.kind}, {"text", f.text}};
        if (f.entity) j["entity"] = f.entity;
        if (f.other) j["other"] = f.other;
        list.push_back(std::move(j));
    }
    summary = "checked the scene: " + (list.empty() ? std::string("nothing found") : plural(list.size(), "finding"));
    return {{"findings", std::move(list)}};
}

json AgentTools::deleteEntities(const json& args, std::string& summary) {
    requireEditable();
    std::vector<entt::entity> entities;
    for (const json& ref : batch(args, "entities")) {
        const entt::entity e = findEntity(ref);
        if (std::find(entities.begin(), entities.end(), e) == entities.end()) entities.push_back(e);
    }

    json names = json::array();
    transaction(host_, [&](Scene& scene) {
        for (const entt::entity e : entities) {
            if (!scene.registry().valid(e)) continue;  // went with its parent
            for (const entt::entity x : scene.subtree(e)) names.push_back(scene.name(x));
            scene.remove(e);
        }
    });
    summary = "deleted " + (names.size() == 1 ? names[0].get<std::string>() : plural(names.size(), "object"));
    return {{"deleted", names}};
}

static json cameraJson(const Camera& cam) {
    return {{"target", SceneJson::toJson(cam.target)}, {"position", SceneJson::toJson(cam.position())}, {"yaw", glm::degrees(cam.yaw)},
            {"pitch", glm::degrees(cam.pitch)},        {"distance", cam.distance}};
}

json AgentTools::setCamera(const json& args, std::string& summary) {
    const entt::entity viewed = host_.viewedCamera();
    if (viewed != entt::null) {
        const bool look = host_.isPlaying() && CameraDirector::mouseLook(host_.scene(), host_.scene().id(viewed));
        if (!look) throw std::runtime_error("the view belongs to the camera \"" + host_.scene().name(viewed) + "\"; change that entity, or call view_camera without a camera first");
        for (const char* key : {"focus", "target", "position", "distance"}) if (args.contains(key)) throw std::runtime_error("only yaw and pitch can be set while the player's camera is in use");
    }
    const Camera cam = viewFrom(args, host_.camera());
    host_.camera()   = cam;
    summary          = "moved the camera";
    return cameraJson(cam);
}

Camera AgentTools::viewFrom(const json& args, Camera cam) const {
    if (args.contains("focus")) {
        const glm::vec4 sphere = placement::sphere(host_.scene(), findEntity(args["focus"]));
        cam.focus(glm::vec3(sphere), sphere.w);
    }
    SceneJson::read(args, "target", cam.target);
    SceneJson::read(args, "distance", cam.distance, 0.2f, 10000.0f);
    float yaw = glm::degrees(cam.yaw), pitch = glm::degrees(cam.pitch);
    SceneJson::read(args, "yaw", yaw, -36000.0f, 36000.0f);
    SceneJson::read(args, "pitch", pitch, -89.0f, 89.0f);
    cam.yaw        = glm::radians(yaw);
    cam.pitch      = glm::radians(pitch);
    if (args.contains("position")) {
        const bool aimed = args.contains("focus") || args.contains("target");
        if (args.contains("distance")) throw std::runtime_error("\"distance\" follows from \"position\"; give only one of them");
        if (aimed && (args.contains("yaw") || args.contains("pitch"))) throw std::runtime_error("with \"position\", give either what to look at, or yaw and pitch");
        glm::vec3 position(0.0f);
        SceneJson::read(args, "position", position);
        if (aimed) cam.lookFrom(position, cam.target);
        else cam.moveTo(position);
    }
    return cam;
}

std::optional<glm::vec2> AgentTools::heldMove(const json& args) const {
    if (!args.contains("move")) return std::nullopt;
    const auto move = args["move"].get<std::vector<float>>();
    if (move.size() != 2 || !std::isfinite(move[0]) || !std::isfinite(move[1])) throw std::runtime_error("\"move\" must have 2 numbers");
    return glm::vec2(move[0], move[1]);
}

std::map<std::string, glm::vec2> AgentTools::heldActions(const json& args) const {
    std::map<std::string, glm::vec2> actions;
    if (args.contains("actions")) {
        if (!args["actions"].is_object()) throw std::runtime_error("\"actions\" must be an object");
        for (const auto& [action, value] : args["actions"].items()) {
            if (!host_.scene().environment.input.find(action)) {
                std::string names;
                for (const InputAction& a : host_.scene().environment.input.actions) names += (names.empty() ? "" : ", ") + a.name;
                throw std::runtime_error("there is no action \"" + action + "\"; there are " + names);
            }
            glm::vec2 v(0.0f);
            if (value.is_boolean()) v.x = value.get<bool>() ? 1.0f : 0.0f;
            else if (value.is_number()) v.x = value.get<float>();
            else if (value.is_array() && value.size() == 2 && value[0].is_number() && value[1].is_number()) v = {value[0].get<float>(), value[1].get<float>()};
            else throw std::runtime_error("the action \"" + action + "\" needs true, a number or 2 numbers");
            if (!std::isfinite(v.x) || !std::isfinite(v.y)) throw std::runtime_error("number out of range");
            actions[action] = v;
        }
    }
    return actions;
}

json AgentTools::stepSimulation(const json& args, std::string& summary) {
    const float seconds = args.at("seconds").get<float>();
    if (!(seconds >= 0.01f && seconds <= kMaxSeconds)) throw std::runtime_error("\"seconds\" must be between 0.01 and 10");
    std::map<std::string, glm::vec2> actions = heldActions(args);
    const std::optional<glm::vec2>   worldMove = heldMove(args);
    if (args.value("jump", false)) actions["Jump"] = {1.0f, 0.0f};
    const bool        started = !host_.isPlaying();
    const std::string graph   = args.contains("graph") ? scriptPath(args["graph"].get<std::string>()) : "";
    if (!graph.empty()) {
        std::error_code ec;
        if (files::extension(graph) != ".graph" || !std::filesystem::exists(files::toPath(graph), ec)) throw std::runtime_error("there is no graph " + args["graph"].get<std::string>());
        scripting::follow("");  // anew, so that only what happens now counts
        scripting::follow(graph);
    }
    host_.play();  // so that the handles below stay valid
    const EntityId watched      = !graph.empty() && args.contains("graph_entity") ? host_.scene().id(findEntity(args["graph_entity"])) : 0;  // it can be gone afterwards
    const uint64_t eventsBefore = started ? 0 : host_.runtime()->eventCount();  // with what scripts said in start()
    const int      scenesBefore = host_.runtime()->sceneChanges();
    const Scene&                                     scene = host_.scene();
    struct Before {
        entt::entity   entity;
        Transform      local;
        WorldTransform world;
    };
    std::vector<Before> before;
    for (const entt::entity e : scene.entities()) before.push_back({e, scene.transform(e), scene.world(e)});
    host_.step(seconds, actions, worldMove);
    const bool otherScene = host_.runtime()->sceneChanges() != scenesBefore;
    if (otherScene) before.clear();

    json moved = json::array();
    for (const auto& [e, local, from] : before) {
        if (!scene.registry().valid(e)) continue;  // destroyed; the events tell
        const Transform& now = scene.transform(e);
        if (glm::distance(local.position, now.position) < 1e-3f && glm::distance(local.rotation, now.rotation) < 0.05f) continue;
        const Transform to = scene.world(e).asTransform();
        moved.push_back({{"id", scene.id(e)},
                         {"name", scene.name(e)},
                         {"from", SceneJson::toJson(from.position)},
                         {"position", SceneJson::toJson(to.position)},
                         {"rotation", SceneJson::toJson(to.rotation)}});
    }
    json players = json::array();
    for (const entt::entity e : scene.entities()) {
        if (!scene.has<PlayerController>(e) && !scene.has<Navigator>(e)) continue;
        const oryn::Entity player = host_.runtime()->game().entity(scene.id(e));
        json               p      = {{"id", scene.id(e)}, {"name", scene.name(e)}, {"velocity", SceneJson::toJson(player.velocity())}, {"grounded", player.grounded()}, {"crouching", player.crouching()}};
        if (scene.has<Animator>(e)) p["animation"] = player.animation();
        if (const auto goal = host_.runtime()->navigators().goal(scene.id(e))) p["goal"] = SceneJson::toJson(*goal);
        players.push_back(std::move(p));
        if (players.size() == 50) break;
    }
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "simulated %.2f s", static_cast<double>(seconds));
    summary = buffer;
    const entt::entity viewed = host_.viewedCamera();
    json result = {{"play", "paused"}, {"viewedCamera", viewed == entt::null ? json() : json(scene.name(viewed))}, {"moved", moved}, {"players", players}, {"events", gameEvents(eventsBefore, 50)}};
    if (otherScene) result["scene"] = {{"file", host_.runtime()->sceneFile()}, {"note", "the game has loaded another scene, so ids are new and `moved` is empty; see get_scene"}};
    if (host_.runtime()->quitRequested()) result["quit"] = true;
    if (!graph.empty()) result["graph"] = graphRun(graph, watched);
    if (ScriptRunner* scripts = host_.runtime()->scripts()) {
        json stopped = json::array();
        for (const ScriptRunner::Status& s : scripts->status()) {
            if (s.error.empty() || stopped.size() >= 20) continue;
            const entt::entity e = scene.findById(s.entity);
            stopped.push_back({{"file", files::fileName(s.path)}, {"entity", e == entt::null ? json() : json(scene.name(e))}, {"error", s.details}});
        }
        if (!stopped.empty()) result["stoppedScripts"] = std::move(stopped);
    }
    if (!scene.registry().view<const AudioSource>().empty() || host_.runtime()->audio().count()) {
        const json heard = audio(20);
        result["sounds"] = {{"playing", heard["playing"]}, {"count", heard["count"]}, {"loudness", heard["loudness"]}};
    }
    return result;
}

json AgentTools::graphRun(const std::string& path, EntityId wanted) const {
    const scripting::Followed  seen = scripting::followed(wanted);
    const std::vector<uint8_t> data = files::read(path);
    const graph::Graph         g    = graph::read({data.begin(), data.end()});
    scripting::follow("");
    if (!seen.entity) return {{"note", "nothing of it was done: no object with this script did anything meanwhile"}};
    if (wanted && seen.entity != wanted) return {{"note", "nothing of it was done for this object, but for " + std::to_string(seen.all) + " others"}};
    const entt::entity e = host_.scene().findById(seen.entity);
    json               j = {{"entity", seen.entity}, {"name", e == entt::null ? json() : json(host_.scene().name(e))}, {"done", json::array()}, {"notDone", json::array()}, {"values", json::array()}};
    if (seen.all > 1) j["objects"] = seen.all;
    for (const auto& n : seen.nodes) j["done"].push_back({{"node", n.node}, {"kind", g.find(n.node) ? g.find(n.node)->kind : ""}, {"times", n.times}, {"last", std::round(static_cast<double>(n.last) * 1000.0) / 1000.0}});
    for (const graph::Node& n : g.nodes) {
        const graph::Kind* k = graph::findKind(n.kind);
        if (!k || k->sort == graph::Kind::Sort::Value || std::ranges::any_of(seen.nodes, [&](const auto& x) { return x.node == n.id; })) continue;
        j["notDone"].push_back({{"node", n.id}, {"kind", n.kind}});
    }
    for (const auto& v : seen.values) {
        const graph::Node* n = g.find(v.node);
        if (!n) continue;
        const auto outs = graph::outputs(g, *n);
        if (v.output >= 0 && v.output < static_cast<int>(outs.size())) j["values"].push_back({{"output", std::to_string(v.node) + "." + outs[static_cast<size_t>(v.output)].name}, {"kind", n->kind}, {"value", v.text}});
    }
    return j;
}

// Collisions can be so many that they would hide the rest, so they come last if there is not enough room.
json AgentTools::gameEvents(uint64_t since, size_t limit) const {
    using T = oryn::Event::Type;
    const Runtime&                  runtime = *host_.runtime();
    const auto&                     events  = runtime.events();
    const uint64_t                  first   = runtime.eventCount() - events.size();  // number of the oldest one that is still known
    std::vector<size_t>             chosen, collisions;
    for (size_t i = 0; i < events.size(); ++i) {
        if (first + i < since) continue;
        const bool collision = events[i].type == T::CollisionBegin || events[i].type == T::CollisionEnd;
        (collision ? collisions : chosen).push_back(i);
    }
    const uint64_t total = runtime.eventCount() - std::min(since, runtime.eventCount());
    auto           latest = [](std::vector<size_t>& list, size_t n) { if (list.size() > n) list.erase(list.begin(), list.end() - static_cast<std::ptrdiff_t>(n)); };
    latest(chosen, limit);
    latest(collisions, limit - chosen.size());
    chosen.insert(chosen.end(), collisions.begin(), collisions.end());
    std::sort(chosen.begin(), chosen.end());

    json list = json::array();
    for (const size_t i : chosen) {
        const oryn::Event& e = events[i];
        json               j = {{"time", e.time}, {"type", oryn::eventTypeName(e.type)}};
        auto               who = [](EntityId id, const std::string& name) { return id == 0 ? json("floor") : json{{"id", id}, {"name", name}}; };
        if (e.type == T::Animation) j["text"] = e.text;
        if (e.type == T::SoundStart || e.type == T::SoundEnd) j["file"] = e.text;
        if (e.type == T::Log || e.type == T::Error) j["text"] = e.text;
        if (e.type == T::Setting) j["setting"] = e.name, j["text"] = e.text;
        const bool network = e.type == T::Connected || e.type == T::Disconnected || e.type == T::PlayerJoin || e.type == T::PlayerLeave;
        if (e.player) j["player"] = {{"id", e.player}, {"name", e.name}};
        if (e.type == T::Disconnected && !e.text.empty()) j["text"] = e.text;
        const bool general = network || e.type == T::Log || e.type == T::Setting || (e.type == T::Error && !e.entity);  // not about an entity
        if (!general && (e.entity || (e.type != T::SoundStart && e.type != T::SoundEnd))) j["entity"] = who(e.entity, e.name);
        if (e.type == T::CollisionBegin || e.type == T::CollisionEnd || e.type == T::TriggerEnter || e.type == T::TriggerExit) j["other"] = who(e.other, e.otherName);
        if ((e.type == T::Arrive || e.type == T::Change) && !e.text.empty()) j["text"] = e.text;
        if (e.type == T::JointBreak) j["other"] = e.other ? who(e.other, e.otherName) : json("world");
        if (e.type == T::CollisionBegin) {
            j["point"] = SceneJson::toJson(e.point);
            j["speed"] = e.speed;
        }
        list.push_back(std::move(j));
    }
    json result = {{"last", runtime.eventCount()}, {"list", std::move(list)}};
    if (total > chosen.size()) result["omitted"] = total - chosen.size();
    return result;
}

json AgentTools::audio(size_t limit) const {
    const Scene&     scene = host_.scene();
    const GameAudio& audio = host_.runtime()->audio();
    json             list  = json::array();
    for (const GameAudio::Heard& h : audio.heard()) {
        if (list.size() >= limit) break;
        json               j = {{"file", h.file}};
        const entt::entity e = h.entity ? scene.findById(h.entity) : entt::entity{entt::null};
        if (h.entity) j["entity"] = e == entt::null ? json("destroyed") : json{{"id", h.entity}, {"name", scene.name(e)}};
        j["volume"] = h.volume;
        if (h.distance >= 0.0f) j["distance"] = h.distance;
        j["group"] = h.group;
        j["time"]  = h.time;
        j["length"] = h.length;
        if (h.loop) j["loop"] = true;
        list.push_back(std::move(j));
    }
    const bool              live  = host_.isPlaying() && !host_.isPaused();
    const AudioMixer::Level level = live ? audio.mixer().recent() : audio.mixer().measured();
    json                    ear   = {{"position", SceneJson::toJson(audio.listenerPosition())}};
    const entt::entity      e     = audio.listener() ? scene.findById(audio.listener()) : entt::entity{entt::null};
    ear["entity"]                 = e == entt::null ? json("camera") : json(scene.name(e));
    json result = {{"playing", std::move(list)}, {"count", audio.count()}, {"loudness", {{"peakDb", toDecibels(level.peak)}, {"averageDb", toDecibels(level.average)}, {"of", live ? "now" : "since the start or the last step_simulation"}, {"scale", "0 dB is the loudest possible, -100 dB silence"}}},
                   {"volumes", SceneJson::toJson(scene.environment.audio)}};
    if (audio.count()) result["listener"] = std::move(ear);
    result["output"] = host_.soundOutput();
    return result;
}

json AgentTools::getUi(std::string& summary) const {
    const Scene& scene = host_.scene();
    GameUi       own;
    if (!host_.runtime()) own.layout(scene, {1920.0f, 1080.0f});
    const GameUi& ui   = host_.runtime() ? host_.runtime()->layoutUi() : own;
    json          list = json::array();
    for (const GameUi::Item& i : ui.items()) {
        const UiElement& el = *scene.find<UiElement>(i.entity);
        json j = SceneJson::component(scene, i.entity, "ui", baseDir(host_.sceneFile()));
        json item = {{"id", i.id}, {"name", scene.name(i.entity)}, {"kind", j["kind"]}, {"position", {i.position.x, i.position.y}}, {"size", {i.size.x, i.size.y}}};
        if (scene.parent(i.entity) != entt::null) item["parent"] = scene.name(scene.parent(i.entity));
        if (!el.text.empty()) item["text"] = el.text;
        if (j.contains("value")) item["value"] = el.value;
        if (GameUi::reacts(el)) item["clickable"] = i.enabled && ui.reachable(scene, i);
        if (i.content > 0.0f) item["scrolls"] = {{"content", i.content}, {"seen", i.room}, {"from", i.scrolled}};
        if (i.scroller) {
            if (!GameUi::seen(i)) item["scrolledAway"] = true;  // which is no mistake
            list.push_back(std::move(item));
            continue;
        }
        const glm::vec2 end = i.position + i.size;
        if (i.position.x < -0.5f || i.position.y < -0.5f || end.x > ui.units().x + 0.5f || end.y > ui.units().y + 0.5f) item["problem"] = "reaches out of the screen";
        else if (const GameUi::Item* p = scene.parent(i.entity) == entt::null ? nullptr : ui.find(scene.id(scene.parent(i.entity)))) {
            if (i.position.x < p->position.x - 0.5f || i.position.y < p->position.y - 0.5f || end.x > p->position.x + p->size.x + 0.5f || end.y > p->position.y + p->size.y + 0.5f) item["problem"] = "reaches out of its parent";
        }
        list.push_back(std::move(item));
    }
    summary = "looked at the user interface";
    return {{"screen", {ui.units().x, ui.units().y}}, {"elements", std::move(list)}, {"pointerFree", ui.interactive()}};
}

json AgentTools::terrain(const json& args, std::string& summary) {
    Scene&       scene = host_.scene();
    entt::entity e     = entt::null;
    if (args.contains("entity")) e = findEntity(args["entity"]);
    else {
        const auto all = scene.registry().view<const Terrain>();
        if (all.size() != 1) throw std::runtime_error(all.empty() ? "there is no terrain; create_entities makes one: {\"name\": \"Terrain\", \"terrain\": {}}" : "there are several terrains; say which \"entity\"");
        e = *all.begin();
    }
    if (!scene.has<Terrain>(e)) throw std::runtime_error("\"" + scene.name(e) + "\" has no terrain");
    const json changes = args.value("changes", json::array());
    summary            = "read the terrain";
    if (!changes.empty()) {
        if (!host_.isPlaying()) requireEditable();
        Terrain    land = *scene.find<Terrain>(e);
        const auto dir  = baseDir(host_.sceneFile());
        for (size_t i = 0; i < changes.size(); ++i) {
            try {
                terrain::edit(land, scene.world(e), changes[i], dir);
            } catch (const std::exception& x) {
                throw std::runtime_error("changes[" + std::to_string(i) + "]: " + x.what() + " (nothing was changed)");
            }
        }
        if (Runtime* game = host_.runtime()) game->game().entity(scene.id(e)).set(land);
        else {
            const EntityId id = scene.id(e);
            transaction(host_, [&](Scene& s) { s.find<Terrain>(s.findById(id))->ground = land.ground; });
            e = scene.findById(id);
        }
        summary = "shaped " + scene.name(e);
    }

    const Terrain&       land = *scene.find<Terrain>(e);
    const TerrainData&   g    = *land.ground;
    const WorldTransform at   = scene.world(e);
    const auto           round2 = [](float v) { return std::round(double(v) * 100.0) / 100.0; };
    json                 result = {{"entity", {{"id", scene.id(e)}, {"name", scene.name(e)}}}, {"size", round2(g.size() * at.scale.x)}, {"lowest", round2(at.position.y + g.low() * at.scale.y)}, {"highest", round2(at.position.y + g.high() * at.scale.y)}};
    std::vector<double>  share(TerrainData::kLayers, 0.0);
    const int            step = std::max(g.side() / 256, 1);
    double               sum  = 0.0;
    for (int z = 0; z < g.side(); z += step) for (int x = 0; x < g.side(); x += step) {
        const auto w = g.weights(x, z);
        for (size_t k = 0; k < w.size(); ++k) share[std::min(k, land.layers.size() - 1)] += w[k];
        sum += 255.0;
    }
    for (size_t k = 0; k < land.layers.size(); ++k) result["covers"][land.layers[k].name] = std::round(share[k] / sum * 1000.0) / 10.0;  // percent
    if (args.contains("ask")) {
        json& places = result["places"] = json::array();
        for (const json& p : args["ask"]) {
            const glm::vec3 w(p.at(0).get<float>(), 0.0f, p.at(1).get<float>());
            const auto      h = land.heightAt(at, w);
            if (!h) { places.push_back({{"at", p}, {"beside", true}}); continue; }
            const glm::vec3 l = glm::conjugate(at.rotation) * (w - at.position) / at.scale;
            const glm::vec3 n = glm::normalize(at.rotation * (g.normalAt({l.x, l.z}) / at.scale));
            places.push_back({{"at", p}, {"height", round2(*h)}, {"slope", std::round(glm::degrees(std::acos(std::clamp(n.y, -1.0f, 1.0f))))}, {"layer", land.layers[static_cast<size_t>(land.layerAt(at, w))].name}});
        }
    }
    if (args.contains("overview")) {
        const int   n    = std::clamp(args["overview"].get<int>(), 2, 64);
        const float half = g.size() * 0.5f;
        json        rows = json::array();
        for (int z = 0; z < n; ++z) {
            json row = json::array();
            for (int x = 0; x < n; ++x) {
                const glm::vec2 p = -half + glm::vec2(x, z) / static_cast<float>(n - 1) * g.size();
                row.push_back(std::round(double(at.position.y + g.heightAt(p) * at.scale.y) * 10.0) / 10.0);
            }
            rows.push_back(std::move(row));
        }
        result["overview"] = {{"from", {round2(at.position.x - half * at.scale.x), round2(at.position.z - half * at.scale.z)}}, {"to", {round2(at.position.x + half * at.scale.x), round2(at.position.z + half * at.scale.z)}}, {"heights", std::move(rows)}, {"note", "one row for each z, from the first x to the last"}};
    }
    return result;
}

json AgentTools::findPath(const json& args, std::string& summary) const {
    const Scene& scene = host_.scene();
    Runtime*     game  = host_.runtime();
    if (!game) ground_.update(scene);
    const NavMesh& ground = game ? game->navigators().ground(scene) : ground_;
    const auto     place  = [&](const char* key) {
        glm::vec3 p(0.0f);
        if (args.at(key).is_array()) SceneJson::read(args, key, p);
        else p = scene.world(findEntity(args[key])).position;
        return p;
    };
    const glm::vec3     from = place("from"), to = place("to");
    const NavMesh::Path path = ground.path(from, to);
    summary                  = "looked for a path";
    if (path.points.empty()) return {{"reachable", false}, {"problem", "there is no walkable ground at the start"}};
    json  points = json::array();
    float length = 0.0f;
    for (size_t i = 0; i < path.points.size(); ++i) {
        points.push_back(SceneJson::toJson(path.points[i]));
        if (i) length += glm::distance(path.points[i - 1], path.points[i]);
    }
    json result = {{"reachable", path.complete}, {"length", length}, {"points", std::move(points)}};
    if (!path.complete) result["problem"] = "the path ends as near to the goal as one can get";
    if (ground.info().cut) result["note"] = "the scene is so large that only its middle has walkable ground";
    return result;
}

json AgentTools::raycast(const json& args, std::string& summary) const {
    if (args.contains("rays")) {
        for (const char* key : {"from", "to", "direction"}) if (args.contains(key)) throw std::runtime_error(std::string("with \"rays\", \"") + key + "\" belongs to each ray");
        json hits = json::array();
        for (const json& ray : batch(args, "rays")) {
            json one = args;
            one.erase("rays");
            one.update(ray);
            hits.push_back(raycast(one, summary));
        }
        summary = "cast " + plural(hits.size(), "ray");
        return {{"hits", std::move(hits)}};
    }
    if (!args.contains("from")) throw std::runtime_error("\"from\" is needed");
    glm::vec3 from(0.0f), direction(0.0f);
    SceneJson::read(args, "from", from);
    SceneJson::read(args, "direction", direction);
    float distance = 1000.0f;
    if (args.contains("to")) {
        if (args.contains("direction")) throw std::runtime_error("give either \"direction\" or \"to\"");
        glm::vec3 to(0.0f);
        SceneJson::read(args, "to", to);
        direction = to - from;
        distance  = glm::length(direction);
    }
    std::optional<Probe> probe;
    if (args.contains("radius") || args.contains("box")) {
        if (args.contains("radius") && args.contains("box")) throw std::runtime_error("give either \"radius\" or \"box\"");
        probe.emplace();
        SceneJson::read(args, "radius", probe->radius, 0.001f, 1000.0f);
        SceneJson::read(args, "box", probe->box);
        if (args.contains("box") && !(glm::min(glm::min(probe->box.x, probe->box.y), probe->box.z) > 0.0f)) throw std::runtime_error("\"box\" must be larger than 0 along each side");
        Transform turned;
        SceneJson::read(args, "rotation", turned.rotation);
        probe->rotation = turned.orientation();
    } else if (args.contains("rotation")) throw std::runtime_error("\"rotation\" is that of a \"box\"");
    if (probe && !args.contains("direction") && !args.contains("to")) {
        const Scene&       scene  = host_.scene();
        const entt::entity ignore = args.contains("ignore") ? findEntity(args["ignore"]) : entt::entity{entt::null};
        json               list   = json::array();
        for (const entt::entity e : (host_.runtime() ? host_.runtime()->physics() : bodies()).overlap(scene, *probe, from, ignore, args.value("layers", std::vector<std::string>{}))) list.push_back({{"id", scene.id(e)}, {"name", scene.name(e)}});
        summary = "looked at what is in a place";
        return {{"entities", std::move(list)}};
    }
    if (glm::length(direction) < 1e-6f) throw std::runtime_error("\"direction\" or \"to\" is needed, and must lead somewhere");
    SceneJson::read(args, "distance", distance, 0.001f, 100000.0f);
    const Scene&          scene  = host_.scene();
    const entt::entity    ignore = args.contains("ignore") ? findEntity(args["ignore"]) : entt::entity{entt::null};
    std::optional<RayHit> hit;
    const auto            layers = args.value("layers", std::vector<std::string>{});
    if (probe) {
        hit = (host_.runtime() ? host_.runtime()->physics() : bodies()).sweep(scene, *probe, from, direction, distance, ignore, layers);
    } else if (Runtime* runtime = host_.runtime()) {
        const auto h = runtime->game().raycast(from, direction, distance, ignore == entt::null ? oryn::Entity() : runtime->game().entity(scene.id(ignore)), layers);
        if (h) hit = RayHit{h->entity ? scene.findById(h->entity.id()) : entt::entity{entt::null}, h->point, h->normal, h->distance};
    } else {
        hit = bodies().raycast(scene, from, direction, distance, ignore, layers);
    }
    summary = "cast a ray";
    if (!hit) return {{"hit", false}};
    return {{"hit", true}, {"entity", hit->entity == entt::null ? json("floor") : json{{"id", scene.id(hit->entity)}, {"name", scene.name(hit->entity)}}},
            {"point", SceneJson::toJson(hit->point)}, {"normal", SceneJson::toJson(hit->normal)}, {"distance", hit->distance}};
}

json AgentTools::setInput(const json& args, std::string& summary) {
    requireEditable();
    InputMap map = args.value("reset", false) ? InputMap{} : host_.scene().environment.input;
    for (const json& name : args.value("remove", json::array())) {
        if (std::erase_if(map.actions, [&](const InputAction& a) { return name.is_string() && a.name == name.get<std::string>(); }) == 0) throw std::runtime_error("there is no action " + name.dump());
    }
    const json schema = inputAction();
    for (const json& item : args.value("actions", json::array())) {
        checkKeys(item, schema);
        InputAction read;
        const auto  name = item.find("name");
        if (name == item.end() || !name->is_string()) throw std::runtime_error("an action needs a name");
        const auto it = std::find_if(map.actions.begin(), map.actions.end(), [&](const InputAction& a) { return a.name == name->get<std::string>(); });
        if (it != map.actions.end()) read = *it;
        SceneJson::read(item, read);
        if (it != map.actions.end()) *it = std::move(read);
        else map.actions.push_back(std::move(read));
    }
    host_.commitEdit();
    host_.scene().environment.input = map;
    host_.commitEdit();
    summary = "changed the input mapping";
    return {{"actions", SceneJson::toJson(map)}};
}

json AgentTools::multiplayer(const json& args, std::string& summary) {
    Runtime*          game   = host_.runtime();
    const std::string action = args.value("action", "status"), name = args.value("name", "");
    std::string       problem;
    if (action != "status" && !game) throw std::runtime_error("the game is not running; use control_play first");
    if (action == "host") {
        if (!game->host(name, args.value("dedicated", false), 0, !args.value("everybody", false), problem)) throw std::runtime_error(problem);
        summary = "hosts the game";
    } else if (action == "join") {
        if (!args.contains("address")) throw std::runtime_error("\"address\" is needed to join");
        if (!game->join(args["address"].get<std::string>(), name, problem)) throw std::runtime_error(problem);
        summary = "joins a game";
    } else if (action == "leave") {
        game->leave();
        summary = "left the game with others";
    } else if (action == "add_player") {
        const TestPlayers::Player* p = host_.testPlayers()->add(name.empty() ? "Player " + std::to_string(host_.testPlayers()->all().size() + 2) : name, problem);
        if (!p) throw std::runtime_error(problem);
        summary = "lets " + p->name + " join";
    } else if (action == "remove_player") {
        if (!host_.testPlayers()->remove(name)) throw std::runtime_error("there is no test player \"" + name + "\"");
        summary = name + " leaves";
    } else if (action == "control" || action == "look") {
        TestPlayers::Player* p = host_.testPlayers()->find(name);
        if (!p) throw std::runtime_error("there is no test player \"" + name + "\"; add_player makes one");
        if (action == "look") {
            summary = "looked at the game of " + name;
            return lookAt(name);
        }
        if (args.contains("actions")) p->held = heldActions(args), p->move.reset();
        if (args.contains("move")) p->move = heldMove(args);
        if (args.contains("click")) {
            const oryn::Entity e = args["click"].is_string() ? p->game->game().find(args["click"].get<std::string>()) : p->game->game().entity(args["click"].get<EntityId>());
            if (!e.exists()) throw std::runtime_error("there is no such element in the game of " + name);
            if (!p->game->click(e.id(), problem)) throw std::runtime_error("it cannot be clicked: " + problem);
        }
        if (args.contains("type")) p->game->type(args["type"].get<std::string>());
        summary = "controls " + name;
    } else if (action == "connection") {
        const int   delay = std::clamp(args.value("delay", 0), 0, 1000);
        const float loss  = std::clamp(args.value("loss", 0.0f), 0.0f, 50.0f);
        host_.badConnection(delay, loss);
        summary = delay || loss > 0.0f ? "makes the connection worse" : "makes the connection normal";
    } else if (action == "status") summary = "looked who plays along";
    else throw std::runtime_error("\"action\" must be status, host, join, leave, add_player, remove_player, control, look or connection");
    if (!game) return {{"state", "off"}, {"players", json::array()}, {"note", "the game is not running"}};
    const network::Session& s      = game->session();
    json                    result = {{"state", network::stateName(s.state())}, {"server", game->game().server()}, {"dedicated", s.dedicated()}, {"me", s.me()}, {"players", json::array()}};
    if (s.server()) result["port"] = s.port();
    for (const network::Player& p : s.players()) {
        json j = {{"id", p.id}, {"name", p.name}};
        if (p.ping >= 0) j["ping"] = p.ping;
        result["players"].push_back(std::move(j));
    }
    for (const auto& p : host_.testPlayers()->all()) {
        json j = {{"name", p->name}, {"id", p->game->session().me()}, {"state", network::stateName(p->game->session().state())}, {"holds", json::object()}};
        for (const auto& [a, v] : p->held) j["holds"][a] = {v.x, v.y};
        if (p->move) j["move"] = {p->move->x, p->move->y};
        result["testPlayers"].push_back(std::move(j));
    }
    return result;
}

// The copy of the game that a test player has. Its entities have other ids than here.
json AgentTools::lookAt(const std::string& testPlayer) const {
    const TestPlayers::Player& p = *host_.testPlayers()->find(testPlayer);
    Runtime&     game  = *p.game;
    const Scene& scene = p.scene;
    json         shared = json::array(), ui = json::array(), said = json::array();
    int          more = 0;
    for (const entt::entity e : scene.entities()) {
        if (!scene.has<NetworkObject>(e) && !scene.has<PlayerController>(e)) continue;
        if (shared.size() == 100) {
            ++more;
            continue;
        }
        const oryn::Entity x = game.game().entity(scene.id(e));
        json j = {{"id", x.id()}, {"name", scene.name(e)}, {"position", SceneJson::toJson(scene.world(e).position)}, {"owner", x.owner()}};
        if (x.mine()) j["mine"] = true;
        if (scene.has<PlayerController>(e)) j["velocity"] = SceneJson::toJson(x.velocity()), j["grounded"] = x.grounded();
        if (scene.has<Animator>(e)) j["animation"] = x.animation();
        shared.push_back(std::move(j));
    }
    for (const GameUi::Item& i : game.layoutUi().items()) {
        const UiElement& el = *scene.find<UiElement>(i.entity);
        json             j  = {{"name", scene.name(i.entity)}, {"text", el.text}};
        if (GameUi::reacts(el)) j["clickable"] = i.enabled;
        if (ui.size() < 100 && (!el.text.empty() || GameUi::reacts(el))) ui.push_back(std::move(j));
    }
    for (const oryn::Event& e : game.events()) {
        if (e.type != oryn::Event::Type::Log && e.type != oryn::Event::Type::Error) continue;
        said.push_back({{"time", e.time}, {"type", oryn::eventTypeName(e.type)}, {"text", e.text}});
        if (said.size() > 30) said.erase(said.begin());
    }
    const entt::entity camera = scene.findById(game.cameras().active());
    json result = {{"name", p.name}, {"id", game.session().me()}, {"state", network::stateName(game.session().state())}, {"scene", game.game().scene()}, {"camera", camera == entt::null ? json() : json(scene.name(camera))},
                   {"shared", std::move(shared)}, {"ui", std::move(ui)}, {"log", std::move(said)}};
    if (more) result["andMore"] = more;
    if (game.sharedWorld()) result["corrections"] = game.sharedWorld()->corrections();  // how often their own character went elsewhere than on the server
    return result;
}

json AgentTools::savedGames(const json& args, std::string& summary) {
    const SavedGames  saves(host_.savesFolder());
    const std::string action = args.value("action", ""), name = args.value("name", "");
    std::string       problem;
    if (action != "list" && action != "save" && action != "load" && action != "delete") throw std::runtime_error("\"action\" must be list, save, load or delete");
    if (action != "list") if (const std::string wrong = SavedGames::nameProblem(name); !wrong.empty()) throw std::runtime_error(wrong);
    if (action == "save") {
        if (!host_.runtime()) throw std::runtime_error("the game is not running; use control_play or step_simulation first");
        if (!host_.runtime()->saveGame(name, problem)) throw std::runtime_error("the game could not be saved: " + problem);
        summary = "saved the game as " + name;
    } else if (action == "load") {
        if (!saves.exists(name)) throw std::runtime_error("there is no saved game \"" + name + "\"");
        const bool started = !host_.isPlaying();
        host_.play();
        host_.pause();
        if (!host_.runtime()->loadGame(name, problem)) {
            if (started) host_.stop();
            throw std::runtime_error(problem);
        }
        summary = "loaded the game " + name;
    } else if (action == "delete") {
        if (!saves.remove(name)) throw std::runtime_error("there is no saved game \"" + name + "\"");
        summary = "deleted the saved game " + name;
    } else summary = "listed the saved games";
    json list = json::array();
    for (const oryn::SavedGame& s : saves.list()) list.push_back({{"name", s.name}, {"scene", s.scene}, {"date", s.date}, {"time", s.time}});
    json result = {{"savedGames", std::move(list)}, {"play", !host_.isPlaying() ? "stopped" : host_.isPaused() ? "paused" : "playing"}};
    if (!problem.empty()) result["warning"] = problem;
    if (action == "load") result["note"] = "the entities have the ids that they had when the game was saved; see get_scene";
    return result;
}

json AgentTools::changeGame(const json& args, std::string& summary) {
    Runtime* runtime = host_.runtime();
    if (!runtime) throw std::runtime_error("the game is not running; use control_play or step_simulation first, or update_entities to change the scene itself");
    Scene&         scene    = host_.scene();
    const auto     dir      = baseDir(host_.sceneFile());
    const EntityId selected = scene.selectedId();
    const json     schemas[] = {gameItem(false), gameItem(true)};
    json           result   = json::object();
    size_t         count    = 0;

    auto each = [&](const char* key, auto&& f) {
        const json list = args.value(key, json::array());
        if (!list.is_array() || list.size() > kMaxBatch) throw std::runtime_error(std::string("\"") + key + "\" must be an array of at most " + std::to_string(kMaxBatch) + " items");
        for (size_t i = 0; i < list.size(); ++i, ++count) {
            try {
                f(list[i]);
            } catch (const std::exception& e) {
                scene.selected = selected ? scene.findById(selected) : entt::entity{entt::null};
                throw std::runtime_error(std::string(key) + "[" + std::to_string(i) + "]: " + e.what() + (count ? " (the " + plural(count, "item") + " before it took effect)" : ""));
            }
        }
    };
    // Reads and removes what only a running game has.
    struct Motion {
        std::optional<glm::vec3> velocity, angular, impulse;
        std::string              play;
        float                    fade = 0.2f;
        json                     parameters;
        std::optional<bool>      sound;
        std::optional<json>      goTo;
        int                      burst = 0;
    };
    auto takeMotion = [](json& item) {
        Motion m;
        auto   take = [&](const char* key, std::optional<glm::vec3>& out) {
            if (!item.contains(key)) return;
            SceneJson::read(item, key, out.emplace(0.0f));
            item.erase(key);
        };
        take("velocity", m.velocity);
        take("angularVelocity", m.angular);
        take("impulse", m.impulse);
        m.play       = item.value("play", "");
        m.fade       = std::clamp(item.value("fade", 0.2f), 0.0f, 60.0f);
        m.parameters = item.value("parameters", json::object());
        if (item.contains("playSound")) m.sound = item["playSound"].get<bool>();
        if (item.contains("goTo")) m.goTo = item["goTo"];
        m.burst = std::clamp(item.value("burst", 0), 0, 100000);
        for (const char* key : {"play", "fade", "parameters", "playSound", "goTo", "burst"}) item.erase(key);
        return m;
    };
    json unreachable = json::array();
    auto applyMotion = [&](entt::entity e, const Motion& m) {
        oryn::Entity entity = runtime->game().entity(scene.id(e));
        if (m.velocity) entity.setVelocity(*m.velocity);
        if (m.angular) entity.setAngularVelocity(*m.angular);
        if (m.impulse) entity.applyImpulse(*m.impulse);
        for (const auto& [name, value] : m.parameters.items()) {
            const float v = value.is_boolean() ? (value.get<bool>() ? 1.0f : 0.0f) : value.get<float>();
            if (!entity.setParameter(name, v)) throw std::runtime_error("there is no animation parameter \"" + name + "\"");
        }
        if (m.goTo) {
            if (!scene.has<Navigator>(e)) throw std::runtime_error("goTo needs an entity with a navigator");
            glm::vec3 to(0.0f);
            if (!m.goTo->is_null()) SceneJson::read({{"goTo", *m.goTo}}, "goTo", to);
            if (m.goTo->is_null()) entity.stop();
            else if (!entity.goTo(to)) unreachable.push_back(scene.name(e));
        }
        if (m.burst) {
            if (!scene.has<ParticleEmitter>(e)) throw std::runtime_error("burst needs an entity with particles");
            entity.burst(m.burst);
        }
        if (m.sound && !*m.sound) entity.stopSound();
        if (m.sound && *m.sound && !entity.playSound()) throw std::runtime_error("the entity has no sound that can be played");
        if (!m.play.empty() && !entity.play(m.play, m.fade)) throw std::runtime_error("there is no animation state or clip \"" + m.play + "\"; see get_model");
    };

    std::vector<entt::entity> created, changed;
    each("create", [&](json item) {
        checkKeys(item, schemas[0]);
        const Motion motion = takeMotion(item);
        const size_t before = scene.entities().size();
        entt::entity e;
        try {
            e = makeEntity(item, dir);
        } catch (...) {
            // It may be there already, but the game does not know it yet.
            if (scene.entities().size() > before && scene.selected != entt::null) scene.remove(scene.selected);
            throw;
        }
        runtime->added(e);
        applyMotion(e, motion);
        created.push_back(e);
    });
    each("change", [&](json item) {
        checkKeys(item, schemas[1]);
        if (!item.contains("entity")) throw std::runtime_error("\"entity\" is missing");
        const entt::entity e      = findEntity(item["entity"]);
        const Motion       motion = takeMotion(item);
        item.erase("entity");
        if (const auto parent = item.find("parent"); parent != item.end()) {
            const oryn::Entity to = parent->is_null() ? oryn::Entity() : runtime->game().entity(scene.id(findEntity(*parent)));
            if (!runtime->game().entity(scene.id(e)).setParent(to)) throw std::runtime_error("an entity cannot be placed beneath itself");
            item.erase("parent");
        }
        if (!item.empty()) {
            const EntityData before = scene.data(e);
            json             left   = resolveTarget(item);
            try {
                place(e, left, false);
                apply(scene, e, left, dir);
                if (left.contains("name")) checkName(scene, e);
            } catch (...) {
                scene.setData(e, before);
                throw;
            }
            runtime->changed(e);
        }
        applyMotion(e, motion);
        changed.push_back(e);
    });
    size_t destroyed = 0;
    each("destroy", [&](const json& ref) {
        const entt::entity e = findEntity(ref);
        destroyed += scene.subtree(e).size();
        runtime->destroy(e);
    });
    scene.selected = selected ? scene.findById(selected) : entt::entity{entt::null};
    const json volumes = args.value("volumes", json::object());  // has to outlive the loop
    for (const auto& [group, volume] : volumes.items()) {
        if (!runtime->game().setVolume(group, volume.get<float>())) throw std::runtime_error("there is no sound group \"" + group + "\"; see get_audio");
        result["volumes"] = SceneJson::toJson(scene.environment.audio);
        ++count;
    }

    for (const auto& [key, list] : {std::pair{"created", &created}, {"changed", &changed}}) {
        if (list->empty()) continue;
        result[key] = json::array();
        for (const entt::entity e : *list) {
            if (!scene.registry().valid(e)) continue;
            json            j = entityJson(scene, e, dir);
            const glm::vec3 v = runtime->game().entity(scene.id(e)).velocity();
            if (v != glm::vec3(0.0f)) j["velocity"] = SceneJson::toJson(v);
            result[key].push_back(std::move(j));
        }
    }
    if (!unreachable.empty()) result["unreachable"] = unreachable;  // they go as near as they can
    if (destroyed) result["destroyed"] = destroyed;
    each("click", [&](const json& ref) {
        std::string        problem;
        const entt::entity e = findEntity(ref);
        if (!runtime->click(scene.id(e), problem)) throw std::runtime_error("\"" + scene.name(e) + "\" cannot be clicked: " + problem);
        runtime->flush();
        result["clicked"].push_back(scene.name(e));
    });
    if (args.contains("type")) {
        if (!runtime->ui().typing()) throw std::runtime_error("nothing can be typed: click a field first");
        runtime->type(args["type"].get<std::string>());
        runtime->flush();
        result["typed"] = true;
        ++count;
    }
    if (count == 0) throw std::runtime_error("give \"click\", \"type\", \"create\", \"change\", \"destroy\" or \"volumes\"");
    summary = "changed the running game";
    return result;
}

std::filesystem::path AgentTools::scenePath(const std::string& path) const {
    const Project* project = host_.project();
    return std::filesystem::absolute(MeshLibrary::toPath(project && MeshLibrary::toPath(path).is_relative() ? project->path(path) : path)).lexically_normal();
}

json AgentTools::saveScene(const json& args, std::string& summary) {
    requireEditable();
    std::string path = host_.sceneFile();
    if (args.contains("path")) {
        std::filesystem::path file = scenePath(args["path"].get<std::string>());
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

json AgentTools::listAssets(const json& args, std::string& summary) const {
    const AssetDatabase& db     = host_.assets();
    const std::string    type   = args.value("type", "");
    const int            limit  = std::clamp(args.value("limit", 200), 1, 1000);
    const std::string    search = lowerCase(args.value("search", ""));
    if (!type.empty() && type != "model" && type != "texture" && type != "sound" && type != "script" && type != "prefab" && type != "material" && type != "font") throw std::runtime_error("\"type\" must be model, texture, sound, script, prefab, material or font");

    json list  = json::array();
    int  total = 0;
    for (const AssetInfo& a : db.assets()) {
        const std::string kind = a.type == AssetType::Model ? "model" : a.type == AssetType::Sound ? "sound" : a.type == AssetType::Script ? "script" : a.type == AssetType::Prefab ? "prefab" : a.type == AssetType::Material ? "material" : a.type == AssetType::Font ? "font" : "texture";
        if (!type.empty() && type != kind) continue;
        if (!search.empty() && lowerCase(a.name).find(search) == std::string::npos) continue;
        if (++total > limit) continue;
        json j = {{"name", a.name}, {"type", kind}, {"path", a.path}};
        if (a.state == AssetInfo::State::Failed) j["error"] = a.error;
        else if (a.state == AssetInfo::State::Pending) j["pending"] = true;
        else if (a.type == AssetType::Sound) {
            j["seconds"]   = a.preview.seconds;
            j["channels"]  = a.preview.channels;
            j["peakDb"]    = a.preview.peakDb;
            j["averageDb"] = a.preview.averageDb;
        } else if (a.type == AssetType::Script) {
            const scripting::ScriptInfo& info = scripting::describe(a.path);
            if (!info.error.empty()) j["error"] = info.error;
            else j["class"] = info.className;
            if (!info.description.empty()) j["description"] = info.description;
        } else if (a.type == AssetType::Material || a.type == AssetType::Font) {
        } else if (a.type == AssetType::Prefab) {
            j["entities"] = a.preview.entities;
            if (a.preview.visible()) j["size"] = SceneJson::toJson(a.preview.size), j["triangles"] = a.preview.triangles;
            if (!a.preview.notes.empty()) j["notes"] = a.preview.notes;
        } else if (a.type == AssetType::Texture) j["pixels"] = {a.preview.width, a.preview.height};
        else {
            j["size"]      = SceneJson::toJson(a.preview.size);
            j["triangles"] = a.preview.triangles;
            j["materials"] = a.preview.materials;
            j["textures"]  = a.preview.textures;
            if (!a.preview.clips.empty()) j["clips"] = a.preview.clips;
            if (a.preview.onlyClips()) j["onlyClips"] = true;
            if (!a.preview.notes.empty()) j["notes"] = a.preview.notes;
        }
        list.push_back(std::move(j));
    }
    summary     = "listed the assets";
    json result = {{"folder", db.folder()}, {"assets", list}};
    if (total > limit) result["omitted"] = total - limit;
    if (!db.scanned()) result["note"] = "the folder is still being read; try again in a moment";
    else if (db.pending() > 0) result["note"] = "details of pending assets are still being worked out; they can be used already";
    return result;
}

std::string AgentTools::scriptPath(const std::string& name) const {
    const std::filesystem::path path = files::toPath(name), folder = files::toPath(host_.assets().folder());
    const std::string           full = files::normalized(files::toUtf8(path.is_absolute() ? path : folder / path));
    if (!isScriptFile(full)) throw std::runtime_error("the file must end in .py or .graph");
    return full;
}

json AgentTools::readScript(const std::string& path) const {
    std::error_code ec;
    if (!std::filesystem::exists(files::toPath(path), ec)) throw std::runtime_error("there is no file " + path);
    const std::vector<uint8_t>   data = files::read(path);
    const scripting::ScriptInfo& info = scripting::describe(path);
    json j = {{"path", path}, {"class", info.className}, {"description", info.description}, {"callbacks", info.callbacks}, {"properties", json::array()}};
    for (const scripting::Property& p : info.properties) {
        json item = {{"name", p.name}, {"default", SceneJson::toJson(p.value)}};
        if (p.integer) item["wholeNumber"] = true;
        if (!p.options.empty()) item["options"] = p.options;
        if (std::holds_alternative<ScriptList>(p.value)) item["itemsLike"] = SceneJson::toJson(toValue(p.item));
        if (!p.hint.empty()) item["hint"] = p.hint;
        j["properties"].push_back(std::move(item));
    }
    if (!info.error.empty()) j["error"] = info.error;
    if (!scripting::trusted(path)) j["note"] = "it does not run until the user has allowed the scripts of its folder, which the editor asks when they press Play, or \"Allow scripts\" in the agent bar";
    j["source"] = std::string(data.begin(), data.end());
    if (files::extension(path) == ".graph") {
        try {
            const graph::Graph  g = graph::read(j["source"].get<std::string>());
            const graph::Python p = graph::translate(g, files::fileName(path));
            j["python"]           = p.text;
            for (const graph::Problem& x : p.problems) j["problems"].push_back(x.node ? json{{"node", x.node}, {"problem", x.text}} : json{{"problem", x.text}});
        } catch (const std::exception&) {  // described above
        }
    }
    return j;
}

namespace {

json graphNodes(const std::string& search) {
    const auto has = [&](const std::string& s) {
        const auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
        return std::search(s.begin(), s.end(), search.begin(), search.end(), same) != s.end();
    };
    json nodes = json::object();
    for (const graph::Kind& k : graph::kinds()) {
        if (!has(k.id) && !has(k.title) && !has(k.category) && !has(k.help)) continue;
        // Short, as there are many: "name: type = default", with (value only) for those that cannot be linked.
        json in = json::array(), out = json::array();
        for (const graph::Pin& p : k.in) {
            std::string s = p.name + ": " + graph::typeName(p.type);
            if (p.type == graph::Type::Entity) s += " = this object";
            else if (p.type != graph::Type::Flow && !p.value.is_null()) s += " = " + p.value.dump();
            if (p.fixed) s += " (value only)";
            for (size_t i = 0; i < p.choices.size(); ++i) s += (i ? ", " : "; one of ") + p.choices[i];
            in.push_back(s);
        }
        for (const graph::Pin& p : k.out) out.push_back(p.name + ": " + graph::typeName(p.type));
        json n = {{"title", k.title}, {"is", k.sort == graph::Kind::Sort::Event ? "event" : k.sort == graph::Kind::Sort::Action ? "action" : "value"}};
        if (!in.empty()) n["in"] = std::move(in);
        if (!out.empty()) n["out"] = std::move(out);
        if (!k.help.empty()) n["help"] = k.help;
        nodes[k.category][k.id] = std::move(n);
    }
    return {{"about", "JSON: {\"description\", \"everywhere\" (as in Script), \"variables\": [{\"name\", \"type\": number, bool, text, vector, entity or list, \"value\", \"hint\", \"shown\": false = not in the Inspector, \"shared\"}], "
                      "\"nodes\": [{\"id\": number above 0, \"kind\", \"values\": {input: value without a link}, \"note\", \"at\": [x, y]}], \"links\": [[\"1.then\", \"4.do\"], [\"2.value\", \"4.degrees\"]]}. "
                      "Events begin a chain of actions, linked from \"then\" (or yes, each, ...) to \"do\". An output of the flow leads to one action; several can lead to the same one. Values are linked from an output to an input of a type that fits; "
                      "entity fits vector (its position), any and bool fit text, number and vector, everything fits text and bool. Leave out \"at\" and the nodes are arranged. Positions have y down; a node is 200 wide. Files are relative to the graph."},
            {"example", jsontext::parse<json>(graph::starter())},
            {"nodes", std::move(nodes)}};
}

}  // namespace

json AgentTools::writeScript(const json& args, std::string& summary) {
    if (!writeScripts) {
        host_.notify("An agent wants to write a script. You can allow it in the agent bar: \"Can edit and write scripts\"", true);
        throw std::runtime_error("the user has not allowed agents to write scripts; ask them to choose \"Can edit and write scripts\" in the editor's agent bar");
    }
    const std::string path     = scriptPath(args.at("file").get<std::string>());
    const auto        relative = files::toPath(path).lexically_relative(files::toPath(host_.assets().folder()));
    if (relative.empty() || *relative.begin() == "..") throw std::runtime_error("scripts can only be written in the asset folder, " + host_.assets().folder());
    if (!scripting::trusted(path)) throw std::runtime_error("the user has not allowed the scripts of this folder to run; ask them to press \"Allow scripts\" in the agent bar");
    std::string source = args.at("source").get<std::string>();
    if (files::extension(path) == ".graph") {  // so that people can read it, too
        graph::Graph g = graph::read(source);
        graph::arrange(g);
        source = graph::write(g);
    }
    if (source.size() > 1000000) throw std::runtime_error("the text is too long");
    std::error_code ec;
    const bool      existed = std::filesystem::exists(files::toPath(path), ec);
    if (existed && !args.value("overwrite", false)) throw std::runtime_error("the file exists already; read it, then set overwrite to replace it");
    std::filesystem::create_directories(files::toPath(path).parent_path(), ec);
    std::ofstream out(files::toPath(path), std::ios::binary);
    out << source;
    if (!out.flush()) throw std::runtime_error("the file could not be written");
    out.close();
    summary = (existed ? "changed " : "wrote ") + files::fileName(path);

    scripting::forget(path);
    json result = readScript(path);
    result.erase("source");
    result.erase("python");
    if (Runtime* runtime = host_.runtime(); runtime && runtime->scripts()) {
        const uint64_t before = runtime->eventCount();
        runtime->scripts()->reload();
        runtime->flush();
        result["reloaded"] = true;
        result["events"]   = gameEvents(before, 20);
    }
    return result;
}

namespace {
json buildJson(const GameBuild& b) {
    if (b.number == 0) return json();
    if (b.running) return {{"state", "running"}, {"progress", b.progress}, {"doing", b.doing}};
    if (!b.error.empty()) return {{"state", "failed"}, {"error", b.error}};
    json j = {{"state", "finished"}, {"server", b.server}, {"folder", b.folder}, {"program", b.program}, {"megabytes", static_cast<double>(b.bytes) / 1048576.0}, {"scenes", b.scenes},
              {"assets", b.assets}, {"newlyPrepared", b.prepared}, {"seconds", b.seconds}};
    if (!b.notes.empty()) j["notes"] = b.notes;
    return j;
}
}  // namespace

json AgentTools::project() const {
    const Project* p = host_.project();
    if (!p) return {{"project", nullptr}, {"note", "no project is open; use open_project or create_project"}};
    json j = {{"file", p->filePath()}, {"folder", p->folder}, {"name", p->name}, {"startScene", p->startScene}, {"assets", p->assets},
              {"window", {{"width", p->window.width}, {"height", p->window.height}, {"fullscreen", p->window.fullscreen}}},
              {"scenes", p->scenes()}, {"include", p->include}, {"leaveOut", p->leaveOut}, {"ownInput", p->input.has_value()}, {"hdr", p->hdr},
              {"version", p->version}, {"author", p->author}, {"icon", p->icon}, {"loadingScreen", p->loadingScreen}, {"texts", p->texts},
              {"multiplayer", {{"kind", Project::multiplayerName(p->multiplayer.kind)}, {"maxPlayers", p->multiplayer.maxPlayers}, {"port", p->multiplayer.port}, {"version", p->multiplayer.version}}}};
    for (const GameSetting& s : p->allSettings()) j["settings"].push_back(SceneJson::toJson(s));
    const GameBuild made = host_.gameBuild();
    if (const json b = buildJson(made); !b.is_null() && made.project == p->folder) j["build"] = b;
    return j;
}

json AgentTools::setProject(const json& args, std::string& summary) {
    if (!host_.project()) throw std::runtime_error("no project is open");
    Project p    = *host_.project();
    p.name       = args.value("name", p.name);
    p.hdr        = args.value("hdr", p.hdr);
    p.startScene = args.value("startScene", p.startScene);
    p.version    = args.value("version", p.version);
    p.author     = args.value("author", p.author);
    for (const auto& [key, file] : {std::pair{"icon", &p.icon}, {"loadingScreen", &p.loadingScreen}, {"texts", &p.texts}}) {
        std::error_code none;
        *file = args.value(key, *file);
        if (args.contains(key) && !file->empty() && *file != "none" && !std::filesystem::exists(files::toPath(p.path(*file)), none)) throw std::runtime_error("there is no file " + *file);
    }
    if (args.contains("multiplayer")) {
        const json& m = args["multiplayer"];
        if (m.contains("kind")) {
            int k = 0;
            while (k < static_cast<int>(Project::Multiplayer::Kind::Count) && m["kind"] != Project::multiplayerName(static_cast<Project::Multiplayer::Kind>(k))) ++k;
            if (k == static_cast<int>(Project::Multiplayer::Kind::Count)) throw std::runtime_error("\"kind\" of multiplayer must be off, peerToPeer, dedicated or both");
            p.multiplayer.kind = static_cast<Project::Multiplayer::Kind>(k);
        }
        p.multiplayer.maxPlayers = m.value("maxPlayers", p.multiplayer.maxPlayers);
        p.multiplayer.port       = m.value("port", p.multiplayer.port);
        p.multiplayer.version    = m.value("version", p.multiplayer.version);
    }
    std::error_code ec;
    if (!p.startScene.empty() && !std::filesystem::exists(files::toPath(p.path(p.startScene)), ec)) throw std::runtime_error("there is no scene " + p.startScene);
    if (args.contains("window")) {
        const json& w       = args["window"];
        p.window.width      = w.value("width", p.window.width);
        p.window.height     = w.value("height", p.window.height);
        p.window.fullscreen = w.value("fullscreen", p.window.fullscreen);
    }
    for (const auto& [key, list] : {std::pair{"include", &p.include}, {"leaveOut", &p.leaveOut}}) {
        if (!args.contains(key)) continue;
        *list = args[key].get<std::vector<std::string>>();
        for (const std::string& f : *list) if (!std::filesystem::exists(files::toPath(p.path(f)), ec)) throw std::runtime_error("there is no file or folder " + f);
    }
    if (args.contains("settings")) for (json s : args["settings"]) {
        const std::string name = s.at("name").get<std::string>();
        const auto        old  = std::find_if(p.settings.begin(), p.settings.end(), [&](const GameSetting& x) { return x.name == name; });
        if ((name == GameSettings::kFullscreen || name == GameSettings::kResolution) && s.contains("start")) throw std::runtime_error("the start of " + name + " follows from \"window\"");
        if (old != p.settings.end()) {  // what isn't said stays as it is
            json whole = SceneJson::toJson(*old);
            for (const auto& [key, value] : s.items()) whole[key] = value;
            *old = SceneJson::readSetting(whole);
        } else p.settings.push_back(SceneJson::readSetting(s));
    }
    if (args.contains("removeSettings")) for (const json& s : args["removeSettings"]) {
        if (std::erase_if(p.settings, [&](const GameSetting& x) { return x.name == s.get<std::string>(); }) == 0) throw std::runtime_error("the project has no setting " + s.dump());
    }
    if (args.contains("input")) {
        const std::string input = args["input"].get<std::string>();
        if (input == "scene") p.input = host_.scene().environment.input.actions;
        else if (input == "default") p.input.reset();
        else throw std::runtime_error("\"input\" must be scene or default");
    }
    std::string message;
    if (!host_.changeProject(p, message)) throw std::runtime_error(message);
    summary = "changed the project";
    return project();
}

json AgentTools::playerSettings(const json& args, std::string& summary) {
    Runtime*        game = host_.runtime();
    GameSettings    kept = game ? GameSettings() : host_.playerSettings();
    const InputMap& map  = host_.scene().environment.input;
    std::string     problem;
    const auto      check = [&](bool ok) { if (!ok) throw std::runtime_error(problem); };
    if (args.value("reset", false)) game ? game->resetSettings() : kept.reset();
    if (args.contains("set")) for (const auto& [name, v] : args["set"].items()) {
        if (!v.is_boolean() && !v.is_number() && !v.is_string()) throw std::runtime_error("the setting \"" + name + "\" needs a number, a text, true or false");
        const ScriptValue value = v.is_boolean() ? ScriptValue(v.get<bool>()) : v.is_number() ? ScriptValue(v.get<double>()) : ScriptValue(v.get<std::string>());
        check(game ? game->setSetting(name, value, problem) : kept.set(name, value, problem));
    }
    if (args.contains("keys")) for (const auto& [binding, v] : args["keys"].items()) {
        InputSource key{};
        if (v == "" && binding.ends_with(GameSettings::kSecond)) {
            game ? game->clearKey(binding) : kept.clearKey(binding);
            continue;
        }
        if (!v.is_string() || !findInputSource(v.get<std::string>(), key)) throw std::runtime_error("there is no key " + v.dump());
        check(game ? game->setKey(binding, key, problem) : kept.setKey(binding, key, map, problem));
    }
    if (!game) check(kept.save(problem));
    const GameSettings& now = game ? game->settings() : kept;
    json                j   = {{"settings", json::object()}, {"cannotChange", json::array()}, {"keys", json::object()}};
    for (const GameSetting& s : now.all()) {
        if (!s.players) j["cannotChange"].push_back(s.name);
        if (s.kind != GameSetting::Kind::Keys) j["settings"][s.name] = SceneJson::toJson(*now.value(s.name));
    }
    for (const InputAction& a : map.actions) for (const InputBinding& b : a.bindings) {
        const std::string binding = a.name + "/" + inputSourceName(b.source);
        if (const auto key = now.key(binding, map); key && *key != b.source) j["keys"][binding] = inputSourceName(*key);
        if (const auto key = now.key(binding + GameSettings::kSecond, map)) j["keys"][binding + GameSettings::kSecond] = inputSourceName(*key);
    }
    const bool changes = args.contains("set") || args.contains("keys") || args.value("reset", false);
    summary            = changes ? "changed the player's settings" : "read the player's settings";
    return j;
}

json AgentTools::gameTexts(const json& args, std::string& summary) {
    const Project* project = host_.project();
    if (!project) throw std::runtime_error("no project is open");
    std::string problem;
    const auto  file = project->textTable(&problem);
    if (!project->texts.empty() && !file) throw std::runtime_error(project->texts + " cannot be used: " + problem);
    TextTable  t     = file ? *file : TextTable{};
    const auto index = [&](const std::string& language) {
        const auto it = std::ranges::find(t.languages, language);
        if (it == t.languages.end()) throw std::runtime_error("the table has no language " + language + "; add it with languages");
        return static_cast<size_t>(it - t.languages.begin());
    };
    const bool changes = args.contains("languages") || args.contains("set") || args.contains("remove") || args.contains("removeLanguages") || args.value("find", false);
    if (args.contains("languages")) for (const json& l : args["languages"]) {
        const std::string name = l.get<std::string>();
        if (std::ranges::find(t.languages, name) == t.languages.end()) t.languages.empty() ? t.languages.push_back(name) : t.addLanguage(name);
    }
    if (changes && t.languages.empty()) t.languages.push_back("English");
    if (args.contains("removeLanguages")) for (const json& l : args["removeLanguages"]) {
        const size_t c = index(l.get<std::string>());
        if (c == 0) throw std::runtime_error("the first language is that of the game itself");
        t.languages.erase(t.languages.begin() + static_cast<ptrdiff_t>(c));
        for (TextTable::Row& r : t.rows) r.texts.erase(r.texts.begin() + static_cast<ptrdiff_t>(c));
    }
    if (args.contains("remove")) for (const json& r : args["remove"]) {
        if (std::erase_if(t.rows, [&](const TextTable::Row& x) { return x.texts[0] == r.get<std::string>(); }) == 0) throw std::runtime_error("the table has no text " + r.dump());
    }
    json found = json::array();
    if (args.value("find", false)) for (const gametexts::Found& f : gametexts::missing(*project, t)) {
        t.add(f.text);
        if (found.size() < 200) found.push_back({{"text", f.text}, {"in", f.where}});
    }
    if (args.contains("set")) for (const json& r : args["set"]) {
        if (!r.is_object() || !r.contains("text") || !r["text"].is_string() || r["text"] == "") throw std::runtime_error("each row to set needs its text");
        TextTable::Row& row = t.add(r["text"].get<std::string>());
        for (const auto& [language, v] : r.items()) if (language != "text") row.texts[index(language)] = v.get<std::string>();
    }
    if (changes) {
        const Project p = gametexts::write(*project, t);
        std::string   message;
        if (!(p == *project) && !host_.changeProject(p, message)) throw std::runtime_error(message);
        project = host_.project();
    }
    json j = {{"file", project->texts}, {"languages", t.languages}, {"rows", t.rows.size()}, {"missing", json::object()}, {"texts", json::array()}};
    if (project->texts.empty()) j["note"] = "The project has no table yet. find with languages, such as [\"English\", \"Deutsch\"], makes one";
    for (size_t c = 1; c < t.languages.size(); ++c) j["missing"][t.languages[c]] = std::ranges::count_if(t.rows, [&](const TextTable::Row& r) { return r.texts[c].empty(); });
    if (args.value("find", false)) j["found"] = std::move(found);
    const std::string missing = args.value("missing", ""), search = args.value("search", "");
    const size_t      only = missing.empty() || missing == "*" ? 0 : index(missing), offset = args.value("offset", size_t(0));
    size_t            n = 0;
    if (!changes || !missing.empty() || !search.empty()) for (const TextTable::Row& r : t.rows) {
        if (!missing.empty() && (only ? !r.texts[only].empty() : std::ranges::none_of(r.texts, &std::string::empty))) continue;
        if (!search.empty() && std::ranges::none_of(r.texts, [&](const std::string& x) { return x.find(search) != std::string::npos; })) continue;
        if (n++ < offset || j["texts"].size() >= 200) continue;
        json row = {{"text", r.texts[0]}};
        for (size_t c = 1; c < t.languages.size(); ++c) row[t.languages[c]] = r.texts[c];
        j["texts"].push_back(std::move(row));
    }
    if (n > offset + j["texts"].size()) j["more"] = n - offset - j["texts"].size();
    summary = changes ? "changed the texts of the game" : "read the texts of the game";
    return j;
}

void AgentTools::buildGame(const json& args, const Respond& respond, const Progress& progress) {
    if (!host_.project()) throw std::runtime_error("no project is open; use open_project or create_project");
    std::string output;
    if (args.contains("folder")) {
        output = host_.project()->path(args["folder"].get<std::string>());
        if (host_.project()->relative(output).empty()) throw std::runtime_error("the folder must be inside of the project folder");
    }
    std::string message;
    if (!host_.buildGame(output, args.value("server", false), message)) throw std::runtime_error(message);
    waiting_.push_back({false, host_.gameBuild().number, std::chrono::steady_clock::now() + std::chrono::seconds(std::clamp(args.value("wait", 40), 1, 600)), respond, progress});
    update();
}

void AgentTools::gameTests(const json& args, const Respond& respond, const Progress& progress) {
    if (!host_.project()) throw std::runtime_error("no project is open; use open_project or create_project");
    const Project&    project = *host_.project();
    const std::string action  = args.at("action").get<std::string>();
    if (action == "list") {
        json list = json::array();
        for (const std::string& file : gametest::find(project)) {
            std::ifstream     in(files::toPath(project.path(file)), std::ios::binary);
            const std::string text(std::istreambuf_iterator<char>(in), {});
            const json        test    = SceneJson::harmless(text) ? jsontext::parse<json>(text) : json();
            const std::string problem = gametest::problem(test);
            json              j       = {{"file", file}, {"about", problem.empty() ? test.value("about", "") : ""}};
            if (!problem.empty()) j["problem"] = problem;
            list.push_back(std::move(j));
        }
        return respond(textResult({{"tests", std::move(list)}}), "looked at the tests");
    }
    if (action == "run") {
        std::vector<std::string> wanted;
        if (args.contains("files")) for (const json& f : args["files"]) wanted.push_back(f.get<std::string>());
        std::string message;
        if (!host_.runTests(wanted, message)) throw std::runtime_error(message);
        waiting_.push_back({true, host_.testRun().number, std::chrono::steady_clock::now() + std::chrono::seconds(std::clamp(args.value("wait", 40), 1, 600)), respond, progress});
        return update();
    }
    if (action != "read" && action != "write") throw std::runtime_error("\"action\" must be list, read, write or run");
    if (!args.contains("file")) throw std::runtime_error("\"file\" is missing");
    const std::string path = project.path(args["file"].get<std::string>());
    if (files::extension(path) != gametest::kExtension || !project.relative(path).starts_with(std::string(gametest::kFolder) + "/")) throw std::runtime_error("tests are .test files in the folder tests/ of the project");
    if (action == "read") {
        std::ifstream in(files::toPath(path), std::ios::binary);
        if (!in) throw std::runtime_error("there is no file " + project.relative(path));
        const std::string text(std::istreambuf_iterator<char>(in), {});
        return respond(textResult(SceneJson::harmless(text) ? jsontext::parse<json>(text) : json(text)), "read " + files::fileName(path));
    }
    if (!args.contains("test")) throw std::runtime_error("\"test\" is missing");
    if (const std::string problem = gametest::problem(args["test"]); !problem.empty()) throw std::runtime_error(problem);
    std::error_code ec;
    std::filesystem::create_directories(files::toPath(path).parent_path(), ec);
    std::ofstream out(files::toPath(path), std::ios::binary);
    out << args["test"].dump(2) << '\n';
    if (!out.flush()) throw std::runtime_error("the file could not be written");
    json result = {{"file", project.relative(path)}};
    if (!std::filesystem::exists(files::toPath(project.path(args["test"]["scene"].get<std::string>())), ec)) result["warning"] = "there is no such scene yet";
    respond(textResult(result), "wrote the test " + files::fileName(path));
}

void AgentTools::update() {
    if (bodies_.world && (host_.isPlaying() || std::chrono::steady_clock::now() - bodies_.used > std::chrono::seconds(10))) bodies_ = {};
    for (size_t i = 0; i < pictures_.size();) {
        if (pictures_[i].made.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++i;
            continue;
        }
        Picture p = std::move(pictures_[i]);
        pictures_.erase(pictures_.begin() + static_cast<std::ptrdiff_t>(i));
        p.respond(p.made.get(), "took a screenshot");
    }
    if (waiting_.empty()) return;
    const GameBuild      b    = host_.gameBuild();
    const TestRun        t    = host_.testRun();
    const auto           time = std::chrono::steady_clock::now();
    std::vector<Waiting> now;
    std::erase_if(waiting_, [&](Waiting& w) {
        if ((w.tests ? t.running && t.number == w.number : b.running && b.number == w.number) && time < w.until) {
            if (w.progress && time - w.told > std::chrono::milliseconds(500)) {
                w.told = time;
                if (w.tests) w.progress(static_cast<float>(t.results.size()) / static_cast<float>(std::max(t.total, 1)), std::to_string(t.results.size()) + " of " + std::to_string(t.total) + " tests are done");
                else w.progress(b.progress, b.doing);
            }
            return false;
        }
        now.push_back(std::move(w));
        return true;
    });
    for (const Waiting& w : now) {
        if (w.tests) {
            json      list   = json::array();
            const int failed = static_cast<int>(std::ranges::count_if(t.results, [](const gametest::Result& r) { return !r.problem.empty(); }));
            for (const gametest::Result& r : t.results) {
                json j = gametest::toJson(r);
                if (r.problem.empty()) j.erase("problem"), j.erase("step");
                if (r.log.empty()) j.erase("log");
                if (r.pictures.empty()) j.erase("pictures");
                list.push_back(std::move(j));
            }
            json result = {{"state", t.running ? "running" : "finished"}, {"passed", static_cast<int>(t.results.size()) - failed}, {"failed", failed}, {"total", t.total}, {"tests", std::move(list)}};
            if (!t.error.empty()) result["error"] = t.error;
            if (host_.hasUnsavedChanges()) result["unsaved"] = "the open scene has changes that are not saved, and so were not tested";
            const std::string of = std::to_string(t.total) + (t.total == 1 ? " test" : " tests");
            w.respond(textResult(result), t.running ? "is testing the game" : !t.error.empty() ? "failed: " + t.error : failed ? "ran " + of + ", " + std::to_string(failed) + " failed" : "ran " + of + ", all passed");
            continue;
        }
        json result = buildJson(b);
        if (host_.hasUnsavedChanges()) result["unsaved"] = "the open scene has changes that are not saved, and so not in the game";
        w.respond(textResult(result, !b.running && !b.error.empty()), b.running ? "is making a game" : b.error.empty() ? "made a finished game" : "failed: " + b.error);
    }
}

void AgentTools::previewAsset(const json& args, const Respond& respond) {
    const std::string name = args.at("asset").get<std::string>();
    const AssetInfo*  a    = host_.assets().find(name);
    if (!a) throw std::runtime_error("there is no asset \"" + name + "\"");
    if (a->state == AssetInfo::State::Failed) throw std::runtime_error("the asset cannot be used: " + a->error);
    if (a->state == AssetInfo::State::Pending) throw std::runtime_error("the preview is not ready yet; try again in a moment");
    if (a->type == AssetType::Script) throw std::runtime_error("scripts have no picture; use read_script");
    if (a->type == AssetType::Prefab && !a->preview.visible()) throw std::runtime_error("nothing of this prefab can be seen in a picture; place a copy and look at it with get_scene");
    if (a->preview.onlyClips()) throw std::runtime_error("the file has no mesh to look at, only animations for `clipFiles`");
    const std::vector<uint8_t> png = encodePng(host_.assets().thumbnail(*a));
    respond({{"content", json::array({{{"type", "image"}, {"data", base64(png)}, {"mimeType", "image/png"}}})}}, "looked at " + a->name);
}

PictureRequest AgentTools::pictureRequest(const json& args) const {
    PictureRequest p;
    p.fullWindow      = args.value("full_window", false);
    p.collisionShapes = args.value("collision_shapes", false);
    for (const std::string& what : args.value("explain", std::vector<std::string>{})) {
        if (what == "names") p.names = true;
        else if (what == "boxes") p.boxes = true;
        else if (what == "collision") p.collisionShapes = true;
        else if (what == "walkable") p.walkable = true;
        else if (what == "lights") p.lights = true;
        else throw std::runtime_error("\"explain\" can have names, boxes, collision, walkable and lights");
    }
    bool own = false;
    for (const char* key : {"focus", "target", "position", "yaw", "pitch", "distance"}) own |= args.contains(key);
    if (args.contains("camera")) {
        if (own) throw std::runtime_error("give either a camera or a view of your own");
        p.through = findEntity(args["camera"]);
        if (!host_.scene().has<GameCamera>(p.through)) throw std::runtime_error("\"" + host_.scene().name(p.through) + "\" has no camera component");
    } else if (own) {
        // The direction in which the user looks, but not what a camera of the scene has changed about it.
        Camera cam;
        cam.target = host_.camera().target, cam.yaw = host_.camera().yaw, cam.pitch = host_.camera().pitch, cam.distance = host_.camera().distance;
        p.from     = viewFrom(args, cam);
        p.from->farPlane = std::max(p.from->farPlane, p.from->distance * 2.0f);
    }
    p.player = args.value("player", "");
    if (!p.player.empty() && (p.through != entt::null || args.contains("focus"))) throw std::runtime_error("\"player\" can only have \"explain\", or target and position beside it: ids and names of this game are not those of the player");
    if (p.fullWindow && p.apart()) throw std::runtime_error("\"full_window\" only shows what the user sees");
    return p;
}

void AgentTools::screenshot(const json& args, const Respond& respond) {
    const int      maxWidth = std::clamp(args.value("max_width", 1024), 64, 1920);
    PictureRequest picture;
    try {
        picture = pictureRequest(args);
    } catch (const std::exception& e) {
        return respond(textResult(std::string("Error: ") + e.what(), true), std::string("failed: ") + e.what());
    }
    host_.capture(picture, [this, respond, maxWidth](const CapturedImage& image, const std::string& error) {
        if (!error.empty()) return respond(textResult("Error: " + error, true), "failed: " + error);
        // Making the file takes longer than a frame, so the editor doesn't wait for it.
        pictures_.push_back({std::async(std::launch::async, [image, maxWidth, wake = wake] {
            const CapturedImage  small = shrink(image, maxWidth);
            std::vector<uint8_t> jpeg;
            stbi_write_jpg_to_func(
                [](void* out, void* data, int size) {
                    const auto* p = static_cast<const uint8_t*>(data);
                    static_cast<std::vector<uint8_t>*>(out)->insert(static_cast<std::vector<uint8_t>*>(out)->end(), p, p + size);
                },
                &jpeg, small.width, small.height, 3, small.rgb.data(), 88);
            json result = {{"content", json::array({{{"type", "image"}, {"data", base64(jpeg)}, {"mimeType", "image/jpeg"}}})}};
            if (wake) wake();
            return result;
        }), respond});
    });
}
