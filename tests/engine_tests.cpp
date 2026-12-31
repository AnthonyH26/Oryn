// Headless tests for the non-rendering parts of the engine: run with ctest or directly.
// Usage: engine_tests [jobs|memory|history|ecs|cameras|obj|io|physics|tools|mcp|gltf|assets|compression]
#include "assets/Files.h"
#include "assets/Lods.h"
#include "check/SceneCheck.h"
#include "core/Jobs.h"
#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"
#include "scene/Camera.h"
#include "scene/CameraDirector.h"
#include "physics/Placement.h"
#include "scene/History.h"
#include "scene/Materials.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"
#include "scene/WorldTransforms.h"

#include <algorithm>
#include <random>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#ifdef _DEBUG
#include <crtdbg.h>
#endif

#include "check.h"

int failures = 0;

void testGame();  // game_tests.cpp
void testAnimation();
void benchAnimation();  // animation_bench.cpp
void testRecovery();  // recovery_tests.cpp
void testTools();  // agent_tests.cpp
void testBuildingBlocks();
void testGameTests();     // gametest_tests.cpp
void testPrefabs();
void testMaterials();
void testDecals();
void testMcp();
void testGltf();
void testAssets();
void testCompression();
void testProject();
void benchLoading();
void benchTextures();
void benchEditing();
void testMeasuring();  // measure_tests.cpp
void testExamples();   // example_tests.cpp

std::filesystem::path tempDir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / name;
    std::filesystem::create_directories(dir);
    return dir;
}

namespace {


void writeText(const std::filesystem::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }

void testJobs() {
    // Every item once, also when nested and from several threads at once.
    std::vector<std::thread> callers;
    std::atomic<int>         wrong{0};
    for (int c = 0; c < 4; ++c) {
        callers.emplace_back([&] {
            for (int round = 0; round < 50; ++round) {
                std::vector<std::atomic<int>> hits(10007);
                jobs::parallelFor(hits.size(), 1000, [&](size_t begin, size_t end) {
                    if (begin % 1000 || end - begin > 1000) ++wrong;
                    jobs::parallelFor(end - begin, 100, [&](size_t b, size_t e) { for (size_t i = b; i < e; ++i) ++hits[begin + i]; });
                });
                for (const auto& h : hits) if (h != 1) ++wrong;
            }
        });
    }
    for (std::thread& t : callers) t.join();
    CHECK(wrong == 0);
    bool caught = false;
    try {
        jobs::parallelFor(100, 1, [](size_t i, size_t) { if (i == 42) throw std::runtime_error("42"); });
    } catch (const std::runtime_error& e) {
        caught = std::string(e.what()) == "42";
    }
    CHECK(caught);
    CHECK(jobs::threads() == std::max(1, static_cast<int>(std::thread::hardware_concurrency())));

    // Rotations agree with the matrices of the gizmo.
    Transform t;
    t.rotation = {25.0f, -130.0f, 71.0f};
    const glm::mat3 a(t.matrix()), b = glm::mat3_cast(t.orientation());
    for (int i = 0; i < 3; ++i) CHECK(glm::distance(a[i], b[i]) < 1e-4f);

    // Simpler versions stay close to the original.
    MeshData sphere = primitiveMesh(PrimitiveType::Sphere);
    buildLods(sphere);
    CHECK(sphere.lods.size() >= 2);
    size_t before = sphere.indices.size();
    for (const MeshLod& lod : sphere.lods) {
        CHECK(lod.indexCount < before && lod.indexCount % 3 == 0 && lod.parts.size() == 1 && lod.errors[0] < 0.1f);
        before = lod.indexCount;
        for (uint32_t i = 0; i < lod.indexCount; ++i) CHECK(sphere.lodIndices[lod.firstIndex + i] < sphere.vertices.size());
    }
    MeshData cube = primitiveMesh(PrimitiveType::Cube);
    buildLods(cube);
    CHECK(cube.lods.empty() && cube.indices.size() == 36);

    // Leaves don't vanish in the distance: fewer, but larger ones cover about as much.
    MeshData     tree;
    std::mt19937 random(7);
    const auto   within = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); };
    for (uint32_t i = 0; i < 2000; ++i) {
        const glm::vec3 at(within(-0.45f, 0.45f), within(-0.45f, 0.45f), within(-0.45f, 0.45f)), along = glm::normalize(glm::vec3(within(-1, 1), within(-1, 1), 1.1f)) * 0.02f, across = glm::normalize(glm::cross(along, glm::vec3(1, 0, 0))) * 0.02f;
        for (const glm::vec3 c : {-along - across, along - across, along + across, across - along}) {
            Vertex v{};
            v.position = at + c;
            v.normal   = glm::normalize(glm::cross(along, across));
            tree.vertices.push_back(v);
        }
        for (const uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) tree.indices.push_back(i * 4 + k);
    }
    const auto area = [](const MeshData& m, const uint32_t* indices, size_t count) {
        double sum = 0.0;
        for (size_t i = 0; i + 2 < count; i += 3) sum += 0.5 * glm::length(glm::cross(m.vertices[indices[i + 1]].position - m.vertices[indices[i]].position, m.vertices[indices[i + 2]].position - m.vertices[indices[i]].position));
        return sum;
    };
    buildLods(tree);
    CHECK(tree.lods.size() == kMaxLods - 1 && tree.indices.size() == 12000);
    const double all = area(tree, tree.indices.data(), tree.indices.size());
    before           = tree.indices.size();
    for (const MeshLod& lod : tree.lods) {
        CHECK(lod.indexCount < before / 2 && lod.errors[0] > 0.0f);
        before             = lod.indexCount;
        const double share = area(tree, tree.lodIndices.data() + lod.firstIndex, lod.indexCount) / all;
        CHECK(share > 0.4 && share < 1.3);
        for (uint32_t i = 0; i < lod.indexCount; ++i) CHECK(tree.lodIndices[lod.firstIndex + i] < tree.vertices.size());
    }
    for (const Vertex& v : tree.vertices) CHECK(glm::all(glm::lessThanEqual(glm::abs(v.position), glm::vec3(0.51f))));

    // What is closed, so that the backs of its triangles needn't be drawn. The first is the whole mesh.
    const auto closed = [](MeshData m) {
        buildLods(m);
        CHECK(m.closed.size() == 1 + m.parts.size());
        return m.closed[0] == 1;
    };
    for (int i = 0; i < kPrimitiveCount; ++i) CHECK(closed(primitiveMesh(static_cast<PrimitiveType>(i))) == (static_cast<PrimitiveType>(i) != PrimitiveType::Plane));
    MeshData hole = cube, over = cube, two = cube;
    hole.indices.resize(30);
    for (size_t i = 0; i < 36; i += 3) std::swap(over.indices[i], over.indices[i + 1]);
    CHECK(!closed(hole) && !closed(over));
    // One of two cubes inside out, which the volume of both together wouldn't show.
    for (Vertex v : over.vertices) {
        v.position = v.position * 0.5f + glm::vec3(3.0f, 0.0f, 0.0f);
        two.vertices.push_back(v);
    }
    MeshData fine = two;
    for (size_t i = 0; i < 36; ++i) two.indices.push_back(over.indices[i] + 24), fine.indices.push_back(cube.indices[i] + 24);
    CHECK(cube.vertices.size() == 24 && !closed(two) && closed(fine));
}

// Doing the same things again must not need more memory. Counts exactly in Debug builds.
void testMemory() {
    const auto path = tempDir("memory") / "tri.obj";
    writeText(path, "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    const std::string model = MeshLibrary::toUtf8(path), file = MeshLibrary::toUtf8(tempDir("memory") / "m.scene");
    std::string       message;
    Camera            camera;
    {
        Scene scene;
        scene.addModel(MeshLibrary::load(model, message), {0, 0, 0});
        scene.addPlayer({3, 1, 0});
        for (int i = 0; i < 40; ++i) scene.add(static_cast<PrimitiveType>(i % kPrimitiveCount), {i % 7, 1 + i, i % 5});
        CHECK(saveScene(file, scene.state(), camera, message));
    }
    auto cycle = [&] {
        SceneState state;
        CHECK(loadScene(file, state, camera, message));
        Scene   scene;
        History history;
        scene.load(std::move(state));
        history.reset(scene);
        const SceneSnapshot before = history.current();
        {
            PhysicsWorld world(scene);
            for (int i = 0; i < 30; ++i) world.update(scene, 1.0f / 60.0f, {});
        }
        before.restore(scene, 0);
        for (int i = 0; i < 20; ++i) {
            scene.duplicate(scene.entities()[static_cast<size_t>(i)]);
            history.commit(scene);
        }
        while (history.canUndo()) history.undo(scene);
        CHECK(history.current() == before && before.matches(scene));
        MeshLibrary::releaseUnused({}, {});
    };
    for (int i = 0; i < 3; ++i) cycle();
#ifdef _DEBUG
    _CrtMemState start, end, difference;
    _CrtMemCheckpoint(&start);
    for (int i = 0; i < 5; ++i) cycle();
    _CrtMemCheckpoint(&end);
    _CrtMemDifference(&difference, &start, &end);
    std::cout << "kept after 5 rounds: " << difference.lCounts[_NORMAL_BLOCK] << " blocks, " << difference.lSizes[_NORMAL_BLOCK] << " bytes\n";
    CHECK(end.lCounts[_NORMAL_BLOCK] <= start.lCounts[_NORMAL_BLOCK] + 8);
#endif

    // Undo steps share what has not changed.
    Scene scene;
    for (int i = 0; i < 1000; ++i) scene.add(PrimitiveType::Cube, {i, 0, 0});
    History history;
    history.reset(scene);
    const SceneSnapshot first = history.current();
    scene.transform(scene.entities()[500]).position.y = 5.0f;
    history.commit(scene);
    int shared = 0;
    for (size_t i = 0; i < 1000; ++i) shared += &first.entity(i) == &history.current().entity(i);
    CHECK(shared == 999 && !(first == history.current()));
    scene.duplicate(scene.entities()[10]);  // moves the others
    history.commit(scene);
    CHECK(history.current().size() == 1001 && &history.current().entity(12) == &first.entity(11));

    // Unloaded models come back under the same id.
    const int id = MeshLibrary::load(model, message);
    MeshLibrary::releaseUnused({}, {});
    CHECK(!MeshLibrary::get(id).loaded && MeshLibrary::get(id).data.vertices.empty());
    CHECK(MeshLibrary::load(model, message) == id && MeshLibrary::get(id).loaded && MeshLibrary::get(id).data.vertices.size() == 3);
    MeshLibrary::releaseUnused({id}, {});
    CHECK(MeshLibrary::get(id).loaded);
}

// Several entities at once: choosing, copying, grouping and changing them, and what the undo list says about it.
void testSelection() {
    const auto near3 = [](const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < 1e-3f; };
    using Order = std::vector<entt::entity>;
    Scene              scene;
    History            history;
    const entt::entity a = scene.add(PrimitiveType::Cube, {0, 0.5f, 0}), b = scene.add(PrimitiveType::Cube, {3, 0.5f, 0}), c = scene.add(PrimitiveType::Sphere, {6, 0.5f, 0}), child = scene.addEmpty({3, 2, 0});
    scene.setParent(child, b);
    scene.name(a) = "A", scene.name(b) = "B", scene.name(c) = "C", scene.name(child) = "Child";
    history.reset(scene);
    CHECK(history.count() == 1 && history.place() == 0 && history.at(0).what.empty());

    // The first is the one that everything else works with; whoever sets it selects nothing else.
    scene.selected = a;
    scene.toggleSelected(child);
    scene.toggleSelected(b);
    CHECK(scene.selection() == Order({b, child, a}) && scene.selected == b && scene.isSelected(a) && !scene.isSelected(c) && scene.selectedTops() == Order({a, b}));
    scene.toggleSelected(b);
    CHECK(scene.selection() == Order({child, a}) && scene.selected == child);
    scene.selected = c;
    CHECK(scene.selection() == Order({c}) && !scene.isSelected(a));
    scene.selected = child;  // not the others of before
    CHECK(scene.selection().size() == 1 || scene.isSelected(a));
    const Order both = {a, c};
    scene.select(both);
    const entt::entity gone = scene.add(PrimitiveType::Cone, {0, 0, 9});
    scene.select(Order{a, gone, c});
    scene.remove(gone);
    CHECK(scene.selection() == both);
    scene.select({});
    CHECK(scene.selection().empty() && scene.selected == entt::null && scene.selectedTops().empty());

    // Copies of several refer to each other.
    scene.registry().emplace<Joint>(a).target = scene.id(c);
    scene.registry().emplace<Joint>(c).target = scene.id(b);
    history.commit(scene);
    CHECK(history.at(1).what == "Added joint to 2 objects" && !history.at(1).agent);
    const Order copies = scene.duplicate(both);
    CHECK(copies.size() == 2 && scene.selection() == copies && scene.find<Joint>(copies[0])->target == scene.id(copies[1]) && scene.find<Joint>(copies[1])->target == scene.id(b));
    CHECK(near3(scene.world(copies[1]).position, {7, 0.5f, 0}) && scene.entities()[1] == copies[0]);
    history.commit(scene);
    CHECK(history.at(2).what == "Added 2 objects");
    for (const entt::entity e : copies) scene.remove(e);
    history.commit(scene, true);
    CHECK(history.at(3).what == "Deleted 2 objects" && history.at(3).agent && history.count() == 4);

    // The same change to others: only what has changed, and only where it makes sense.
    scene.find<Surface>(a)->color = {1, 0, 0}, scene.find<Surface>(b)->color = {0, 1, 0};
    scene.find<Surface>(b)->roughness = 0.1f;
    history.commit(scene);
    CHECK(history.at(4).what == "Changed material of 2 objects");
    EntityData before = scene.data(a);
    scene.find<Surface>(a)->color.z = 0.5f;
    scene.find<Surface>(a)->roughness = 0.9f;
    scene.transform(a).position.y = 4.0f;
    scene.name(a) = "Other";
    const Order others = {b, c, child};
    CHECK(editing::spread(scene, before, scene.data(a), others) == 3);
    CHECK(near3(scene.find<Surface>(b)->color, {0, 1, 0.5f}) && scene.find<Surface>(b)->roughness == 0.9f && near3(scene.transform(b).position, {3, 4, 0}) && scene.name(b) == "B");
    CHECK(!scene.has<Surface>(child) && scene.transform(child).position.y == 4.0f && scene.parent(child) == b && scene.find<Joint>(c)->target == scene.id(b));
    before = scene.data(a);
    scene.registry().emplace<Light>(a).range = 7.0f;
    scene.registry().remove<Surface>(a);
    CHECK(editing::spread(scene, before, scene.data(a), others) == 3 && scene.find<Light>(child)->range == 7.0f && !scene.has<Surface>(c) && scene.has<MeshRenderer>(c));
    before = scene.data(a);
    scene.find<Light>(a)->shadows = !scene.find<Light>(a)->shadows;
    scene.find<Light>(c)->range   = 2.0f;
    CHECK(editing::spread(scene, before, scene.data(a), others) == 3 && scene.find<Light>(c)->shadows == scene.find<Light>(a)->shadows && scene.find<Light>(c)->range == 2.0f);
    CHECK(editing::spread(scene, scene.data(a), scene.data(a), others) == 0);
    history.commit(scene);

    // Back and forth over several steps at once, with what was selected.
    const EntityId idA = scene.id(a), idC = scene.id(c);
    scene.select(Order{c, a});
    history.commit(scene);
    history.go(scene, 1);
    CHECK(history.place() == 1 && history.count() == 6 && scene.entities().size() == 4 && scene.name(scene.findById(idA)) == "A" && history.canRedo());
    history.go(scene, 5);
    CHECK(scene.selectedIds() == std::vector<EntityId>({idC, idA}) && scene.name(scene.findById(idA)) == "Other" && !history.canRedo());
    history.go(scene, 77);
    CHECK(history.place() == 5);
    const auto said = [&](const std::function<void()>& change) {
        change();
        history.commit(scene);
        return history.at(history.place()).what;
    };
    const auto id = [&] { return scene.findById(idA); };
    CHECK(said([&] { scene.transform(id()).position.x += 1.0f; }) == "Moved Other");
    CHECK(said([&] { scene.transform(id()).rotation.x += 1.0f; }) == "Turned Other");
    CHECK(said([&] { scene.name(id()) = "New"; }) == "Renamed Other to New");
    CHECK(said([&] { scene.environment.fog = 0.5f; }) == "Changed the environment");
    CHECK(said([&] { scene.setParent(id(), scene.findById(idC)); }) == "Moved New in the hierarchy");
    CHECK(said([&] { scene.registry().emplace<Hidden>(id()); }) == "Hid New");
    CHECK(said([&] { scene.remove(scene.findById(idC)); }) == "Deleted C");  // and what was beneath it
}

// The clipboard, also for another scene, groups, hiding, and sides that are level.
void testEditing() {
    const auto near3 = [](const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < 1e-3f; };
    using Order = std::vector<entt::entity>;
    Scene              scene;
    const entt::entity lamp = scene.addLight({0, 3, 0}), post = scene.add(PrimitiveType::Cylinder, {2, 1, 0}), knob = scene.add(PrimitiveType::Sphere, {2, 2.5f, 0});
    scene.name(lamp) = "Lamp", scene.name(post) = "Post", scene.name(knob) = "Knob";
    scene.setParent(knob, post);
    scene.registry().emplace<Joint>(post).target = scene.id(knob);
    scene.registry().emplace<Joint>(knob).target = scene.id(lamp);
    scene.registry().emplace<Locked>(knob);
    std::string           problem;
    const editing::Copied copied = editing::copy(scene, Order{post});
    CHECK(copied.entities.size() == 2 && copied.others.size() == 1 && copied.others.begin()->second == "Lamp");
    const auto read = editing::fromText(editing::toText(copied), problem);
    CHECK(read && problem.empty() && read->entities.size() == 2 && read->others == copied.others);
    if (!read) return;
    CHECK(!editing::fromText("some text", problem) && !editing::fromText("{\"oryn\": 3}", problem) && !editing::fromText("{\"oryn\": \"entities\", \"entities\": 5}", problem));

    // In the same scene, beside what is there, and still tied to the lamp.
    Order made = editing::paste(scene, *read);
    CHECK(made.size() == 1 && scene.selected == made[0] && near3(scene.world(made[0]).position, {3, 1, 0}) && scene.subtree(made[0]).size() == 2 && scene.name(made[0]) != "Post");
    const entt::entity part = scene.subtree(made[0])[1];
    CHECK(near3(scene.world(part).position, {3, 2.5f, 0}) && scene.find<Joint>(part)->target == scene.id(lamp) && scene.find<Joint>(made[0])->target == scene.id(part) && !scene.has<Locked>(part));
    // Elsewhere, where it was, without what isn't there. The names are free.
    Scene other;
    other.add(PrimitiveType::Cube, {9, 0, 0});
    const entt::entity place = other.addEmpty({5, 0, 0});
    other.transform(place).rotation.y = 90.0f;
    made = editing::paste(other, *read, place);
    CHECK(made.size() == 1 && other.name(made[0]) == "Post" && other.parent(made[0]) == place && near3(other.world(made[0]).position, {2, 1, 0}));
    CHECK(other.find<Joint>(other.subtree(made[0])[1])->target == 0 && other.find<Joint>(made[0])->target == other.id(other.subtree(made[0])[1]));

    // A copy of something beneath another keeps its place in the world.
    const editing::Copied inner = editing::copy(scene, Order{knob});
    CHECK(inner.entities.size() == 1 && inner.entities[0].parent == 0 && near3(inner.entities[0].transform.position, {2, 2.5f, 0}));

    // Groups stand in the middle, on the ground of what is in them.
    Scene              third;
    const entt::entity x = third.add(PrimitiveType::Cube, {0, 0.5f, 0}), y = third.add(PrimitiveType::Cube, {4, 0.5f, 0}), z = third.add(PrimitiveType::Cube, {8, 0.5f, 0});
    const entt::entity group = editing::group(third, Order{x, y});
    CHECK(third.selected == group && third.entities() == Order({group, x, y, z}) && near3(third.world(group).position, {2, 0, 0}) && near3(third.world(y).position, {4, 0.5f, 0}));
    const entt::entity within = editing::group(third, Order{y});
    CHECK(third.parent(within) == group && third.parent(y) == within && near3(third.world(y).position, {4, 0.5f, 0}) && editing::group(third, {}) == entt::null);

    // Hidden goes for everything beneath, and is in files.
    third.registry().emplace<Hidden>(group);
    CHECK(third.hidden(y) && third.hidden(group) && !third.hidden(z));
    SceneState state;
    SceneJson::json j = SceneJson::toJson(third.state(), {});
    SceneJson::read(j, state, {}, problem);
    CHECK(state == third.state());

    // Sides and middles that are nearly level.
    const std::vector<WorldBox> boxes = {{{0, 0, 0}, {2, 1, 2}}, {{10, 0, 0}, {12, 3, 2}}};
    const auto                  level = editing::lineUp({{2.05f, 0.96f, 5}, {3.05f, 1.96f, 6}}, boxes, {true, true, false}, 0.1f);
    CHECK(near3(level.by, {-0.05f, 0.04f, 0}) && level.guides.size() == 2 && level.guides[0].axis == 0 && level.guides[0].at == 2.0f);
    CHECK(editing::lineUp({{5, 5, 5}, {6, 6, 6}}, boxes, {true, true, true}, 0.1f).guides.empty());
    CHECK(near3(editing::lineUp({{0.52f, 1, 0.5f}, {1.5f, 2, 1.5f}}, boxes, {true, false, false}, 0.1f).by, {-0.01f, 0, 0}));  // the middle
}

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

// However entities come, go and move, each is found where it is.
void testOrder() {
    Scene    scene;
    uint32_t random = 7;
    const auto any  = [&](size_t n) { return (random = random * 1664525u + 1013904223u) / 65536u % n; };
    const auto pick = [&] { return scene.entities().empty() ? entt::entity{entt::null} : scene.entities()[any(scene.entities().size())]; };
    for (int i = 0; i < 1500; ++i) {
        const entt::entity e = pick();
        switch (scene.entities().size() < 40 ? 0 : any(6)) {
            case 0: scene.add(PrimitiveType::Cube, glm::vec3(0.0f)); break;
            case 1: {  // several at once, in any order, but none beneath another
                std::vector<entt::entity> tops{e};
                const auto                within = [&](entt::entity x, entt::entity top) { return std::ranges::find(scene.subtree(top), x) != scene.subtree(top).end(); };
                for (int k = 0; k < 3; ++k) {
                    const entt::entity x = pick();
                    if (scene.subtree(x).size() < 10 && std::ranges::none_of(tops, [&](entt::entity t) { return within(x, t) || within(t, x); })) tops.push_back(x);
                }
                std::vector<size_t> sizes;
                for (const entt::entity x : tops) sizes.push_back(scene.subtree(x).size());
                const auto made = scene.duplicate(tops);
                CHECK(made.size() == tops.size());
                for (size_t k = 0; k < tops.size(); ++k) {
                    CHECK(scene.parent(made[k]) == scene.parent(tops[k]) && scene.subtree(made[k]).size() == sizes[k] && scene.subtree(made[k]).data() > scene.subtree(tops[k]).data());
                }
                break;
            }
            case 2: scene.setParent(e, pick()); break;
            case 3: scene.setParent(e, entt::null, scene.parent(e) == entt::null ? pick() : entt::entity{entt::null}); break;
            case 4: if (scene.subtree(e).size() < 10) scene.remove(e); break;
            default: if (scene.subtree(e).size() < 10) scene.removeChildren(e); break;
        }
        if (i % 10) continue;
        const auto& all = scene.entities();
        for (size_t at = 0; at < all.size(); ++at) {
            size_t end = at + 1;
            while (end < all.size() && scene.depth(all[end]) > scene.depth(all[at])) ++end;
            const auto found = scene.subtree(all[at]);
            CHECK(found.data() == all.data() + at && found.size() == end - at && scene.hasChildren(all[at]) == (end - at > 1));
        }
    }
    const entt::entity gone = pick();
    scene.remove(gone);
    CHECK(scene.subtree(gone).empty() && scene.subtree(entt::null).empty() && !scene.hasChildren(gone));
}

void testHierarchy() {
    auto near3 = [](const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < 1e-3f; };
    using Order = std::vector<entt::entity>;
    Scene              scene;
    const entt::entity a = scene.addEmpty({1, 2, 3}), b = scene.add(PrimitiveType::Cube, {4, 0, 0}), c = scene.add(PrimitiveType::Cube, {0, 0, 5}), d = scene.addEmpty({9, 9, 9});
    auto same = [&](entt::entity e, const WorldTransform& w) {
        const WorldTransform now = scene.world(e);
        return near3(now.position, w.position) && near3(now.scale, w.scale) && std::abs(glm::dot(now.rotation, w.rotation)) > 0.99999f;
    };
    scene.transform(a).rotation = {0, 90, 0};
    scene.transform(a).scale    = {2, 3, 4};
    scene.transform(b).rotation = {20, 30, 40};

    // Reparenting keeps the place in the world, also below a turned and unevenly scaled parent; the order follows.
    const WorldTransform wasB = scene.world(b), wasC = scene.world(c);
    CHECK(scene.setParent(b, a) && scene.setParent(c, b) && same(b, wasB) && same(c, wasC));
    CHECK(scene.entities() == Order({a, b, c, d}) && scene.depth(c) == 2 && scene.parent(c) == b && scene.subtree(a).size() == 3);
    // Never beneath itself, nor in front of someone else's child.
    CHECK(!scene.setParent(a, c) && !scene.setParent(a, a) && !scene.setParent(d, a, c) && !scene.setParent(entt::null, a));
    // Children follow in position, rotation and scale.
    scene.transform(b) = {{1, 0, 0}, {0, 0, 0}, {1, 1, 1}};
    CHECK(near3(scene.world(b).position, {1, 2, 1}) && near3(scene.world(b).scale, {2, 3, 4}));
    scene.transform(a).position.y = 12.0f;
    CHECK(near3(scene.world(b).position, {1, 12, 1}));
    CHECK(glm::length(glm::vec3(scene.world(b).matrix() * glm::vec4(0, 0, 0, 1)) - scene.world(b).position) < 1e-4f);
    scene.setWorld(c, {{7, 7, 7}, glm::quat(1, 0, 0, 0), {0.02f, 1, 1}});
    CHECK(same(c, {{7, 7, 7}, glm::quat(1, 0, 0, 0), {0.02f, 1, 1}}));

    // The transforms for the renderer are the same.
    WorldTransforms all;
    auto            agrees = [&] {
        all.update(scene);
        return std::all_of(scene.entities().begin(), scene.entities().end(), [&](entt::entity e) { return same(e, all[e]); });
    };
    CHECK(agrees());
    // Moving whole branches, in both directions and to a place among siblings.
    CHECK(scene.setParent(b, entt::null, a) && scene.entities() == Order({b, c, a, d}) && scene.depth(c) == 1 && agrees());
    CHECK(scene.setParent(b, d) && scene.entities() == Order({a, d, b, c}) && scene.depth(c) == 2 && agrees());
    CHECK(scene.setParent(a, d, b) && scene.entities() == Order({d, a, b, c}) && scene.setParent(a, d) && scene.entities() == Order({d, b, c, a}));
    CHECK(agrees());

    // Undo, snapshots and comparisons know the parents.
    History history;
    history.reset(scene);
    const SceneState state = scene.state();
    const EntityId   idB = scene.id(b), idC = scene.id(c), idD = scene.id(d);
    scene.setParent(b, entt::null);
    CHECK(!scene.matches(state));
    history.commit(scene);
    history.undo(scene);
    CHECK(scene.matches(state) && scene.parent(scene.findById(idB)) == scene.findById(idD) && agrees());
    history.redo(scene);
    CHECK(scene.parent(scene.findById(idB)) == entt::null && scene.parent(scene.findById(idC)) == scene.findById(idB));
    history.undo(scene);

    // A copy has its own children, with unique names, and what refers to something in it is copied, too.
    scene.registry().emplace<GameCamera>(scene.findById(idB)).target = idC;
    const size_t       before = scene.entities().size();
    const auto         from   = scene.world(scene.findById(idB)).position;
    const entt::entity copy   = scene.duplicate(scene.findById(idB));
    CHECK(scene.entities().size() == before + 2 && scene.parent(copy) == scene.findById(idD) && scene.selected == copy && scene.subtree(copy).size() == 2);
    CHECK(near3(scene.world(copy).position, from + glm::vec3(1, 0, 0)) && scene.find<GameCamera>(copy)->target == scene.id(scene.subtree(copy)[1]));
    CHECK(scene.name(scene.subtree(copy)[1]) != scene.name(copy) && scene.name(scene.subtree(copy)[1]) != scene.name(scene.findById(idC)) && agrees());

    // Removing includes the children, and the selection.
    scene.selected = scene.findById(idC);
    scene.remove(scene.findById(idD));
    CHECK(scene.entities().empty() && scene.selected == entt::null && scene.findById(idC) == entt::null);

    // Files: parents after their children, unknown parents and circles.
    SceneState odd;
    for (const auto& [id, parent] : {std::pair<EntityId, EntityId>{5, 9}, {9, 0}, {6, 5}, {7, 77}, {20, 21}, {21, 20}, {30, 30}}) {
        EntityData& e = odd.entities.emplace_back();
        e.id = id, e.parent = parent, e.name = std::to_string(id), e.transform.position = {1, 0, 0};
    }
    scene.load(odd);
    auto named = [&](const char* n) { for (const entt::entity e : scene.entities()) if (scene.name(e) == n) return e; return entt::entity{entt::null}; };
    CHECK(scene.entities().size() == 7 && scene.parent(named("6")) == named("5") && scene.parent(named("5")) == named("9") && near3(scene.world(named("6")).position, {3, 0, 0}));
    CHECK(scene.parent(named("7")) == entt::null && scene.parent(named("20")) == entt::null && scene.parent(named("21")) == named("20") && scene.parent(named("30")) == entt::null);
    CHECK(agrees());

    // Saving and loading, with a child so small beneath a large parent that its own scale is tiny.
    const auto  path = MeshLibrary::toUtf8(tempDir("hierarchy") / "h.scene");
    std::string message;
    Camera      camera;
    scene.transform(named("9")).scale = glm::vec3(900.0f);
    scene.setWorld(named("5"), {{1, 2, 3}, glm::quat(1, 0, 0, 0), glm::vec3(0.5f)});
    SceneState loaded;
    CHECK(saveScene(path, scene.state(), camera, message) && loadScene(path, loaded, camera, message));
    const auto place = scene.world(named("6"));
    scene.load(loaded);
    CHECK(near3(scene.world(named("6")).position, place.position) && near3(scene.world(named("5")).scale, glm::vec3(0.5f)) && scene.depth(named("6")) == 2);

    // A long chain with uneven scales.
    Scene        chain;
    entt::entity end = chain.addEmpty({0, 0, 0});
    for (int i = 0; i < 100; ++i) {
        const entt::entity next = chain.addEmpty({0, 0, 0});
        chain.setParent(next, end, entt::null, false);
        chain.transform(next) = {{0.1f, 0.2f, 0}, {5, 10, 15}, i % 2 ? glm::vec3(1.25f, 0.8f, 1) : glm::vec3(0.8f, 1.25f, 1)};
        end                   = next;
    }
    WorldTransforms ofChain;
    ofChain.update(chain);
    CHECK(chain.depth(end) == 100 && glm::distance(ofChain[end].position, chain.world(end).position) < 1e-3f);

    // Random moves keep the order and the depths right.
    Scene    big;
    uint32_t seed = 7;
    auto     random = [&](size_t n) { seed = seed * 1664525u + 1013904223u; return static_cast<size_t>(seed >> 8) % n; };
    for (int i = 0; i < 300; ++i) big.addEmpty({float(i), 0, 0});
    bool right = true;
    for (int i = 0; i < 3000; ++i) {
        const entt::entity e = big.entities()[random(300)], p = random(5) ? big.entities()[random(300)] : entt::entity{entt::null};
        const bool         loop  = big.isWithin(p, e);
        entt::entity       front = entt::null;
        if (const entt::entity x = big.entities()[random(300)]; x != e && big.parent(x) == p) front = x;
        right &= big.setParent(e, p, front, false) != loop;
        Order open;  // the ancestors of the current one
        for (const entt::entity x : big.entities()) {
            while (!open.empty() && open.back() != big.parent(x)) open.pop_back();
            right &= (open.empty() ? entt::entity{entt::null} : open.back()) == big.parent(x) && big.depth(x) == static_cast<int>(open.size());
            open.push_back(x);
        }
    }
    CHECK(right);
}

void testEditorCamera() {
    auto   near = [](const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < 1e-3f; };
    Camera c;
    c.yaw = c.pitch = 0.0f, c.target = {0, 1, 0}, c.distance = 5.0f;
    CHECK(near(c.position(), {0, 1, 5}));
    c.look(100, 0);  // to the right, without moving
    CHECK(near(c.position(), {0, 1, 5}) && c.target.x > 1.0f && std::abs(c.distance - 5.0f) < 1e-4f);
    c.look(0, 100000);  // down, but not over
    CHECK(near(c.position(), {0, 1, 5}) && c.target.y < -3.9f && c.pitch < glm::radians(89.1f));
    c.yaw = c.pitch = 0.0f, c.target = {0, 1, 0};
    c.fly({2, 3, 4});
    CHECK(near(c.position(), {2, 4, 1}));
    c.yaw = glm::radians(90.0f), c.pitch = glm::radians(30.0f);  // looks along -X, down
    const glm::vec3 from = c.position();
    c.fly({1, 0, 0});
    CHECK(near(c.position(), from + glm::vec3(0, 0, -1)));
    c.fly({0, 0, 2});
    CHECK(near(c.position(), from + glm::vec3(-std::sqrt(3.0f), -1, -1)));
    c.moveTo({7, 8, 9});
    CHECK(near(c.position(), {7, 8, 9}) && std::abs(glm::degrees(c.yaw) - 90.0f) < 1e-3f);
    c.lookFrom({3, 4, 0}, {0, 0, 0});
    CHECK(near(c.position(), {3, 4, 0}) && near(c.target, {0, 0, 0}) && std::abs(c.distance - 5.0f) < 1e-3f);
    c.lookFrom({0, 10, 0}, {0, 0, 0});  // straight down
    CHECK(near(c.position(), {0, 10, 0}) && glm::length(c.target) < 0.2f);
    c.lookFrom({0, 0, 900}, {0, 0, 0});  // farther than the target can be
    CHECK(near(c.position(), {0, 0, 900}) && c.distance == 200.0f && std::abs(c.yaw) < 1e-4f);
}

// Without perspective, and cameras that draw into a picture.
void testCameraPictures() {
    Camera c;
    c.orthographic = 8.0f;
    const glm::vec2 size(400, 200);
    const Ray       middle = c.screenRay(size * 0.5f, size), corner = c.screenRay({0, 0}, size);
    CHECK(glm::distance(middle.direction, corner.direction) < 1e-4f);
    const glm::vec3 across = corner.origin - middle.origin;
    CHECK(std::abs(glm::length(across) - std::sqrt(64.0f + 16.0f)) < 1e-2f);  // 16 m wide, 8 m high
    c.frame = {0.25f, 0.0f, 0.5f, 1.0f};  // a part of the window: as high as before
    CHECK(std::abs(glm::distance(c.screenRay({200, 0}, size).origin, c.screenRay({200, 200}, size).origin) - 8.0f) < 1e-2f);

    Scene              scene;
    const entt::entity shown = scene.addCamera(GameCamera::Mode::Fixed, {});
    Transform          above;
    above.position = {0, 20, 0};
    above.rotation = {-90, 0, 0};
    const entt::entity map = scene.addCamera(GameCamera::Mode::Fixed, above);
    GameCamera&        g   = *scene.find<GameCamera>(map);
    g.startTime = 0.5f, g.orthographic = 30.0f, g.picture = "map", g.pictureWidth = 256, g.pictureRate = 15.0f;
    CameraDirector d;
    Camera         view;
    d.start(scene, view);
    for (int i = 0; i < 60; ++i) d.update(scene, 1.0f / 60.0f, view);
    CHECK(d.active() == scene.id(shown) && view.orthographic == 0.0f);  // it does not take over
    d.use(scene.id(map), 0.0f);
    d.update(scene, 1.0f / 60.0f, view);
    CHECK(d.active() == scene.id(map) && view.orthographic == 30.0f);  // unless it is chosen
    d.use(scene.id(shown), 0.0f);
    d.update(scene, 1.0f / 60.0f, view);
    CHECK(view.orthographic == 0.0f);

    // Its picture is used like a file, but isn't one.
    const auto        dir = tempDir("cameras");
    std::string       error, warning;
    const entt::entity screen = scene.add(PrimitiveType::Plane, {});
    CHECK(assignTexture(*scene.find<Surface>(screen), TextureSlot::Color, "camera:map", error) && assignTexture(*scene.find<Surface>(screen), TextureSlot::Emissive, "camera:map", error));
    CHECK(scene.find<Surface>(screen)->colorMap.path == "camera:map" && scene.find<Surface>(screen)->colorMap.id == TextureLibrary::cameraPicture("map") && TextureLibrary::cameraPicture("map") >= 0);
    CHECK(TextureLibrary::cameraPicture("other") == -1 && files::normalized("camera:map") == "camera:map");
    SceneJson::json j = SceneJson::toJson(scene.data(screen), dir);
    CHECK(j["material"]["colorMap"] == "camera:map");
    EntityData read;
    SceneJson::read(j, read, dir, warning);
    CHECK(warning.empty() && read.get<Surface>() == *scene.find<Surface>(screen));
    j       = {{"entities", {j}}};
    int any = 0;
    SceneJson::forEachFile(j, [&](SceneJson::FileUse, SceneJson::json&, SceneJson::json&) { ++any; });
    CHECK(any == 0);
    j = SceneJson::toJson(scene.data(map), dir);
    EntityData camera;
    SceneJson::read(j, camera, dir, warning);
    CHECK(warning.empty() && camera.get<GameCamera>() == *scene.find<GameCamera>(map));

    // One without a camera is found.
    const auto findings = [&] { return std::ranges::count_if(check::scene(scene), [](const auto& f) { return f.kind == "camera" && f.text.find("camera:") != std::string::npos; }); };
    CHECK(findings() == 0);
    scene.find<GameCamera>(map)->picture = "plan";
    CHECK(findings() == 1);
}

// The size of lights in files: old ones have none.
void testLightSize() {
    std::string warning;
    Scene       scene;
    scene.startNew();
    CHECK(scene.find<Light>(scene.sun())->size == 1.0f && Light{}.size == 0.0f);
    EntityData read;
    SceneJson::read({{"light", {{"type", "directional"}}}}, read, {}, warning);
    CHECK(read.get<Light>()->size == 0.0f);
    SceneJson::read({{"light", {{"size", 0.4f}}}}, read, {}, warning);
    CHECK(read.get<Light>()->size == 0.4f && SceneJson::component(scene, scene.sun(), "light", {})["size"] == 1.0f && warning.empty());
}

// Whether a mesh casts shadows: only in files if it doesn't, but always there for scripts and agents.
void testMeshShadows() {
    Scene       scene;
    std::string warning;
    const auto  e = scene.add(PrimitiveType::Cube, {});
    CHECK(!SceneJson::toJson(scene.data(e), {})["mesh"].contains("shadows") && SceneJson::component(scene, e, "mesh", {})["shadows"] == true);
    scene.find<MeshRenderer>(e)->shadows = false;
    scene.find<MeshRenderer>(e)->setShape(PrimitiveType::Cube);  // which keeps it
    const auto j = SceneJson::toJson(scene.data(e), {});
    CHECK(j["mesh"]["shadows"] == false && j["mesh"]["shape"] == "Cube");
    EntityData read;
    SceneJson::read(j, read, {}, warning);
    CHECK(warning.empty());
    CHECK(!read.get<MeshRenderer>()->shadows);
}

// Stairs lift a body in jerks. Its eyes rise evenly, end where they belong, and don't glide when it is put somewhere else.
void testEyesOnStairs() {
    Scene              scene;
    Camera             camera;
    const entt::entity player = scene.addPlayer({0, 1, 0});
    scene.addCamera(GameCamera::Mode::FirstPerson, {});
    CameraDirector     d;
    CameraSurroundings around;
    around.grounded = [](entt::entity) { return true; };
    d.start(scene, camera);
    const auto step = [&] { d.update(scene, 1.0f / 60.0f, camera, around); return camera.position().y; };
    float      last = step(), fastest = 0.0f;
    const float above = last - 1.0f;
    for (int i = 0; i < 120; ++i) {
        if (i % 6 == 0) scene.transform(player).position.y += 0.18f;
        const float now = step();
        CHECK(now >= last - 1e-4f);
        if (i > 30) fastest = std::max(fastest, now - last);
        last = now;
    }
    CHECK(fastest < 0.045f);  // 0.03 would be perfectly even, 0.18 not at all
    for (int i = 0; i < 60; ++i) last = step();
    CHECK(std::abs(last - above - scene.transform(player).position.y) < 1e-3f);
    scene.transform(player).position.y += 5.0f;
    CHECK(std::abs(step() - above - scene.transform(player).position.y) < 1e-3f);
}

// A third-person view that is locked on to something turns to it, the short way, and stays there.
void testCameraFocus() {
    Scene              scene;
    Camera             camera;
    const entt::entity player = scene.addPlayer({0, 1, 0}), view = scene.addCamera(GameCamera::Mode::ThirdPerson, {});
    const entt::entity enemy  = scene.add(PrimitiveType::Cube, {6, 1, 0});
    CameraDirector     d;
    d.start(scene, camera);
    const auto run     = [&](float seconds) { for (float t = 0.0f; t < seconds; t += 1.0f / 60.0f) d.update(scene, 1.0f / 60.0f, camera); };
    const auto towards = [&](entt::entity e) {
        const glm::vec3 to = scene.world(e).position - camera.position(), look = camera.target - camera.position();
        return glm::dot(glm::normalize(glm::vec2(to.x, to.z)), glm::normalize(glm::vec2(look.x, look.z)));
    };
    run(1.0f);
    const float before = camera.yaw;
    run(1.0f);
    CHECK(camera.yaw == before);
    scene.find<GameCamera>(view)->focus = scene.id(enemy);
    run(1.5f);
    CHECK(towards(enemy) > 0.999f && camera.position().x < scene.world(player).position.x);  // from behind the player
    scene.transform(enemy).position = {-6, 1, 1};
    camera.yaw += 20.0f * glm::pi<float>();  // many turns later
    const float turned = camera.yaw;
    run(1.5f);
    CHECK(towards(enemy) > 0.999f && std::abs(camera.yaw - turned) < 3.3f);
    scene.transform(enemy).position = {-0.8f, 0.5f, 0};  // very near: the view doesn't tip over
    run(1.5f);
    CHECK(camera.pitch > 0.0f && camera.pitch < glm::radians(35.0f));
    scene.remove(enemy);  // it is dead
    const float last = camera.yaw;
    run(0.5f);
    CHECK(camera.yaw == last);
}

// Glass, water and mirrors in files.
void testClearMaterials() {
    const auto  dir = tempDir("clear");
    Scene       scene;
    std::string warning;
    const auto  e = scene.add(PrimitiveType::Cube, {});
    Surface&    s = *scene.find<Surface>(e);
    CHECK(!s.clear());
    auto j = SceneJson::toJson(scene.data(e), dir)["material"];
    for (const char* key : {"mirror", "opacity", "refraction", "clarity", "waves", "pattern", "patternColor", "patternSize", "scatter", "scatterColor"}) CHECK(!j.contains(key));  // files without them stay as they are
    s.opacity = 0.2f, s.refraction = 1.5f, s.clarity = 3.0f, s.waves = 0.3f, s.mirror = true;
    s.pattern = Surface::Pattern::Veins, s.patternColor = {1.0f, 0.0f, 0.5f}, s.patternSize = 0.5f, s.patternUpward = 1.0f, s.scatter = 0.5f, s.scatterDepth = 0.125f;
    CHECK(s.clear() && s.special() && !Surface{}.special());
    EntityData read;
    SceneJson::read(SceneJson::toJson(scene.data(e), dir), read, dir, warning);
    CHECK(warning.empty() && read.get<Surface>() == s);
    s.imported = true;
    CHECK(!s.clear());  // the model has its own
    s.imported = false;
    s.opacity = 1.0f, s.clarity = 0.0f;
    CHECK(s.clear());
    s.refraction = 1.0f;
    CHECK(!s.clear());
    SceneJson::read({{"material", {{"opacity", -3}, {"refraction", 0.2f}, {"clarity", -1}, {"waves", 9}, {"patternAmount", 4}, {"patternSize", 0}, {"patternHeight", -7}}}}, read, dir, warning);
    const Surface& limited = *read.get<Surface>();
    CHECK(limited.opacity == 0.0f && limited.refraction == 1.0f && limited.clarity == 0.0f && limited.waves == 1.0f);
    CHECK(limited.patternAmount == 1.0f && limited.patternSize > 0.0f && limited.patternHeight == -1.0f);

    // An entity can differ from its file, also back to what is usual.
    s = {};
    s.opacity = 0.2f, s.mirror = true, s.pattern = Surface::Pattern::Patches;
    const std::string file = files::toUtf8(dir / "glass.material");
    CHECK(materials::save(scene, file, s, warning) && materials::use(s, file, warning) && s.mirror && s.opacity == 0.2f);
    CHECK(SceneJson::toJson(scene.data(e), dir)["material"].size() == 1);
    s.opacity = 1.0f, s.mirror = false;
    SceneJson::read(SceneJson::toJson(scene.data(e), dir), read, dir, warning);
    CHECK(read.get<Surface>()->opacity == 1.0f && !read.get<Surface>()->mirror && !read.get<Surface>()->file.empty());

    // Only flat things can be mirrors.
    s = {};
    s.mirror = true;
    const auto findings = [&] { return std::ranges::count_if(check::scene(scene), [](const auto& f) { return f.text.find("mirror") != std::string::npos; }); };
    CHECK(findings() == 1);
    scene.transform(e).scale = {2.0f, 2.0f, 0.1f};
    CHECK(findings() == 0);
}

void testCameras() {
    testEditorCamera();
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
    testCameraPictures();
    testClearMaterials();
    testMeshShadows();
    testEyesOnStairs();
    testCameraFocus();
    testLightSize();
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
    CHECK(!message.empty() && loaded.entities.size() == 2 && loaded.entities[1].get<MeshRenderer>()->modelId == -1);
    CHECK(!saveScene(MeshLibrary::toUtf8(dir / "no/such/dir/x.scene"), scene.state(), camera, message));

    // Before version 6, the sun was a part of the environment.
    writeText(dir / "v5.scene", R"({"version": 5, "environment": {"sunAzimuth": 120, "sunElevation": 35, "sunColor": [1, 0.5, 0.2], "sunIntensity": 0.4, "ambient": 0.3, "shadows": false},
        "entities": [{"id": 1, "name": "Second", "light": {"type": "directional", "intensity": 2}}]})");
    CHECK(loadScene(MeshLibrary::toUtf8(dir / "v5.scene"), loaded, loadedCamera, message) && message.empty() && loaded.entities.size() == 2);
    {
        Scene old;
        old.load(loaded);
        const std::string  again = MeshLibrary::toUtf8(dir / "again.scene");
        const entt::entity sun   = old.sun();
        CHECK(sun != entt::null && old.name(sun) == "Sun" && old.skyLight() == 0.3f);
        const Light& light = *old.find<Light>(sun);
        CHECK(light.intensity == 0.4f && light.color == glm::vec3(1, 0.5f, 0.2f) && !light.shadows);
        const float     a = glm::radians(120.0f), h = glm::radians(35.0f);  // the direction is that of the old formula
        const glm::vec3 toSun(std::cos(h) * std::sin(a), std::sin(h), std::cos(h) * std::cos(a));
        CHECK(glm::distance(-old.world(sun).forward(), toSun) < 1e-5f);

        // Saving keeps it, and a scene that was saved without a light stays dark.
        CHECK(saveScene(again, old.state(), camera, message) && loadScene(again, loaded, loadedCamera, message) && sameContent(loaded, old.state()));
        while (old.sun() != entt::null) old.remove(old.sun());
        CHECK(old.skyLight() == 0.0f);
        CHECK(saveScene(again, old.state(), camera, message) && loadScene(again, loaded, loadedCamera, message) && loaded.entities.empty());

        old.addLight({0, 3, 0});  // a lamp doesn't light up the sky
        CHECK(old.sun() == entt::null && old.skyLight() == 0.0f);
        const entt::entity first = old.addLight({0, 3, 0}, Light::Type::Directional), second = old.addLight({0, 3, 0}, Light::Type::Directional);
        CHECK(old.sun() == first && old.name(first) == "Sun" && old.find<Light>(second)->intensity == 0.5f && old.skyLight() == 0.3f);
        old.startNew();
        CHECK(old.entities().size() == 1 && old.sun() == old.entities()[0] && old.selected == entt::null && old.skyLight() == 1.0f);
    }

    // Files of version 1, where an entity was one flat list of properties.
    writeText(dir / "v1.scene", R"({"version": 1, "entities": [
        {"name": "Box", "shape": "Sphere", "position": [1, 2, 3], "color": [1, 0, 0], "roughness": 0.9, "body": "static", "friction": 0.1, "player": false},
        {"name": "Ghost", "body": "none"},
        {"name": "Lamp", "kind": "pointLight", "color": [0, 1, 0], "intensity": 7, "range": 3},
        {"name": "Hero", "shape": "Cylinder", "body": "none", "player": true, "mass": 70, "moveSpeed": 6},
        {"name": "Model", "model": "models/quad.obj", "importedMaterial": false}]})");
    CHECK(loadScene(MeshLibrary::toUtf8(dir / "v1.scene"), loaded, loadedCamera, message) && message.empty() && loaded.entities.size() == 6);
    if (loaded.entities.size() == 6) {
        CHECK(loaded.entities[0].name == "Sun" && loaded.entities[0].get<Light>()->intensity == 1.0f);
        loaded.entities.erase(loaded.entities.begin());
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
    {  // A flat model can fall, too.
        const auto path = tempDir("physics") / "sheet.obj";
        writeText(path, "v 0 0 0\nv 1 0 0\nv 0 0 1\nf 1 3 2\n");
        Scene              scene;
        std::string        error;
        const entt::entity sheet = scene.addModel(MeshLibrary::load(MeshLibrary::toUtf8(path), error), {0, 3, 0});
        simulate(scene, 3.0f);
        CHECK(std::abs(y(scene, sheet)) < 0.05f);
    }
    {  // Bodies beneath a moving one are part of it; those beneath something that doesn't move are on their own.
        Scene              scene;
        const entt::entity group = scene.addEmpty({10, 1, 0}), table = scene.add(PrimitiveType::Cube, {0, 4, 0}), leg = scene.add(PrimitiveType::Cube, {0, 2.5f, 0});
        const entt::entity ghost = scene.addLight({0, 6, 0}), loose = scene.add(PrimitiveType::Cube, {10, 5, 0});
        scene.transform(group).rotation = {0, 90, 0};
        scene.transform(group).scale    = {2, 2, 2};
        scene.transform(table).scale    = {4, 1, 4};
        scene.transform(leg).scale      = {3, 2, 3};
        scene.find<RigidBody>(leg)->type = RigidBody::Type::Static;  // makes no difference
        scene.setParent(leg, table);
        scene.setParent(ghost, table);
        scene.setParent(loose, group);
        const Transform legWas = scene.transform(leg);
        simulate(scene, 4.0f);
        CHECK(std::abs(scene.world(table).position.y - 2.5f) < 0.06f && std::abs(scene.world(leg).position.y - 1.0f) < 0.06f);
        CHECK(scene.transform(leg) == legWas && std::abs(scene.world(ghost).position.y - 4.5f) < 0.06f);
        CHECK(std::abs(scene.world(loose).position.y - 0.5f) < 0.05f && std::abs(scene.world(loose).position.x - 10.0f) < 0.1f && std::abs(scene.world(loose).scale.y - 1.0f) < 1e-3f);
    }
    {  // A player beneath something that falls keeps its own body, and its children go along.
        Scene              scene;
        const entt::entity rock = scene.add(PrimitiveType::Cube, {0, 8, 0}), player = scene.addPlayer({5, 0.5f, 0}), camera = scene.addCamera(GameCamera::Mode::Fixed, {{5, 1.2f, 0}, {}, glm::vec3(1.0f)});
        scene.setParent(player, rock);
        scene.setParent(camera, player);
        simulate(scene, 2.0f, {{0, 0, 1}, false});
        CHECK(std::abs(scene.world(player).position.z - 10.0f) < 0.4f && std::abs(scene.world(player).position.y - 0.5f) < 0.05f && std::abs(scene.world(rock).position.y - 0.5f) < 0.05f);
        const CameraPose pose = CameraDirector::preview(scene, camera);
        CHECK(glm::distance(pose.position, scene.world(player).position + glm::vec3(0, 0.7f, 0)) < 0.01f);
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

void testCharacter();   // character_tests.cpp
void benchCharacters();
void testAudio();  // audio_tests.cpp
void testJoints();  // block_tests.cpp
void testShapes();
void testNavigation();
void benchNavigation();
void testParticles();
void benchParticles();
void testGameUi();  // ui_tests.cpp
void testNetwork();       // network_tests.cpp
void benchAreas();
void benchPile();
void testAreas();                      // area_tests.cpp
void benchTerrain();
void testTerrain();                    // terrain_tests.cpp
void testPlayers(const char* suite);  // players_tests.cpp
void benchPlayers();
void testGameSettings();  // settings_tests.cpp
void testPicture();       // picture_tests.cpp
void benchGameUi();
void testSaves();  // save_tests.cpp
void benchSaves();
void benchAudio();
void testScripts();  // script_tests.cpp
void testGameplay(); // gameplay_tests.cpp
void testGraphs();  // graph_tests.cpp
void testNodes();
void benchScripts();

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
#ifdef _DEBUG
    // Failed assertions should end up in the log instead of a dialog.
    for (const int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
    }
#endif
    try {
        if (only.empty() || only == "jobs") testJobs();
        if (only.empty() || only == "memory") testMemory();
        if (only.empty() || only == "history") testHistory(), testSelection(), testEditing();
        if (only.empty() || only == "recovery") testRecovery();
        if (only.empty() || only == "ecs") testEcs();
        if (only.empty() || only == "hierarchy") testHierarchy(), testOrder();
        if (only.empty() || only == "cameras") testCameras();
        if (only.empty() || only == "obj") testObj();
        if (only.empty() || only == "io") testIo();
        if (only.empty() || only == "physics") testPhysics();
        if (only.empty() || only == "joints") testJoints();
        if (only.empty() || only == "shapes") testShapes();
        if (only.empty() || only == "navigation") testNavigation();
        if (only == "benchNavigation") benchNavigation();
        if (only.empty() || only == "particles") testParticles();
        if (only == "benchParticles") benchParticles();
        if (only.empty() || only == "gameui") testGameUi();
        if (only == "benchGameUi") benchGameUi();
        if (only.empty() || only == "network") testNetwork();
        for (const char* suite : {"players", "calls", "cheats", "party"}) if (only.empty() || only == suite) testPlayers(suite);
        if (only.empty() || only == "settings") testGameSettings();
        if (only.empty() || only == "picture") testPicture();
        if (only.empty() || only == "saves") testSaves();
        if (only == "benchSaves") benchSaves();
        if (only.empty() || only == "character") testCharacter();
        if (only == "benchCharacters") benchCharacters();
        if (only.empty() || only == "game") testGame();
        if (only.empty() || only == "animation") testAnimation();
        if (only == "bench") benchAnimation();
        if (only.empty() || only == "audio") testAudio();
        if (only == "benchAudio") benchAudio();
        if (only.empty() || only == "scripts") testScripts();
        if (only.empty() || only == "gameplay") testGameplay();
        if (only == "benchScripts") benchScripts();
        if (only.empty() || only == "graphs") testGraphs();
        if (only.empty() || only == "nodes") testNodes();
        if (only.empty() || only == "measuring") testMeasuring();
        if (only.empty() || only == "examples") testExamples();
        if (only.empty() || only == "tools") testTools();
    if (only == "benchTerrain") benchTerrain();
    if (only.empty() || only == "terrain") testTerrain();
    if (only.empty() || only == "areas") testAreas();
    if (only == "benchAreas") benchAreas();
    if (only == "benchPile") benchPile();
    if (only == "benchPlayers") benchPlayers();
    if (only.empty() || only == "blocks") testBuildingBlocks();
    if (only.empty() || only == "prefabs") testPrefabs();
    if (only.empty() || only == "materials") testMaterials();
    if (only.empty() || only == "decals") testDecals();
    if (only.empty() || only == "gametests") testGameTests();
        if (only.empty() || only == "mcp") testMcp();
        if (only.empty() || only == "gltf") testGltf();
        if (only.empty() || only == "assets") testAssets();
        if (only.empty() || only == "compression") testCompression();
        if (only.empty() || only == "project") testProject();
        if (only == "benchLoading") benchLoading();
        if (only == "benchTextures") benchTextures();
        if (only == "benchEditing") benchEditing();
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return 1;
    }
    std::cout << (failures ? "FAILED\n" : "OK\n") << std::flush;  // process shutdown can lose buffered output after networking
    return failures ? 1 : 0;
}
