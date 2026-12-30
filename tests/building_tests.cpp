// Building blocks and prefabs.

#include "check.h"
#include "check/SceneCheck.h"
#include "assets/Files.h"
#include "assets/Preview.h"
#include "navigation/NavMesh.h"
#include "physics/PhysicsWorld.h"
#include "physics/Placement.h"
#include "render/Blocks.h"
#include "render/MeshLibrary.h"
#include "scene/Camera.h"
#include "scene/Decals.h"
#include "scene/History.h"
#include "scene/Materials.h"
#include "scene/Prefabs.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"

#include <glm/gtc/constants.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>

namespace {

using Kind = BuildingBlock::Kind;

// Volume by the divergence theorem, which is only right if the mesh is closed and all triangles face outwards.
float volume(const MeshData& m) {
    float v = 0.0f;
    for (size_t i = 0; i < m.indices.size(); i += 3) {
        const glm::vec3 a = m.vertices[m.indices[i]].position, b = m.vertices[m.indices[i + 1]].position, c = m.vertices[m.indices[i + 2]].position;
        v += glm::dot(a, glm::cross(b, c)) / 6.0f;
    }
    return v;
}

// The areas of all faces add up to nothing, and normals are on the side of their triangles.
bool sound(const MeshData& m) {
    glm::vec3 sum(0.0f);
    float     total = 0.0f;
    for (size_t i = 0; i < m.indices.size(); i += 3) {
        const Vertex &a = m.vertices[m.indices[i]], &b = m.vertices[m.indices[i + 1]], &c = m.vertices[m.indices[i + 2]];
        const glm::vec3 n = glm::cross(b.position - a.position, c.position - a.position);
        sum += n;
        total += glm::length(n);
        for (const Vertex* v : {&a, &b, &c}) if (glm::length(n) > 1e-7f && glm::dot(v->normal, n) < 0.8f * glm::length(n)) return false;
        for (const Vertex* v : {&a, &b, &c}) if (std::abs(glm::length(v->normal) - 1.0f) > 1e-3f) return false;
    }
    return total > 0.0f && glm::length(sum) < 1e-3f * total;
}

bool near(float a, float b, float by = 1e-3f) { return std::abs(a - b) <= by * std::max(1.0f, std::abs(b)); }

}  // namespace

void testBuildingBlocks() {
    BuildingBlock b = BuildingBlock::standard(Kind::Stairs);
    b.size          = {2, 3, 6};
    b.steps         = 3;
    MeshData m      = buildMesh(b);
    CHECK(sound(m) && near(volume(m), 2.0f * (2 * 1 + 2 * 2 + 2 * 3)));
    b      = BuildingBlock::standard(Kind::Ramp);
    b.size = {2, 3, 6};
    m      = buildMesh(b);
    CHECK(sound(m) && near(volume(m), 18.0f));
    for (const Vertex& v : m.vertices) if (v.position.y > 1.0f) CHECK(v.position.z == -3.0f);  // up towards -Z

    b           = BuildingBlock::standard(Kind::Arch);
    b.size      = {4, 5, 1};
    b.thickness = 0.5f;
    m           = buildMesh(b);
    CHECK(sound(m) && near(volume(m), 20.0f - (3.0f * 3.0f + glm::pi<float>() * 1.5f * 1.5f / 2.0f), 0.01f));
    b.size.y = 1.2f;  // too low for half a circle
    CHECK(b.problem().empty() && sound(buildMesh(b)));
    b.thickness = 2.0f;
    CHECK(!b.problem().empty());

    b      = BuildingBlock::standard(Kind::Wall);
    b.size = {6, 3, 0.5f};
    CHECK(sound(buildMesh(b)) && near(volume(buildMesh(b)), 0.5f * (18.0f - 2.1f - 1.4f * 1.2f)));
    b.openings = {{0, 0, 2, 2}, {0.5f, 1, 2, 1.5f}, {-3, 1, 1, 1}, {90, 0, 1, 1}};  // over each other, over the edge, and beside the wall
    CHECK(b.problem().empty() && sound(buildMesh(b)) && near(volume(buildMesh(b)), 0.5f * (18.0f - (4.0f + 3.0f - 1.5f) - 0.5f)));
    b.openings = {{0, 0, 6, 3}};
    CHECK(!b.problem().empty());
    b.openings.clear();
    CHECK(b.problem().empty() && buildMesh(b).indices.size() == 36);

    b        = BuildingBlock::standard(Kind::Outline);
    b.size.y = 2.0f;
    m        = buildMesh(b);
    CHECK(sound(m) && near(volume(m), 24.0f));
    std::ranges::reverse(b.outline);  // drawn the other way round
    CHECK(sound(buildMesh(b)) && near(volume(buildMesh(b)), 24.0f));
    b.outline = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {3, 1}, {2, 1}, {2, 3}, {1, 3}, {1, 1}, {0, 1}};  // corners in a straight line
    CHECK(sound(buildMesh(b)) && near(volume(buildMesh(b)), 10.0f));
    b.outline.clear();
    for (int i = 0; i < 100; ++i) b.outline.push_back(glm::vec2(std::cos(float(i) * 0.0628318f), std::sin(float(i) * 0.0628318f)) * (i % 2 ? 2.0f : 5.0f));  // a star
    CHECK(b.problem().empty() && sound(buildMesh(b)) && near(volume(buildMesh(b)), 2.0f * 100.0f * 0.5f * 10.0f * std::sin(0.0628318f), 0.01f));
    for (const std::vector<glm::vec2>& bad : {std::vector<glm::vec2>{{0, 0}, {1, 0}}, {{0, 0}, {2, 2}, {2, 0}, {0, 2}}, {{0, 0}, {1, 0}, {2, 0}}, {{0, 0}, {0, 0}, {2, 0}, {2, 2}}, {{0, 0}, {NAN, 1}, {2, 0}}}) {
        b.outline = bad;
        CHECK(!b.problem().empty());
    }

    // The same numbers are the same mesh; files keep them; a few of them can be changed.
    Scene              scene;
    const entt::entity e = scene.addBlock(BuildingBlock::standard(Kind::Stairs), {0, 0, 0}), f = scene.addBlock(BuildingBlock::standard(Kind::Stairs), {9, 0, 0});
    const int          id = scene.find<MeshRenderer>(e)->modelId;
    CHECK(id >= 0 && scene.find<MeshRenderer>(f)->modelId == id && scene.transform(e).position.y == 1.0f);
    for (const Kind kind : {Kind::Ramp, Kind::Arch, Kind::Wall, Kind::Outline}) scene.addBlock(BuildingBlock::standard(kind), {float(kind) * 20.0f, 0, 0});
    const SceneState state = scene.state();
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "building";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string message;
    Camera      camera;
    SceneState  loaded;
    CHECK(saveScene((dir / "a.scene").string(), state, camera, message) && loadScene((dir / "a.scene").string(), loaded, camera, message) && message.empty() && loaded.entities == state.entities);
    EntityData d = scene.data(e);
    SceneJson::read({{"mesh", {{"block", {{"steps", 5}}}}}}, d, dir, message);
    CHECK(d.get<MeshRenderer>()->block->steps == 5 && d.get<MeshRenderer>()->block->size == glm::vec3(2, 2, 3.5f) && d.get<MeshRenderer>()->modelId != id);
    SceneJson::read({{"mesh", {{"shape", "Cube"}}}}, d, dir, message);
    CHECK(!d.get<MeshRenderer>()->block && d.get<MeshRenderer>()->modelId == -1);
    for (const SceneJson::json& bad : {SceneJson::json{{"kind", "tower"}}, SceneJson::json{{"kind", "stairs"}, {"steps", 0}}, SceneJson::json{{"kind", "outline"}, {"outline", {{0, 0}, {1}}}}, SceneJson::json{{"kind", "ramp"}, {"size", {0, 1, 1}}}}) {
        bool thrown = false;
        try { SceneJson::read({{"mesh", {{"block", bad}}}}, d, dir, message); } catch (const std::exception&) { thrown = true; }
        CHECK(thrown);
    }

    // Bodies and boxes are like the mesh: one can go through the opening, and stairs can be walked.
    scene.clear();
    scene.addBlock(BuildingBlock::standard(Kind::Wall), {0, 0, 0});
    BuildingBlock floor = BuildingBlock::standard(Kind::Outline);
    floor.outline       = {{0, 0}, {4, 0}, {4, 2}};
    const entt::entity corner = scene.addBlock(floor, {20, 0, 0});
    const auto         box    = placement::box(scene, corner, false);
    const glm::vec4 around = placement::sphere(scene, scene.entities()[0]);  // a wall of 6 x 3 m
    CHECK(glm::vec3(around) == glm::vec3(0, 1.5f, 0) && around.w > 3.3f && around.w < 3.4f);
    CHECK(box && box->low == glm::vec3(20, 0, 0) && box->high == glm::vec3(24, 1, 2));
    const PhysicsWorld physics(scene);
    CHECK(!physics.raycast(scene, {-1.5f, 1, 5}, {0, 0, -1}, 20.0f, entt::null) && physics.raycast(scene, {0, 1, 5}, {0, 0, -1}, 20.0f, entt::null) && !physics.raycast(scene, {1.3f, 1.5f, 5}, {0, 0, -1}, 20.0f, entt::null));
    CHECK(physics.raycast(scene, {23.5f, 5, 1}, {0, -1, 0}, 4.5f, entt::null) && !physics.raycast(scene, {20.5f, 5, 1.5f}, {0, -1, 0}, 4.5f, entt::null));

    scene.clear();
    scene.addBlock(BuildingBlock::standard(Kind::Stairs), {0, 0, 0});
    const entt::entity up = scene.add(PrimitiveType::Cube, {0, 1, -4.25f});
    scene.transform(up).scale            = {4, 2, 5};
    scene.find<RigidBody>(up)->type      = RigidBody::Type::Static;
    scene.transform(up).position.z       = -1.75f - 2.5f;
    NavMesh ground;
    ground.update(scene);
    const auto way = ground.path({0, 0, 4}, {0, 2, -5});
    CHECK(way.complete && glm::distance(way.points.back(), {0, 2, -5}) < 0.6f);
    // Steps up to the height that is set can be climbed, and higher ones cannot.
    for (const int steps : {4, 5, 6, 8, 12}) {
        BuildingBlock s = BuildingBlock::standard(Kind::Stairs);
        s.steps         = steps;
        scene.find<MeshRenderer>(scene.entities()[0])->setBlock(s);
        ground.update(scene);
        CHECK(ground.path({0, 0, 4}, {0, 2, -5}).complete == (2.0f / float(steps) <= scene.environment.navigation.climb));
    }
}

namespace {

struct PrefabTest {
    std::filesystem::path dir;
    Scene                 scene;
    std::string           problem;

    explicit PrefabTest(const char* name) : dir(std::filesystem::temp_directory_path() / "vulkan_engine_tests" / name) {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
    }
    std::string  file(const char* name) const { return files::normalized((dir / name).string()); }
    entt::entity named(const std::string& n, entt::entity within = entt::null) const {
        for (const entt::entity e : scene.entities()) if (scene.name(e) == n && (within == entt::null || scene.isWithin(e, within))) return e;
        return entt::null;
    }
    entt::entity child(const char* name, entt::entity parent, PrimitiveType type = PrimitiveType::Cube) {
        const entt::entity e = scene.add(type, {0, 1, 0});
        scene.name(e)        = name;
        scene.setParent(e, parent, entt::null, false);
        return e;
    }
    Surface& look(entt::entity e) { return *scene.find<Surface>(e); }
    // The hierarchy is in order: each entity right behind its parent's branch.
    bool ordered() const {
        std::vector<entt::entity> above;
        for (const entt::entity e : scene.entities()) {
            while (!above.empty() && above.back() != scene.parent(e)) above.pop_back();
            if (above.empty() && scene.parent(e) != entt::null) return false;
            above.push_back(e);
        }
        return true;
    }
};

}  // namespace

void testPrefabs() {
    PrefabTest   t("prefabs");
    Scene&       scene = t.scene;
    entt::entity lamp  = scene.add(PrimitiveType::Cube, {5, 0.5f, 0});
    scene.name(lamp)               = "Lamp";
    scene.transform(lamp).rotation = {0, 30, 0};
    entt::entity bulb = t.child("Bulb", lamp, PrimitiveType::Sphere);
    t.child("Shade", bulb);
    scene.registry().emplace<Joint>(lamp).target = scene.id(bulb);  // a reference within it
    const entt::entity other = scene.add(PrimitiveType::Cube, {0, 0, 0});
    scene.registry().emplace<Navigator>(bulb).target = scene.id(other);  // and one to the outside

    const std::string path = t.file("lamp.prefab");
    CHECK(prefabs::save(scene, lamp, path, t.problem) && t.problem.empty());
    CHECK(prefabs::root(scene, t.named("Shade")) == lamp && prefabs::root(scene, other) == entt::null);
    CHECK(prefabs::changes(scene, lamp).empty() && prefabs::changes(scene, bulb) == std::vector<std::string>{"navigator"});  // the outside isn't in the file
    CHECK(!prefabs::save(scene, other, path, t.problem));  // doesn't replace another one
    CHECK(!prefabs::save(scene, other, t.file("lamp.txt"), t.problem) && !std::filesystem::exists(t.dir / "lamp.txt"));

    // Copies are complete, and their references lead to their own parts.
    const entt::entity a = prefabs::place(scene, path, {10, 0, 0}, t.problem), b = prefabs::place(scene, path, {20, 0, 0}, t.problem);
    CHECK(a != entt::null && b != entt::null && scene.subtree(a).size() == 3 && scene.name(a) == "Lamp 1" && scene.name(b) == "Lamp 2" && t.ordered());
    CHECK(scene.findById(scene.find<Joint>(b)->target) == t.named("Bulb", b) && scene.transform(b).rotation == glm::vec3(0) && scene.transform(b).position == glm::vec3(20, 0, 0));

    // A changed copy reaches the others, except where these have been changed themselves.
    const EntityId ida = scene.id(a), idb = scene.id(b), idl = scene.id(lamp);
    t.look(t.named("Shade", a)).color     = {1, 0, 0};
    t.look(t.named("Bulb", b)).roughness  = 0.9f;
    t.look(t.named("Bulb", b)).color      = {0, 0, 1};
    scene.remove(t.named("Shade", b));
    const entt::entity mine = t.child("Mine", t.named("Bulb", b));
    CHECK(mine != entt::null && prefabs::changes(scene, t.named("Bulb", b)) == std::vector<std::string>{"material"});
    t.look(t.named("Bulb", a)).color    = {0, 1, 0};
    t.look(t.named("Bulb", a)).metallic = 1.0f;
    t.child("Chain", a, PrimitiveType::Torus);
    scene.transform(a).scale = glm::vec3(2);
    History history;
    history.reset(scene);
    CHECK(prefabs::save(scene, a, path, t.problem));
    history.commit(scene);
    const entt::entity a2 = scene.findById(ida), b2 = scene.findById(idb), l2 = scene.findById(idl);
    CHECK(t.ordered() && scene.subtree(a2).size() == 4 && scene.subtree(l2).size() == 4 && scene.subtree(b2).size() == 4);  // of b, one was deleted and one is its own
    CHECK(t.look(t.named("Shade", l2)).color == glm::vec3(1, 0, 0) && t.named("Shade", b2) == entt::null && scene.parent(t.named("Mine")) == t.named("Bulb", b2));
    CHECK(t.look(t.named("Bulb", b2)).color == glm::vec3(0, 0, 1) && t.look(t.named("Bulb", b2)).roughness == 0.9f && t.look(t.named("Bulb", b2)).metallic == 1.0f);  // both
    CHECK(t.look(t.named("Bulb", l2)).color == glm::vec3(0, 1, 0) && scene.transform(l2).scale == glm::vec3(2) && scene.transform(l2).rotation == glm::vec3(0, 30, 0) && scene.transform(l2).position == glm::vec3(5, 0.5f, 0));
    CHECK(scene.name(l2) == "Lamp" && t.named("Chain", b2) != entt::null && scene.find<Navigator>(t.named("Bulb", l2))->target == scene.id(t.named(scene.name(scene.findById(scene.find<Navigator>(t.named("Bulb", l2))->target)))));
    history.undo(scene);
    CHECK(scene.subtree(scene.findById(idl)).size() == 3);
    history.redo(scene);

    // Scene files: the copies are complete there, and catch up with a prefab that was changed in the meantime.
    Camera      camera;
    std::string message;
    CHECK(saveScene(t.file("a.scene"), scene.state(), camera, message));
    const SceneState saved = scene.state();
    SceneState       loaded;
    CHECK(loadScene(t.file("a.scene"), loaded, camera, message) && message.empty() && loaded == saved);
    {
        std::string text;
        {
            std::ifstream in(t.dir / "lamp.prefab", std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        SceneJson::json file = SceneJson::json::parse(text);
        for (SceneJson::json& e : file["entities"]) {
            if (e["name"] == "Bulb") e["material"]["emissive"] = 3.0, e["material"]["color"] = {0.5, 0.5, 0.5};
            if (e["name"] == "Chain") e["name"] = "Rope";
        }
        file["entities"].push_back({{"id", 40}, {"name", "Switch"}, {"parent", file["entities"][1]["id"]}, {"mesh", {{"shape", "Cube"}}}});
        std::ofstream(t.dir / "lamp.prefab", std::ios::binary) << file.dump(1);
    }
    CHECK(prefabs::reload(scene, path, t.problem) && !prefabs::reload(scene, path, t.problem) && t.ordered());
    const auto check = [&] {
        const entt::entity x = scene.findById(idb), y = scene.findById(idl);
        CHECK(t.look(t.named("Bulb", x)).emissive == 3.0f && t.look(t.named("Bulb", x)).color == glm::vec3(0, 0, 1) && t.look(t.named("Bulb", y)).color == glm::vec3(0.5f));
        CHECK(t.named("Rope", x) != entt::null && t.named("Chain") == entt::null && t.named("Switch", x) != entt::null && t.named("Shade", x) == entt::null && t.named("Mine", x) != entt::null);
        CHECK(scene.parent(t.named("Switch", y)) == t.named("Bulb", y) && t.ordered());
    };
    check();
    CHECK(loadScene(t.file("a.scene"), loaded, camera, message));  // from before the change
    Scene fresh;
    std::swap(fresh.environment, scene.environment);
    scene.setState(loaded, 0);
    check();

    // Without the file, everything stays, and what is known about it isn't lost by saving.
    CHECK(saveScene(t.file("b.scene"), scene.state(), camera, message));
    std::filesystem::rename(t.dir / "lamp.prefab", t.dir / "gone.prefab");
    {
        std::ifstream   in(t.dir / "b.scene", std::ios::binary);
        std::string     text(std::istreambuf_iterator<char>(in), {});
        in.close();
        size_t at = 0;
        while ((at = text.find("lamp.prefab", at)) != std::string::npos) text.replace(at, 11, "lost.prefab");
        std::ofstream(t.dir / "c.scene", std::ios::binary) << text;
    }
    CHECK(loadScene(t.file("c.scene"), loaded, camera, message) && message.find("lost.prefab") != std::string::npos && loaded.entities.size() == scene.entities().size());
    CHECK(saveScene(t.file("d.scene"), loaded, camera, message));
    std::filesystem::rename(t.dir / "gone.prefab", t.dir / "lost.prefab");
    CHECK(loadScene(t.file("d.scene"), loaded, camera, message) && message.empty());
    scene.setState(loaded, 0);
    check();

    // Like the file again, apart from what was added; then without the link.
    entt::entity x = scene.findById(idb);
    prefabs::revert(scene, t.named("Mine") == entt::null ? x : scene.parent(t.named("Mine")));
    x = scene.findById(idb);
    CHECK(t.named("Shade", x) != entt::null && t.named("Mine", x) != entt::null && t.look(t.named("Bulb", x)).color == glm::vec3(0.5f) && t.ordered());
    for (const entt::entity e : scene.subtree(x)) CHECK(prefabs::changes(scene, e).empty());
    prefabs::unlink(scene, t.named("Bulb", x));
    for (const entt::entity e : scene.subtree(x)) CHECK(!scene.has<PrefabPart>(e));

    // Broken files say so.
    for (const char* text : {"", "[]", "{\"prefab\":1,\"entities\":[]}", "{\"prefab\":9,\"entities\":[{\"id\":1}]}", "{\"prefab\":1,\"entities\":[{\"id\":1},{\"id\":2}]}", "{\"prefab\":1,\"entities\":[{\"id\":1,\"parent\":1}]}",
                             "{\"prefab\":1,\"entities\":[{\"id\":1},{\"id\":1,\"parent\":1}]}", "{\"prefab\":1,\"entities\":[7]}"}) {
        static int        n    = 0;
        const std::string name = "bad" + std::to_string(++n) + ".prefab";
        std::ofstream(t.dir / name, std::ios::binary) << text;
        t.problem.clear();
        const size_t before = scene.entities().size();
        CHECK(prefabs::place(scene, t.file(name.c_str()), {}, t.problem) == entt::null && !t.problem.empty() && scene.entities().size() == before);
    }

    // One within another: plain parts in the file, and many copies are quick.
    scene.clear();
    entt::entity house = scene.addEmpty({0, 0, 0});
    entt::entity l     = prefabs::place(scene, t.file("lost.prefab"), {}, t.problem);
    scene.setParent(l, house);
    for (int i = 0; i < 6; ++i) t.child("Stone", house);
    CHECK(prefabs::save(scene, house, t.file("house.prefab"), t.problem) && prefabs::root(scene, t.named("Bulb")) == house);
    for (int i = 0; i < 400; ++i) CHECK(prefabs::place(scene, t.file("house.prefab"), {float(i) * 3.0f, 0, 5}, t.problem) != entt::null);
    house = scene.entities()[0];
    t.child("Roof", house);
    const auto now     = [] { return std::chrono::steady_clock::now(); };
    const auto seconds = [](auto from, auto to) { return std::chrono::duration<double>(to - from).count(); };
    const auto t0 = now();
    CHECK(prefabs::save(scene, house, t.file("house.prefab"), t.problem));
    const auto t1 = now();
    CHECK(scene.entities().size() == 401u * 13u && t.ordered());
    CHECK(saveScene(t.file("many.scene"), scene.state(), camera, message));
    const auto t2 = now();
    CHECK(loadScene(t.file("many.scene"), loaded, camera, message) && loaded == scene.state());
    const auto t3 = now();
    if (std::getenv("TIMES")) std::cerr << "401 copies of 13 parts: apply " << seconds(t0, t1) << " s, save " << seconds(t1, t2) << " s, load " << seconds(t2, t3) << " s\n";
    CHECK(seconds(t0, t3) < 20.0);
}

// The picture of a prefab shows everything of it, in its colours and at its place.
static void testPrefabPictures() {
    PrefabTest t("prefab_pictures");
    const auto put = [&](const char* name, const std::string& text) { std::ofstream(t.dir / name, std::ios::binary) << text; return t.file(name); };
    put("blue.material", R"({"material": 1, "color": [0, 0, 1]})");
    // A red box, and on top of it, by its parent, a blue ball. Beside them something hidden, and a light.
    const std::string path = put("lamp.prefab", R"({"prefab": 1, "version": 6, "next": 6, "entities": [
        {"id": 1, "name": "Base", "position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 2, 1], "mesh": {"shape": "Cube"}, "material": {"color": [1, 0, 0]}},
        {"id": 2, "name": "Ball", "parent": 1, "position": [0, 1, 0], "rotation": [0, 0, 0], "scale": [1, 0.5, 1], "mesh": {"shape": "Sphere"}, "material": {"file": "blue.material"}},
        {"id": 3, "name": "Gone", "parent": 1, "position": [50, 0, 0], "scale": [1, 1, 1], "mesh": {"shape": "Cube"}, "hidden": {}},
        {"id": 4, "name": "Light", "parent": 1, "position": [0, 9, 0], "light": {"type": "point"}},
        {"id": 5, "name": "Lost", "parent": 1, "position": [0, 0, 0], "mesh": {"model": "none.glb"}}]})");
    const AssetPreview p = makePreview(path);
    CHECK(p.entities == 5 && p.visible() && p.materials == 2 && p.triangles == (primitiveMesh(PrimitiveType::Cube).indices.size() + primitiveMesh(PrimitiveType::Sphere).indices.size()) / 3);
    CHECK(near(p.size.x, 1.0f) && near(p.size.y, 3.5f, 0.02f) && near(p.size.z, 1.0f) && p.notes.size() == 1 && p.notes[0].starts_with("none.glb"));
    const auto at = [&](int x, int y) { return &p.thumbnail.rgba[(static_cast<size_t>(y) * kThumbnailSize + static_cast<size_t>(x)) * 4]; };
    const uint8_t *ball = at(kThumbnailSize / 2, kThumbnailSize / 6), *box = at(kThumbnailSize / 2, kThumbnailSize * 3 / 4);
    CHECK(ball[3] == 255 && ball[2] > 100 && ball[0] < 60 && box[3] == 255 && box[0] > 100 && box[2] < 60 && at(2, 2)[3] == 0);

    // It is made again when something that it uses changes, or appears.
    const PreviewCache cache(t.file("cache"));
    AssetPreview       q;
    cache.save(path, p);
    CHECK(cache.load(path, q) && q.entities == 5 && q.thumbnail.rgba == p.thumbnail.rgba);
    put("blue.material", R"({"material": 1, "color": [0, 1, 0], "roughness": 0.5})");
    CHECK(!cache.load(path, q));
    cache.save(path, makePreview(path));
    CHECK(cache.load(path, q));
    put("none.glb", "nonsense");
    CHECK(!cache.load(path, q));

    CHECK(!makePreview(put("light.prefab", R"({"prefab": 1, "version": 6, "entities": [{"id": 1, "light": {"type": "point"}}]})")).visible());
    bool refused = false;
    try { makePreview(put("bad.prefab", "{}")); } catch (const std::exception&) { refused = true; }
    CHECK(refused);

    // What the editor has saved, with blocks and turned parts: the size is that of the real thing.
    Scene&             scene = t.scene;
    const entt::entity house = scene.addEmpty({3, 0, 0});
    const entt::entity wall  = scene.add(PrimitiveType::Cube, {3, 0, 0});
    BuildingBlock      block = BuildingBlock::standard(Kind::Wall);
    block.size               = {4, 3, 0.2f};
    scene.find<MeshRenderer>(wall)->setBlock(block);
    scene.setParent(wall, house);
    scene.transform(wall) = {};
    scene.transform(wall).rotation.y = 90.0f;
    CHECK(prefabs::save(scene, house, t.file("house.prefab"), t.problem));
    const AssetPreview h = makePreview(t.file("house.prefab"));
    CHECK(h.entities == 2 && near(h.size.x, 0.2f) && near(h.size.y, 3.0f) && near(h.size.z, 4.0f) && h.notes.empty());
}

// Materials as files.
void testMaterials() {
    testPrefabPictures();
    PrefabTest t("materials");
    Scene&     scene = t.scene;
    const auto png   = encodePng({8, 8, std::vector<uint8_t>(8 * 8 * 4, 200)});
    std::ofstream(t.dir / "glow.png", std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    const auto textOf = [](const std::string& path) {
        const auto data = files::read(path);
        return std::string(data.begin(), data.end());
    };
    const entt::entity a = scene.add(PrimitiveType::Cube, {0, 0, 0}), b = scene.add(PrimitiveType::Sphere, {3, 0, 0}), c = scene.add(PrimitiveType::Cube, {6, 0, 0});
    const EntityId     ida = scene.id(a), idb = scene.id(b), idc = scene.id(c);
    const auto         look = [&](EntityId id) -> Surface& { return *scene.find<Surface>(scene.findById(id)); };
    Surface            s;
    s.color     = {0.5f, 0.25f, 0.375f};
    s.roughness = 0.75f;
    std::string error;
    CHECK(assignTexture(s, TextureSlot::Emissive, t.file("glow.png"), error) && s.emissive == 1.0f && s.emissiveMap.id >= 0);

    const std::string path = t.file("lava.material");
    CHECK(!materials::save(scene, t.file("lava.txt"), s, t.problem) && !std::filesystem::exists(t.dir / "lava.txt"));
    t.problem.clear();
    CHECK(materials::save(scene, path, s, t.problem) && t.problem.empty() && textOf(path).find("\"glow.png\"") != std::string::npos);
    CHECK(materials::use(look(ida), path, t.problem) && materials::use(look(idb), path, t.problem) && t.problem.empty());
    CHECK(look(ida).color == s.color && look(ida).emissiveMap.id == s.emissiveMap.id && materials::users(scene, path) == 2);

    // A scene only has the name of the file.
    const auto json = SceneJson::toJson(scene.data(a), t.dir)["material"];
    CHECK(json.size() == 1 && json["file"] == "lava.material");
    CHECK(SceneJson::component(scene, a, "material", t.dir)["roughness"] == 0.75f);

    // One change reaches all, and undo takes it back in the file, too.
    History history;
    history.reset(scene);
    const auto commit = [&] {
        materials::follow(scene, ida);
        CHECK(materials::write(t.problem));
        history.commit(scene);
    };
    look(ida).roughness = 0.1f;
    commit();
    CHECK(look(idb).roughness == 0.1f && look(idc).roughness != 0.1f && textOf(path).find("0.1") != std::string::npos);
    history.undo(scene);
    commit();
    CHECK(look(ida).roughness == 0.75f && look(idb).roughness == 0.75f && textOf(path).find("0.75") != std::string::npos);
    history.redo(scene);
    commit();
    CHECK(look(idb).roughness == 0.1f && textOf(path).find("0.75") == std::string::npos);

    // Values of its own, as a script would set them, are in the file of the scene and win.
    look(idb).roughness = 0.4f;
    look(idb).emissiveMap = {};
    const auto own = SceneJson::toJson(scene.data(scene.findById(idb)), t.dir);
    CHECK(own["material"]["roughness"] == 0.4f && own["material"]["emissiveMap"] == "");
    EntityData  read;
    std::string warning;
    SceneJson::read(own, read, t.dir, warning);
    CHECK(warning.empty() && read.get<Surface>() == look(idb));
    CHECK(materials::refresh(look(idb)) && look(idb).roughness == 0.1f && !materials::refresh(look(idb)));
    materials::loadTextures(look(idb), warning);
    SceneJson::read({{"material", {{"file", ""}}}}, read, t.dir, warning);
    CHECK(read.get<Surface>()->file.empty() && read.get<Surface>()->roughness == 0.4f);
    SceneJson::read({{"material", {{"file", "nothing.material"}}}}, read, t.dir, warning);
    CHECK(!warning.empty() && read.get<Surface>()->file == t.file("nothing.material"));  // not lost when it is saved again

    // Something else changes the file.
    std::string text = textOf(path);
    CHECK(!materials::reload(scene, path, t.problem));
    files::write(path, text.replace(text.find("0.1"), 3, "0.9"));
    CHECK(materials::reload(scene, path, t.problem) && look(ida).roughness == 0.9f && look(idb).roughness == 0.9f);
    files::write(path, "{ broken");
    CHECK(!materials::reload(scene, path, t.problem) && !t.problem.empty() && look(ida).roughness == 0.9f);
    t.problem.clear();
    files::write(path, text);
    history.commit(scene);

    // If it happens while nothing uses it, undo does not put the old one back.
    materials::use(look(idc), path, t.problem);
    history.commit(scene);
    for (const EntityId id : {ida, idb, idc}) look(id).file.clear();
    history.commit(scene);
    text.replace(text.find("0.9"), 3, "0.6");
    files::write(path, text);
    CHECK(materials::reload(scene, path, t.problem));
    history.undo(scene);
    commit();
    CHECK(look(ida).roughness == 0.6f && look(idc).roughness == 0.6f && textOf(path) == text);

    // Prefabs that use it follow, also those that are placed later.
    const std::string prefab = t.file("stone.prefab");
    CHECK(prefabs::save(scene, scene.findById(idc), prefab, t.problem) && textOf(prefab).find("roughness") == std::string::npos);
    look(ida).roughness = 0.2f;
    commit();
    CHECK(prefabs::changes(scene, scene.findById(idc)).empty());
    const entt::entity placed = prefabs::place(scene, prefab, {9, 0, 0}, t.problem);
    CHECK(placed != entt::null && scene.find<Surface>(placed)->roughness == 0.2f && scene.find<Surface>(placed)->emissiveMap.id >= 0 && scene.find<Surface>(placed)->file == path);

    // A picture for the assets.
    const AssetPreview p = makePreview(path);
    CHECK(p.textures == 1 && p.thumbnail.width == kThumbnailSize && p.thumbnail.rgba[(size_t(kThumbnailSize / 2) * kThumbnailSize + kThumbnailSize / 2) * 4 + 3] == 255);

    // Many that use the same are no trouble.
    for (int i = 0; i < 20000; ++i) scene.registry().emplace_or_replace<Surface>(scene.registry().create(), look(ida));
    const auto start = std::chrono::steady_clock::now();
    materials::follow(scene, ida);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::cout << "materials: 20,000 users looked at in " << ms << " ms\n";
}

void testDecals() {
    PrefabTest t("decals");
    Scene&     scene = t.scene;
    // Its +Z along the normal, and the picture upright.
    for (const glm::vec3& n : {glm::vec3(0, 0, 1), glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), glm::vec3(0, -1, 0), glm::normalize(glm::vec3(1, 2, -3)), glm::vec3(0, 0, -5)}) {
        const glm::quat q = decals::facing(n);
        CHECK(glm::distance(q * glm::vec3(0, 0, 1), glm::normalize(n)) < 1e-4f && std::abs(glm::length(q) - 1.0f) < 1e-4f);
        if (std::abs(glm::normalize(n).y) < 0.9f) CHECK((q * glm::vec3(0, 1, 0)).y > 0.0f && std::abs((q * glm::vec3(1, 0, 0)).y) < 1e-4f);
    }
    CHECK(glm::distance(decals::facing({0, 1, 0}, {1, 0, 0}) * glm::vec3(0, 1, 0), glm::vec3(1, 0, 0)) < 1e-4f);

    const auto png = encodePng({16, 8, std::vector<uint8_t>(16 * 8 * 4, 200)});
    std::ofstream(t.dir / "sign.png", std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    const entt::entity wall = scene.add(PrimitiveType::Cube, {0, 0.5f, 0}), box = scene.add(PrimitiveType::Cube, {5, 0.5f, 0});
    scene.find<RigidBody>(wall)->type = RigidBody::Type::Static;
    CHECK(!decals::moves(scene, wall) && decals::moves(scene, box));
    const entt::entity a = decals::put(scene, {0, 0.5f, 0.5f}, {0, 0, 1}, {0, 1, 0}, wall, t.file("sign.png"), 2.0f, t.problem);
    CHECK(a != entt::null && t.problem.empty() && scene.parent(a) == entt::null && scene.transform(a).scale == glm::vec3(2, 1, 1) && scene.find<Surface>(a)->colorMap.id >= 0 && decals::carrier(scene, a) == entt::null);
    const entt::entity b = decals::put(scene, {5, 1, 0}, {0, 1, 0}, {0, 0, -1}, box, "", 1.0f, t.problem);
    CHECK(scene.parent(b) == box && decals::carrier(scene, b) == box && glm::distance(scene.world(b).position, {5, 1, 0}) < 1e-4f);
    CHECK(decals::put(scene, {}, {0, 1, 0}, {0, 0, -1}, wall, t.file("none.png"), 1.0f, t.problem) == entt::null && !t.problem.empty());

    // In files.
    *scene.find<Decal>(a) = {0.5f, 40.0f, 25.0f, -3, true};
    EntityData  read;
    std::string warning;
    SceneJson::read(SceneJson::toJson(scene.data(a), t.dir), read, t.dir, warning);
    CHECK(warning.empty() && read.get<Decal>() == *scene.find<Decal>(a) && read.get<Surface>() == *scene.find<Surface>(a));

    // One that hangs in the air is found.
    *scene.find<Decal>(a) = {};
    const auto findings = [&] {
        int n = 0;
        for (const auto& f : check::scene(scene)) n += f.kind == "decal";
        return n;
    };
    CHECK(findings() == 0);
    scene.transform(a).position = {0, 9, 0};
    CHECK(findings() == 1);
    scene.transform(a).position = {5, 0.5f, 0.5f};  // at the box, which moves
    CHECK(findings() == 1);
}
