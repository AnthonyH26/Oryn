// Headless tests for the non-rendering parts of the engine: run with ctest or directly.
// Usage: engine_tests [history|ecs|cameras|obj|io|physics|tools|mcp|gltf|assets|compression]
#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"
#include "scene/Camera.h"
#include "scene/CameraDirector.h"
#include "scene/History.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "check.h"

int failures = 0;

void testTools();  // agent_tests.cpp
void testMcp();
void testGltf();
void testAssets();
void testCompression();

std::filesystem::path tempDir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / name;
    std::filesystem::create_directories(dir);
    return dir;
}

namespace {


void writeText(const std::filesystem::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }

void testHistory() {
    Scene   scene;
    History history;
    history.reset(scene);
    history.commit(scene);
    CHECK(!history.canUndo());
    const EntityId id = scene.id(scene.add(PrimitiveType::Cube, {0, 0, 0}));
    history.commit(scene);
    auto cube = [&] { return scene.findById(id); };  // undo keeps ids, not handles
    scene.transform(cube()).position.x = 3.0f;
    history.commit(scene);
    history.undo(scene);
    CHECK(scene.transform(cube()).position.x == 0.0f && scene.selected == cube());
    history.undo(scene);
    CHECK(scene.entities().empty() && scene.selected == entt::null && !history.canUndo());
    history.redo(scene);
    history.redo(scene);
    CHECK(scene.entities().size() == 1 && scene.transform(cube()).position.x == 3.0f && !history.canRedo());
    history.undo(scene);
    scene.environment.ambient = 0.5f;  // a new edit discards the redo steps
    history.commit(scene);
    CHECK(!history.canRedo());
    history.commit(scene);

    // Adding and removing components can be undone, too.
    scene.registry().remove<Surface>(cube());
    scene.registry().emplace<Light>(cube()).range = 3.0f;
    history.commit(scene);
    history.undo(scene);
    CHECK(scene.has<Surface>(cube()) && !scene.has<Light>(cube()));
    history.redo(scene);
    CHECK(!scene.has<Surface>(cube()) && scene.find<Light>(cube())->range == 3.0f);

    CHECK(scene.name(scene.duplicate(cube())) == "Cube 2");
}

void testEcs() {
    Scene              scene;
    const entt::entity cube = scene.add(PrimitiveType::Cube, {0, 0, 0}), light = scene.addLight({0, 2, 0});
    CHECK(scene.has<MeshRenderer>(cube) && scene.has<Surface>(cube) && scene.has<RigidBody>(cube) && !scene.has<Light>(cube));
    CHECK(scene.has<Light>(light) && !scene.has<MeshRenderer>(light) && !scene.has<RigidBody>(light));

    // Duplicates copy every component, get their own id and stay next to the original.
    scene.registry().emplace<PlayerController>(cube).moveSpeed = 9.0f;
    const entt::entity copy = scene.duplicate(cube);
    CHECK(scene.entities() == std::vector<entt::entity>({cube, copy, light}) && scene.selected == copy);
    CHECK(scene.find<PlayerController>(copy)->moveSpeed == 9.0f && scene.id(copy) != scene.id(cube));
    CHECK(scene.registry().view<MeshRenderer>().size() == 2 && scene.registry().view<Light>().size() == 1);

    // matches() notices each kind of difference.
    const SceneState state = scene.state();
    CHECK(scene.matches(state) && state == scene.state());
    auto differs = [&](auto&& change) {
        change();
        const bool result = !scene.matches(state) && !(scene.state() == state);
        scene.setState(state, 0);
        return result && scene.matches(state);
    };
    auto first = [&] { return scene.entities()[0]; };
    CHECK(differs([&] { scene.name(first()) = "x"; }));
    CHECK(differs([&] { scene.transform(first()).scale.y = 2.0f; }));
    CHECK(differs([&] { scene.find<Surface>(first())->metallic = 1.0f; }));
    CHECK(differs([&] { scene.registry().remove<RigidBody>(first()); }));
    CHECK(differs([&] { scene.registry().emplace<Light>(first()); }));
    CHECK(differs([&] { scene.remove(first()); }));
    CHECK(differs([&] { scene.environment.gravity = 1.0f; }));

    // Ids survive restoring, and are never used again.
    const EntityId last = scene.id(scene.entities().back());
    scene.remove(scene.entities().back());
    CHECK(scene.findById(last) == entt::null);
    const EntityId fresh = scene.id(scene.addEmpty({0, 0, 0}));
    CHECK(fresh > last);
    scene.setState(state, last);
    CHECK(scene.selectedId() == last && scene.id(scene.addEmpty({0, 0, 0})) > fresh);
    scene.clear();
    CHECK(scene.entities().empty() && scene.registry().view<Transform>().empty() && scene.id(scene.addEmpty({0, 0, 0})) > fresh);

    // Without an entity these do nothing.
    CHECK(scene.duplicate(entt::null) == entt::null);
    scene.remove(entt::null);
    CHECK(scene.entities().size() == 1);
}

void testCameras() {
    auto near3 = [](const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < 1e-3f; };
    using Mode = GameCamera::Mode;
    Scene  scene;
    Camera camera;
    auto   run = [&](CameraDirector& d, float seconds) { for (int i = 0; i < int(seconds * 60.0f + 0.5f); ++i) d.update(scene, 1.0f / 60.0f, camera); };

    {  // Without cameras the view orbits the player.
        const entt::entity player = scene.addPlayer({5, 0.5f, 0});
        CameraDirector     d;
        d.start(scene, camera);
        run(d, 3.0f);
        CHECK(!d.active() && !camera.rotation && near3(camera.target, scene.transform(player).position) && camera.distance == 7.0f);
        camera.reset();
    }
    const entt::entity player = scene.entities()[0];
    Transform          t;
    t.position = {0, 2, 10};
    const entt::entity eyes = scene.addCamera(Mode::FirstPerson, {});
    const entt::entity shot = scene.addCamera(Mode::Fixed, t);
    scene.find<GameCamera>(shot)->duration = 2.0f;
    t.position = {10, 2, 0};
    t.rotation = {0, 90, 0};  // towards -X
    const entt::entity second = scene.addCamera(Mode::Fixed, t);
    GameCamera&        s2     = *scene.find<GameCamera>(second);
    s2.startTime = 1.0f;
    s2.duration  = 1.5f;
    s2.blend     = 0.5f;
    {  // A cutscene: a shot, a glide to the next one, then back to the eyes of the player.
        CameraDirector d;
        d.start(scene, camera);
        CHECK(d.active() == scene.id(shot) && near3(camera.position(), {0, 2, 10}) && near3(camera.flatForward(), {0, 0, -1}));
        run(d, 1.25f);
        CHECK(d.active() == scene.id(second) && near3(camera.position(), {5.2f, 2, 4.8f}) == false && camera.position().x > 3.0f && camera.position().x < 7.5f);
        run(d, 0.5f);
        CHECK(near3(camera.position(), {10, 2, 0}) && near3(camera.flatForward(), {-1, 0, 0}));
        run(d, 1.0f);
        CHECK(d.active() == scene.id(eyes) && near3(camera.position(), {5, 0.9f, 0}) && CameraDirector::hidden(scene, d.active()) == player);
        CHECK(CameraDirector::mouseLook(scene, d.active()) && !CameraDirector::mouseLook(scene, scene.id(shot)));

        // Looking around survives another shot; walking moves the eyes along.
        camera.yaw = glm::radians(90.0f);
        d.use(scene.id(shot), 0.0f);
        run(d, 0.1f);
        CHECK(near3(camera.position(), {0, 2, 10}) && d.chosen() == scene.id(shot));
        d.use(0, 0.0f);
        scene.transform(player).position.x = 6.0f;
        run(d, 0.1f);
        CHECK(near3(camera.flatForward(), {-1, 0, 0}) && near3(camera.position(), {6, 0.9f, 0}));
    }
    {  // Follow and third person look at the player; a fixed camera can turn towards something.
        GameCamera& c = *scene.find<GameCamera>(eyes);
        const glm::vec3 p = scene.transform(player).position;
        c.setMode(Mode::Follow);
        CameraPose pose = CameraDirector::preview(scene, eyes);
        CHECK(near3(pose.position, p + c.offset) && near3(pose.rotation * glm::vec3(0, 0, -1), glm::normalize(-c.offset)));
        c.setMode(Mode::ThirdPerson);
        pose = CameraDirector::preview(scene, eyes);
        CHECK(near3(pose.position + pose.rotation * glm::vec3(0, 0, -c.distance), p + c.offset));
        scene.find<GameCamera>(shot)->target = scene.id(player);
        pose = CameraDirector::preview(scene, shot);
        CHECK(near3(pose.rotation * glm::vec3(0, 0, -1), glm::normalize(p - pose.position)));
        c.offset = {0, 5, 0};  // straight down
        c.mode   = Mode::Follow;
        CHECK(near3(CameraDirector::preview(scene, eyes).rotation * glm::vec3(0, 0, -1), {0, -1, 0}));
    }
    {  // The picture can fill a part of the window; the middle of that part is what the camera points at.
        Camera view;
        view.frame = {0.25f, 0.1f, 0.5f, 0.6f};
        const Ray ray = view.screenRay({500, 400}, {1000, 1000});
        CHECK(glm::distance(ray.direction, glm::normalize(view.target - view.position())) < 1e-3f);
    }
    {  // References survive saving and loading, although ids change.
        const auto  path = MeshLibrary::toUtf8(tempDir("cameras") / "c.scene");
        std::string message;
        CHECK(saveScene(path, scene.state(), camera, message));
        SceneState loaded;
        CHECK(loadScene(path, loaded, camera, message));
        scene.load(loaded);
        const EntityId target = scene.find<GameCamera>(scene.entities()[2])->target;
        CHECK(target && scene.findById(target) == scene.entities()[0] && scene.id(scene.entities()[0]) > scene.entities().size());
        scene.remove(scene.entities()[0]);  // what it looked at
        CameraDirector::preview(scene, scene.entities()[0]);
        CHECK(CameraDirector::hidden(scene, scene.id(scene.entities()[0])) == entt::null);
    }
}

const char* const kQuad = "v 0 0 0\nv 4 0 0\nv 4 2 0\nv 0 2 0\nf 1 2 3 4\n";

void testObj() {
    const auto  dir = tempDir("obj");
    std::string error;
    writeText(dir / "quad.obj", kQuad);
    const int id = MeshLibrary::load(MeshLibrary::toUtf8(dir / "quad.obj"), error);
    CHECK(id >= 0);
    if (id >= 0) {
        const auto& a = MeshLibrary::get(id);
        CHECK(a.data.indices.size() == 6);
        CHECK(a.originalSize == 4.0f);
        CHECK(std::abs(a.halfExtents.x - 0.5f) < 1e-5f && std::abs(a.halfExtents.y - 0.25f) < 1e-5f);
        CHECK(a.data.vertices[0].normal.z > 0.99f);
        CHECK(MeshLibrary::load(a.path, error) == id);
        CHECK(MeshLibrary::load(MeshLibrary::toUtf8(dir / "x/../quad.obj"), error) == id);
    }
    // CRLF, relative indices, normals facing against the winding, all index forms.
    writeText(dir / "neg.obj", "v 0 0 0\r\nv 1 0 0\r\nv 0 1 0\r\nvt 0 0\r\nvn 0 0 -1\r\nf -3/1/-1 -2//1 -1/1/1 # c\r\n");
    const int neg = MeshLibrary::load(MeshLibrary::toUtf8(dir / "neg.obj"), error);
    CHECK(neg >= 0);
    if (neg >= 0) {
        const MeshData& m = MeshLibrary::get(neg).data;
        auto            p = [&](int i) { return m.vertices[m.indices[i]].position; };
        CHECK(m.vertices.size() == 3 && glm::cross(p(1) - p(0), p(2) - p(0)).z < 0.0f);
    }
    for (const char* bad : {"", "v 0 0 0\nf 1 2 3\n", "v 0 x 0\n", "v 0 0 0\nf 1 1 1\n", "f 0 0 0\n", "v 1 1 1\nf a b c"}) {
        writeText(dir / "bad.obj", bad);
        error.clear();
        CHECK(MeshLibrary::load(MeshLibrary::toUtf8(dir / "bad.obj"), error) == -1 && !error.empty());
    }
    CHECK(MeshLibrary::load("does/not/exist.obj", error) == -1);
}

// Files don't store ids.
bool sameContent(SceneState a, SceneState b) {
    for (SceneState* s : {&a, &b}) for (EntityData& e : s->entities) e.id = 0;
    return a == b;
}

void testIo() {
    const auto  dir = tempDir("io") / std::filesystem::path(u8"sc\u00e8ne");
    std::string message;
    std::filesystem::create_directories(dir / "models");
    writeText(dir / "models/quad.obj", kQuad);
    const std::string model = MeshLibrary::toUtf8(dir / "models/quad.obj");
    const std::string path  = MeshLibrary::toUtf8(dir / "test.scene");

    Scene scene;
    scene.add(PrimitiveType::Torus, {1.1f, 2.2f, -3.3f});
    const entt::entity torus = scene.selected;
    scene.find<Surface>(torus)->metallic = 0.7f;
    scene.registry().emplace<Light>(torus).range = 5.0f;  // a mesh that is also a light
    scene.name(torus) = "Quote \" and \xC3\xA9";
    scene.addLight({0, 3, 0}, Light::Type::Spot);
    scene.addPlayer({0, 1, 0});
    scene.addModel(MeshLibrary::load(model, message), {0, 0, 0});
    scene.registry().remove<RigidBody>(scene.selected);
    scene.addEmpty({1, 1, 1});
    scene.environment.gravity = 3.7f;
    Camera camera;
    camera.distance = 12.5f;
    CHECK(saveScene(path, scene.state(), camera, message));
    CHECK(saveScene(path, scene.state(), camera, message));  // overwriting works

    SceneState loaded;
    Camera     loadedCamera;
    CHECK(loadScene(path, loaded, loadedCamera, message));
    CHECK(message.empty());
    CHECK(sameContent(loaded, scene.state()));
    CHECK(loadedCamera.distance == 12.5f);

    // The model path is relative, so the whole folder can be moved.
    std::ifstream     file(dir / "test.scene");
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    CHECK(text.find("\"models/quad.obj\"") != std::string::npos);

    const SceneState before = loaded;
    for (const char* bad : {"", "[]", "{}", "{\"entities\":[{\"kind\":\"wat\"}]}", "{\"entities\":[{\"position\":[1]}]}",
                            "{\"entities\":[{\"scale\":\"big\"}]}", "{\"version\":99,\"entities\":[]}", "{\"version\":2,\"entities\":[{\"mesh\":5}]}",
                            "{\"version\":2,\"entities\":[{\"rigidBody\":{\"type\":\"none\"}}]}"}) {
        writeText(dir / "bad.scene", bad);
        message.clear();
        CHECK(!loadScene(MeshLibrary::toUtf8(dir / "bad.scene"), loaded, loadedCamera, message) && !message.empty());
        CHECK(loaded == before);
    }
    writeText(dir / "gone.scene", "{\"entities\":[{\"name\":\"A\",\"model\":\"nope.obj\"}]}");
    CHECK(loadScene(MeshLibrary::toUtf8(dir / "gone.scene"), loaded, loadedCamera, message));
    CHECK(!message.empty() && loaded.entities.size() == 1 && loaded.entities[0].get<MeshRenderer>()->modelId == -1);
    CHECK(!saveScene(MeshLibrary::toUtf8(dir / "no/such/dir/x.scene"), scene.state(), camera, message));

    // Files of version 1, where an entity was one flat list of properties.
    writeText(dir / "v1.scene", R"({"version": 1, "entities": [
        {"name": "Box", "shape": "Sphere", "position": [1, 2, 3], "color": [1, 0, 0], "roughness": 0.9, "body": "static", "friction": 0.1, "player": false},
        {"name": "Ghost", "body": "none"},
        {"name": "Lamp", "kind": "pointLight", "color": [0, 1, 0], "intensity": 7, "range": 3},
        {"name": "Hero", "shape": "Cylinder", "body": "none", "player": true, "mass": 70, "moveSpeed": 6},
        {"name": "Model", "model": "models/quad.obj", "importedMaterial": false}]})");
    CHECK(loadScene(MeshLibrary::toUtf8(dir / "v1.scene"), loaded, loadedCamera, message) && message.empty() && loaded.entities.size() == 5);
    if (loaded.entities.size() == 5) {
        const auto& e = loaded.entities;
        CHECK(e[0].get<MeshRenderer>()->shape == PrimitiveType::Sphere && e[0].transform.position.z == 3.0f && !e[0].get<PlayerController>());
        CHECK(e[0].get<Surface>()->color == glm::vec3(1, 0, 0) && e[0].get<Surface>()->roughness == 0.9f);
        CHECK(e[0].get<RigidBody>()->type == RigidBody::Type::Static && e[0].get<RigidBody>()->friction == 0.1f);
        CHECK(e[1].get<MeshRenderer>() && !e[1].get<RigidBody>() && e[1].get<Surface>()->color == glm::vec3(0.8f));
        CHECK(!e[2].get<MeshRenderer>() && !e[2].get<Surface>() && !e[2].get<RigidBody>());
        CHECK(!e[2].get<Light>()->shadows && e[2].get<Light>()->intensity == 7.0f && e[2].get<Light>()->color == glm::vec3(0, 1, 0));
        CHECK(e[3].get<PlayerController>()->moveSpeed == 6.0f && e[3].get<RigidBody>()->mass == 70.0f && e[3].get<RigidBody>()->type == RigidBody::Type::Dynamic);
        CHECK(e[4].get<MeshRenderer>()->modelId >= 0 && !e[4].get<Surface>()->imported);
    }
}

void simulate(Scene& scene, float seconds, PlayerInput input = {}, float dt = 1.0f / 144.0f) {
    PhysicsWorld world(scene);
    for (float t = 0.0f; t < seconds; t += dt) {
        world.update(scene, dt, input);
        input.jump = false;
    }
}

void testPhysics() {
    auto y = [](const Scene& s, entt::entity e) { return s.transform(e).position.y; };
    {  // Every primitive, tilted and unevenly scaled, comes to rest on the ground.
        Scene scene;
        for (int i = 0; i < kPrimitiveCount; ++i) {
            const entt::entity e = scene.add(static_cast<PrimitiveType>(i), {i * 5.0f, 3.0f, 0.0f});
            scene.find<RigidBody>(e)->type = RigidBody::Type::Dynamic;
            scene.transform(e).scale       = {1.0f, 0.8f, 1.3f};
            scene.transform(e).rotation    = {20.0f, 30.0f, 10.0f};
        }
        simulate(scene, 6.0f);
        for (const entt::entity e : scene.entities()) {
            CHECK(y(scene, e) > -0.05f && y(scene, e) < 0.9f);
            CHECK(scene.transform(e).scale == glm::vec3(1.0f, 0.8f, 1.3f));
        }
    }
    {  // A stack stays up; static and body-less objects don't move.
        Scene        scene;
        entt::entity top = entt::null;
        for (int i = 0; i < 5; ++i) top = scene.add(PrimitiveType::Cube, {0.0f, 0.5f + i, 0.0f});
        const entt::entity fixed = scene.add(PrimitiveType::Cube, {9, 5, 0}), ghost = scene.add(PrimitiveType::Cube, {12, 5, 0});
        scene.find<RigidBody>(fixed)->type = RigidBody::Type::Static;
        scene.registry().remove<RigidBody>(ghost);
        simulate(scene, 4.0f);
        CHECK(std::abs(y(scene, top) - 4.5f) < 0.1f && std::abs(scene.transform(top).position.x) < 0.1f);
        CHECK(y(scene, fixed) == 5.0f && y(scene, ghost) == 5.0f);
    }
    {  // Objects rest on a static plane, and fall forever without a floor.
        Scene scene;
        scene.environment.groundCollision = false;
        scene.add(PrimitiveType::Plane, {0, 2, 0});
        const entt::entity caught = scene.add(PrimitiveType::Sphere, {0, 20, 0}), lost = scene.add(PrimitiveType::Sphere, {50, 2, 0});
        simulate(scene, 6.0f);
        CHECK(std::abs(y(scene, caught) - 2.5f) < 0.05f);
        CHECK(y(scene, lost) < -50.0f);
    }
    {  // Components combine: a lamp can fall, and a body without a mesh is an invisible box that holds things up.
        Scene              scene;
        const entt::entity lamp = scene.addLight({0, 6, 0}), shelf = scene.addEmpty({0, 2, 0});
        scene.registry().emplace<RigidBody>(lamp);
        scene.registry().emplace<RigidBody>(shelf).type = RigidBody::Type::Static;
        simulate(scene, 3.0f);
        CHECK(std::abs(y(scene, lamp) - 3.0f) < 0.05f && y(scene, shelf) == 2.0f);
    }
    {  // The player walks at its speed, stays upright and jumps to its jump height.
        Scene              scene;
        const entt::entity walker = scene.addPlayer({0, 0.5f, 0});
        simulate(scene, 2.0f, {{1, 0, 0}, false});
        const Transform& t = scene.transform(walker);
        CHECK(std::abs(t.position.x - 10.0f) < 0.4f);
        CHECK(std::abs(t.rotation.x) < 0.1f && std::abs(t.rotation.z) < 0.1f);

        Scene              jumper;
        const entt::entity player = jumper.addPlayer({0, 0.5f, 0});
        jumper.registry().remove<RigidBody>(player);  // a player always has a body
        PhysicsWorld world(jumper);
        float        top = 0.0f;
        for (int i = 0; i < 240; ++i) {
            world.update(jumper, 1.0f / 144.0f, {glm::vec3(0.0f), i == 40 || i == 70});  // no second jump in mid-air
            top = std::max(top, y(jumper, player));
        }
        CHECK(std::abs(top - 1.7f) < 0.15f);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    try {
        if (only.empty() || only == "history") testHistory();
        if (only.empty() || only == "ecs") testEcs();
        if (only.empty() || only == "cameras") testCameras();
        if (only.empty() || only == "obj") testObj();
        if (only.empty() || only == "io") testIo();
        if (only.empty() || only == "physics") testPhysics();
        if (only.empty() || only == "tools") testTools();
        if (only.empty() || only == "mcp") testMcp();
        if (only.empty() || only == "gltf") testGltf();
        if (only.empty() || only == "assets") testAssets();
        if (only.empty() || only == "compression") testCompression();
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return 1;
    }
    std::cout << (failures ? "FAILED\n" : "OK\n") << std::flush;  // process shutdown can lose buffered output after networking
    return failures ? 1 : 0;
}
