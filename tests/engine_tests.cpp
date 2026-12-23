// Headless tests for the non-rendering parts of the engine: run with ctest or directly.
// Usage: engine_tests [history|io|obj|physics|tools|mcp]
#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"
#include "scene/Camera.h"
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

namespace {

std::filesystem::path tempDir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / name;
    std::filesystem::create_directories(dir);
    return dir;
}

void writeText(const std::filesystem::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }

void testHistory() {
    Scene   scene;
    History history;
    history.reset(scene);
    history.commit(scene);
    CHECK(!history.canUndo());
    scene.add(PrimitiveType::Cube, {0, 0, 0});
    history.commit(scene);
    scene.entities[0].position.x = 3.0f;
    history.commit(scene);
    history.undo(scene);
    CHECK(scene.entities[0].position.x == 0.0f && scene.selected == 0);
    history.undo(scene);
    CHECK(scene.entities.empty() && scene.selected == -1 && !history.canUndo());
    history.redo(scene);
    history.redo(scene);
    CHECK(scene.entities.size() == 1 && scene.entities[0].position.x == 3.0f && !history.canRedo());
    history.undo(scene);
    scene.environment.ambient = 0.5f;  // a new edit discards the redo steps
    history.commit(scene);
    CHECK(!history.canRedo());

    scene.duplicate(0);
    CHECK(scene.entities[1].name == "Cube 2");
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

void testIo() {
    const auto  dir = tempDir("io") / std::filesystem::path(u8"sc\u00e8ne");
    std::string message;
    std::filesystem::create_directories(dir / "models");
    writeText(dir / "models/quad.obj", kQuad);
    const std::string model = MeshLibrary::toUtf8(dir / "models/quad.obj");
    const std::string path  = MeshLibrary::toUtf8(dir / "test.scene");

    Scene scene;
    scene.add(PrimitiveType::Torus, {1.1f, 2.2f, -3.3f});
    scene.entities[0].metallic = 0.7f;
    scene.entities[0].name     = "Quote \" and \xC3\xA9";
    scene.addLight({0, 3, 0});
    scene.addPlayer({0, 1, 0});
    scene.addModel(MeshLibrary::load(model, message), {0, 0, 0});
    scene.environment.gravity = 3.7f;
    Camera camera;
    camera.distance = 12.5f;
    CHECK(saveScene(path, scene, camera, message));
    CHECK(saveScene(path, scene, camera, message));  // overwriting works

    SceneState loaded;
    Camera     loadedCamera;
    CHECK(loadScene(path, loaded, loadedCamera, message));
    CHECK(message.empty());
    CHECK(loaded == scene.state());
    CHECK(loadedCamera.distance == 12.5f);

    // The model path is relative, so the whole folder can be moved.
    std::ifstream     file(dir / "test.scene");
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    CHECK(text.find("\"models/quad.obj\"") != std::string::npos);

    const SceneState before = loaded;
    for (const char* bad : {"", "[]", "{}", "{\"entities\":[{\"kind\":\"wat\"}]}", "{\"entities\":[{\"position\":[1]}]}",
                            "{\"entities\":[{\"scale\":\"big\"}]}", "{\"version\":99,\"entities\":[]}"}) {
        writeText(dir / "bad.scene", bad);
        message.clear();
        CHECK(!loadScene(MeshLibrary::toUtf8(dir / "bad.scene"), loaded, loadedCamera, message) && !message.empty());
        CHECK(loaded == before);
    }
    writeText(dir / "gone.scene", "{\"entities\":[{\"name\":\"A\",\"model\":\"nope.obj\"}]}");
    CHECK(loadScene(MeshLibrary::toUtf8(dir / "gone.scene"), loaded, loadedCamera, message));
    CHECK(!message.empty() && loaded.entities.size() == 1 && loaded.entities[0].meshId == -1);
    CHECK(!saveScene(MeshLibrary::toUtf8(dir / "no/such/dir/x.scene"), scene, camera, message));
}

void simulate(Scene& scene, float seconds, PlayerInput input = {}, float dt = 1.0f / 144.0f) {
    PhysicsWorld world(scene);
    for (float t = 0.0f; t < seconds; t += dt) {
        world.update(scene, dt, input);
        input.jump = false;
    }
}

void testPhysics() {
    {  // Every primitive, tilted and unevenly scaled, comes to rest on the ground.
        Scene scene;
        for (int i = 0; i < kPrimitiveCount; ++i) {
            Entity& e  = scene.entities[scene.add(static_cast<PrimitiveType>(i), {i * 5.0f, 3.0f, 0.0f})];
            e.body     = BodyType::Dynamic;
            e.scale    = {1.0f, 0.8f, 1.3f};
            e.rotation = {20.0f, 30.0f, 10.0f};
        }
        const Scene start = scene;
        simulate(scene, 6.0f);
        for (int i = 0; i < kPrimitiveCount; ++i) {
            const Entity& e = scene.entities[i];
            CHECK(e.position.y > -0.05f && e.position.y < 0.9f);
            CHECK(e.scale == start.entities[i].scale);
        }
    }
    {  // A stack stays up; static and body-less objects don't move.
        Scene scene;
        for (int i = 0; i < 5; ++i) scene.add(PrimitiveType::Cube, {0.0f, 0.5f + i, 0.0f});
        scene.entities[scene.add(PrimitiveType::Cube, {9, 5, 0})].body = BodyType::Static;
        scene.entities[scene.add(PrimitiveType::Cube, {12, 5, 0})].body = BodyType::None;
        simulate(scene, 4.0f);
        CHECK(std::abs(scene.entities[4].position.y - 4.5f) < 0.1f && std::abs(scene.entities[4].position.x) < 0.1f);
        CHECK(scene.entities[5].position.y == 5.0f && scene.entities[6].position.y == 5.0f);
    }
    {  // Objects rest on a static plane, and fall forever without a floor.
        Scene scene;
        scene.environment.groundCollision = false;
        scene.add(PrimitiveType::Plane, {0, 2, 0});
        scene.add(PrimitiveType::Sphere, {0, 20, 0});
        scene.add(PrimitiveType::Sphere, {50, 2, 0});
        simulate(scene, 6.0f);
        CHECK(std::abs(scene.entities[1].position.y - 2.5f) < 0.05f);
        CHECK(scene.entities[2].position.y < -50.0f);
    }
    {  // The player walks at its speed, stays upright and jumps to its jump height.
        Scene scene;
        scene.addPlayer({0, 0.5f, 0});
        simulate(scene, 2.0f, {{1, 0, 0}, false});
        CHECK(std::abs(scene.entities[0].position.x - 10.0f) < 0.4f);
        CHECK(std::abs(scene.entities[0].rotation.x) < 0.1f && std::abs(scene.entities[0].rotation.z) < 0.1f);

        Scene jumper;
        jumper.addPlayer({0, 0.5f, 0});
        PhysicsWorld world(jumper);
        float        top = 0.0f;
        for (int i = 0; i < 240; ++i) {
            world.update(jumper, 1.0f / 144.0f, {glm::vec3(0.0f), i == 40 || i == 70});  // no second jump in mid-air
            top = std::max(top, jumper.entities[0].position.y);
        }
        CHECK(std::abs(top - 1.7f) < 0.15f);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    try {
        if (only.empty() || only == "history") testHistory();
        if (only.empty() || only == "obj") testObj();
        if (only.empty() || only == "io") testIo();
        if (only.empty() || only == "physics") testPhysics();
        if (only.empty() || only == "tools") testTools();
        if (only.empty() || only == "mcp") testMcp();
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return 1;
    }
    std::cout << (failures ? "FAILED\n" : "OK\n") << std::flush;  // process shutdown can lose buffered output after networking
    return failures ? 1 : 0;
}
