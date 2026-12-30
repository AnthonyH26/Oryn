// Tests of landscapes: shaping, painting, files, undo, physics and walkable ground.
#include "assets/Files.h"
#include "assets/Image.h"
#include "check.h"
#include "core/Noise.h"
#include "navigation/NavMesh.h"
#include "physics/PhysicsWorld.h"
#include "physics/Placement.h"
#include "runtime/Runtime.h"
#include "scene/History.h"
#include "scene/Prefabs.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"
#include "terrain/Plants.h"
#include "terrain/TerrainEdit.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <random>

namespace {

#define CHECK_THROWS(expr)                                   \
    do {                                                     \
        bool threw = false;                                  \
        try { expr; } catch (const std::exception&) { threw = true; } \
        CHECK(threw && #expr);                               \
    } while (0)

using json = SceneJson::json;

float took(const std::function<void()>& f) {
    const auto start = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

TerrainPtr hilly(int tiles = 4, float spacing = 1.0f) { return terrain::landscape(terrain::flat(tiles, spacing), {.seed = 5, .height = 40.0f, .hills = 90.0f, .erosion = 0.2f}); }

void testBrushes() {
    const TerrainPtr flat = terrain::standard();
    CHECK(flat->side() == 256 && flat->size() == 255.0f && flat->heightAt({3.3f, -7.1f}) == 0.0f && flat->low() == 0.0f && !flat->painted());
    terrain::Brush b{.op = terrain::Op::Raise, .radius = 10.0f, .falloff = 0.5f, .strength = 4.0f, .line = {{20.0f, 0.0f, -30.0f}}};
    const TerrainPtr hill = terrain::apply(flat, b);
    CHECK(std::abs(hill->heightAt({20.0f, -30.0f}) - 4.0f) < 0.01f && std::abs(hill->heightAt({23.0f, -30.0f}) - 4.0f) < 0.01f);
    CHECK(hill->heightAt({28.0f, -30.0f}) > 0.05f && hill->heightAt({28.0f, -30.0f}) < 2.0f && hill->heightAt({31.0f, -30.0f}) == 0.0f);
    CHECK(flat->heightAt({20.0f, -30.0f}) == 0.0f && hill->form != flat->form);
    int changed = 0;
    for (size_t i = 0; i < hill->heights.size(); ++i) changed += hill->heights[i] != flat->heights[i];
    CHECK(changed > 0 && changed <= 4);

    b = {.op = terrain::Op::Flatten, .radius = 4.0f, .falloff = 0.0f, .strength = 1.0f, .line = {{-20.0f, 2.0f, 0.0f}, {20.0f, 6.0f, 0.0f}}};
    const TerrainPtr way = terrain::apply(hill, b);
    CHECK(std::abs(way->heightAt({0.0f, 0.0f}) - 4.0f) < 0.1f && std::abs(way->heightAt({-20.0f, 2.0f}) - 2.0f) < 0.1f && way->heightAt({0.0f, 10.0f}) == 0.0f);

    b = {.op = terrain::Op::Smooth, .radius = 30.0f, .falloff = 0.0f, .strength = 1.0f, .line = {{0.0f, 0.0f, 0.0f}}};
    TerrainPtr smooth = way;
    for (int i = 0; i < 10; ++i) smooth = terrain::apply(smooth, b);
    const auto steepest = [](const TerrainPtr& t) {
        float most = 0.0f;
        for (int x = 110; x < 146; ++x) for (int z = 110; z < 146; ++z) most = std::max(most, std::abs(t->height(x, z + 1) - t->height(x, z)));
        return most;
    };
    CHECK(steepest(way) > 2.0f && steepest(smooth) < 1.0f);

    b = {.op = terrain::Op::Paint, .radius = 5.0f, .falloff = 0.0f, .strength = 1.0f, .layer = 2, .line = {{-40.0f, 0.0f, 40.0f}}};
    const TerrainPtr painted = terrain::apply(flat, b);
    CHECK(painted->painted() && painted->weightsAt({-40.0f, 40.0f})[2] == 255 && painted->weightsAt({0.0f, 0.0f})[0] == 255 && painted->form == flat->form);
    b.strength = 0.002f, b.layer = 1;  // slowly, it gets there, too
    TerrainPtr slow = flat;
    for (int i = 0; i < 300; ++i) slow = terrain::apply(slow, b);
    CHECK(slow->weightsAt({-40.0f, 40.0f})[1] == 255);
    bool whole = true;
    b          = {.op = terrain::Op::Paint, .radius = 20.0f, .falloff = 1.0f, .strength = 0.37f, .layer = 5, .line = {{-40.0f, 0.0f, 40.0f}}};
    const TerrainPtr mixed = terrain::apply(painted, b);
    for (int z = 0; z < 256; ++z) for (int x = 0; x < 256; ++x) {
        int sum = 0;
        for (const uint8_t w : mixed->weights(x, z)) sum += w;
        whole &= sum == 255;
    }
    CHECK(whole);
    TerrainPtr without = mixed;
    terrain::removeLayer(without, 2);
    CHECK(without->weightsAt({-40.0f, 40.0f})[4] == 255);  // what was 5 before
    b.line = {{5000.0f, 0.0f, 0.0f}};
    CHECK(terrain::apply(mixed, b) == mixed);
}

void testRays() {
    const TerrainPtr g = hilly();
    std::mt19937     random(3);
    const auto       part = [&](float a, float b) { return a + (b - a) * static_cast<float>(random()) / 4294967296.0f; };
    int              wrong = 0, hits = 0;
    for (int i = 0; i < 3000; ++i) {
        const glm::vec3 from(part(-150, 150), part(-10, 60), part(-150, 150)), direction = glm::normalize(glm::vec3(part(-1, 1), part(-1, 0.2f), part(-1, 1)));
        const auto      hit = g->raycast(from, direction, 1000.0f);
        // Small steps along the ray, to compare with.
        std::optional<float> expected;
        const auto           above = [&](float t) {
            const glm::vec3 p = from + direction * t;
            return p.y - g->heightAt({p.x, p.z});
        };
        const auto inside = [&](float t) { const glm::vec3 p = from + direction * t; return g->contains({p.x, p.z}); };
        for (float t = 0.0f; t < 420.0f && !expected; t += 0.05f) if (inside(t) && inside(t + 0.05f) && above(t) * above(t + 0.05f) <= 0.0f) expected = t;
        hits += hit.has_value();
        if (expected && (!hit || *hit > *expected + 0.1f)) ++wrong;
        if (hit && std::abs(above(*hit)) > 0.02f) ++wrong;
    }
    CHECK(wrong == 0 && hits > 500);
    // Straight along a row of samples, and straight down.
    CHECK(g->raycast({-127.5f, 100.0f, 0.5f}, {1.0f, 0.0f, 0.0f}, 1000.0f) == std::nullopt);
    const auto down = g->raycast({0.5f, 100.0f, 0.5f}, {0.0f, -1.0f, 0.0f}, 1000.0f);
    CHECK(down && std::abs(100.0f - *down - g->heightAt({0.5f, 0.5f})) < 0.01f);
}

void testWhole() {
    const TerrainPtr g = hilly();
    CHECK(g->high() - g->low() > 15.0f && g->high() - g->low() < 80.0f && std::abs(g->heightAt({0.5f, 0.5f})) < 0.01f);
    CHECK(hilly()->heightAt({33.0f, 44.0f}) == g->heightAt({33.0f, 44.0f}));  // always the same
    CHECK(terrain::landscape(terrain::flat(4, 1.0f), {.seed = 6})->heightAt({33.0f, 44.0f}) != g->heightAt({33.0f, 44.0f}));
    const TerrainPtr yard = terrain::landscape(terrain::flat(4, 1.0f), {.seed = 5, .flat = 25.0f});
    CHECK(yard->heightAt({15.0f, 15.0f}) == 0.0f && yard->high() > 3.0f);

    const TerrainPtr cliffs = terrain::paint(g, {.layer = 1, .minSlope = 20.0f});
    float            onRock = 0.0f, onGrass = 0.0f;
    int              rock = 0, grass = 0;
    for (int z = 0; z < 256; z += 3) for (int x = 0; x < 256; x += 3) {
        const float steep = 1.0f - g->normalAt(g->toPlace(glm::vec2(x, z))).y;
        if (cliffs->weights(x, z)[1] > 200) onRock += steep, ++rock;
        if (cliffs->weights(x, z)[1] < 50) onGrass += steep, ++grass;
    }
    CHECK(rock > 50 && grass > 50 && onRock / float(rock) > onGrass / float(grass) * 3.0f);
    const TerrainPtr patches = terrain::paint(g, {.layer = 2, .patches = 0.4f});
    int              covered = 0;
    for (int z = 0; z < 256; ++z) for (int x = 0; x < 256; ++x) covered += patches->weights(x, z)[2] > 127;
    CHECK(covered > 65536 / 5 && covered < 65536 * 3 / 5);

    const TerrainPtr larger = terrain::resized(cliffs, 8, 1.0f), finer = terrain::resized(cliffs, 8, 0.5f);
    CHECK(larger->side() == 512 && std::abs(larger->heightAt({30.0f, -50.0f}) - g->heightAt({30.0f, -50.0f})) < 0.3f);
    CHECK(std::abs(finer->heightAt({30.0f, -50.0f}) - g->heightAt({30.0f, -50.0f})) < 0.3f && finer->painted());
    CHECK(terrain::resized(g, 4, 1.0f) == g);

    std::vector<float> slope;
    for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) slope.push_back(static_cast<float>(x) / 31.0f);
    const TerrainPtr picture = terrain::fromPicture(g, slope, 32, 32, 10.0f, 20.0f);
    CHECK(std::abs(picture->heightAt({0.0f, 0.0f}) - 15.0f) < 0.1f && std::abs(picture->heightAt({-127.5f, 40.0f}) - 10.0f) < 0.1f && std::abs(picture->heightAt({127.5f, 40.0f}) - 20.0f) < 0.1f);
    CHECK_THROWS(terrain::flat(0, 1.0f));
    CHECK_THROWS(terrain::flat(65, 1.0f));
    CHECK_THROWS(terrain::flat(4, 0.0f));
}

void testFiles() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "oryn_terrain_test";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const auto path = [&](const char* name) { return files::toUtf8(folder / name); };

    Scene              scene;
    const entt::entity e = scene.addTerrain({1.0f, 2.0f, 3.0f});
    Terrain&           t = *scene.find<Terrain>(e);
    t.ground             = terrain::paint(hilly(), {.layer = 1, .minSlope = 20.0f});
    t.layers[1].name     = "Cliff";
    t.layers[1].size     = 7.0f;
    const entt::entity second = scene.addTerrain({500.0f, 0.0f, 0.0f});
    CHECK(scene.name(second) == "Terrain 2" || scene.name(second) == "Terrain 1");
    Camera      camera;
    std::string message;
    CHECK(saveScene(path("Hills.scene"), scene.state(), camera, message));
    const uintmax_t size = std::filesystem::file_size(folder / "Hills.terrain");
    std::cout << "a painted terrain of 256 x 256 has " << size / 1024 << " KB\n";
    CHECK(size > 10000 && size < 400000 && std::filesystem::file_size(folder / "Hills.scene") < 20000);
    const auto written = std::filesystem::last_write_time(folder / "Hills.terrain");

    // The same file again doesn't have to be written, but a copy has a file of its own.
    CHECK(saveScene(path("Hills.scene"), scene.state(), camera, message) && std::filesystem::last_write_time(folder / "Hills.terrain") == written);
    CHECK(saveScene(path("Copy.scene"), scene.state(), camera, message) && std::filesystem::exists(folder / "Copy.terrain"));

    // As another program finds it: nothing of it is known here yet.
    std::filesystem::rename(folder / "Copy.terrain", folder / "Other.terrain");
    const auto grounds = terrain::load(path("Other.terrain"));
    CHECK(grounds.size() == 2 && grounds[0]->tiles == 4 && grounds[0]->spacing == 1.0f && grounds[1]->low() == 0.0f);
    bool same = true;
    for (int z = 0; z < 256; ++z) for (int x = 0; x < 256; ++x) same &= grounds[0]->height(x, z) == t.ground->height(x, z) && grounds[0]->weights(x, z) == t.ground->weights(x, z);
    CHECK(same);

    SceneState state;
    CHECK(loadScene(path("Hills.scene"), state, camera, message) && message.empty());
    CHECK(state.entities.size() == 2 && state.entities[0].get<Terrain>() && state.entities[0].get<Terrain>()->layers == t.layers);
    CHECK(state.entities[0].get<Terrain>()->ground->heightAt({20.0f, 30.0f}) == t.ground->heightAt({20.0f, 30.0f}));

    // Without the file: a warning and flat ground of the same size. Damaged ones are noticed.
    CHECK(loadScene(path("Copy.scene"), state, camera, message) && message.find("missing or unreadable") != std::string::npos && state.entities[0].get<Terrain>()->ground->tiles == 4);
    std::vector<uint8_t> data = files::read(path("Other.terrain"));
    std::mt19937         random(1);
    for (int i = 0; i < 60; ++i) {
        std::vector<uint8_t> bad = data;
        if (i % 2) bad.resize(random() % bad.size());
        else for (int k = 0; k < 20; ++k) bad[random() % (k < 10 ? 64 : bad.size())] = static_cast<uint8_t>(random());
        const std::string name = path(("Bad" + std::to_string(i) + ".terrain").c_str());
        files::write(name, std::string(bad.begin(), bad.end()));
        try {
            terrain::load(name);
        } catch (const std::exception&) {
        }
    }
    CHECK_THROWS(terrain::load(path("Hills.scene")));

    // Once there is no terrain any more, its file goes, too.
    scene.remove(second);
    scene.remove(e);
    CHECK(saveScene(path("Hills.scene"), scene.state(), camera, message) && !std::filesystem::exists(folder / "Hills.terrain"));

    std::string problem;
    CHECK(!prefabs::save(scene, scene.addTerrain({}), path("Land.prefab"), problem) && problem.find("terrain") != std::string::npos);

    // A picture with 16 bits as heights.
    std::string raw;
    for (int i = 0; i < 64 * 64; ++i) {
        const int v = i % 64 * 1000;
        raw += static_cast<char>(v), raw += static_cast<char>(v >> 8);
    }
    files::write(path("slope.r16"), raw);
    Terrain land;
    terrain::edit(land, {}, {{"op", "heightMap"}, {"file", "slope.r16"}, {"low", 0}, {"high", 65.535}}, folder);
    CHECK(std::abs(land.ground->heightAt({0.0f, 0.0f}) - 31.5f) < 0.1f);
    std::filesystem::remove_all(folder);
}

void testEdits() {
    Scene              scene;
    const entt::entity e = scene.addTerrain({10.0f, 5.0f, 0.0f});
    History            history;
    history.reset(scene);
    const auto edit = [&](const json& change) { terrain::edit(*scene.find<Terrain>(e), scene.world(e), change, {}); };
    const auto high = [&](float x, float z) { return scene.find<Terrain>(e)->heightAt(scene.world(e), {x, 0.0f, z}).value(); };
    edit({{"op", "raise"}, {"at", {30, 40}}, {"radius", 6}, {"strength", 3}});
    history.commit(scene);
    CHECK(std::abs(high(30, 40) - 8.0f) < 0.01f);
    edit({{"op", "flatten"}, {"at", {30, 40}}, {"radius", 6}, {"height", 6}});
    history.commit(scene);
    CHECK(std::abs(high(30, 40) - 6.0f) < 0.01f);
    edit({{"op", "paint"}, {"path", {{0, 0}, {20, 0}}}, {"radius", 3}, {"layer", "Sand"}});
    history.commit(scene);
    CHECK(scene.find<Terrain>(e)->layerAt(scene.world(e), {10, 0, 0}) == 3 && scene.find<Terrain>(e)->layerAt(scene.world(e), {10, 0, 20}) == 0);
    CHECK(scene.find<Terrain>(e)->layerAt(scene.world(e), {1000, 0, 0}) == -1);
    history.undo(scene);
    const entt::entity again = scene.entities()[0];
    CHECK(scene.find<Terrain>(again)->layerAt(scene.world(again), {10, 0, 0}) == 0);
    history.undo(scene);
    CHECK(std::abs(*scene.find<Terrain>(scene.entities()[0])->heightAt(scene.world(scene.entities()[0]), {30, 0, 40}) - 8.0f) < 0.01f);
    Terrain land;
    CHECK_THROWS(terrain::edit(land, {}, {{"op", "raise"}}, {}));
    CHECK_THROWS(terrain::edit(land, {}, {{"op", "paint"}, {"at", {0, 0}}, {"layer", "Lava"}}, {}));
    CHECK_THROWS(terrain::edit(land, {}, {{"op", "dance"}, {"at", {0, 0}}}, {}));
    CHECK(land.ground == terrain::standard());
    const auto box = placement::box(scene, scene.entities()[0]);
    CHECK(box && std::abs(box->size().x - 255.0f) < 0.1f && std::abs(box->high.y - 8.0f) < 0.1f);
}

void testBodies() {
    Scene              scene;
    Camera             camera;
    const entt::entity e = scene.addTerrain({0.0f, -3.0f, 0.0f});
    scene.environment.groundCollision = false;
    scene.find<Terrain>(e)->ground = hilly();
    scene.transform(e).rotation.y  = 30.0f;
    scene.transform(e).scale       = {1.5f, 0.8f, 1.5f};
    std::vector<EntityId> balls;
    for (int i = 0; i < 12; ++i) {
        const glm::vec3    p(-100.0f + 17.0f * static_cast<float>(i), 80.0f, 60.0f - 11.0f * static_cast<float>(i));
        const entt::entity b = scene.add(PrimitiveType::Sphere, p);
        balls.push_back(scene.id(b));
    }
    const EntityId land = scene.id(e);
    Runtime        runtime(scene, camera);
    const auto     ground = [&](const glm::vec3& p) { return *scene.find<Terrain>(scene.findById(land))->heightAt(scene.world(scene.findById(land)), p); };
    // Physics, the picture and our own rays see the same surface.
    int wrong = 0;
    for (int i = 0; i < 500; ++i) {
        const glm::vec3 p(std::sin(static_cast<float>(i)) * 110.0f, 200.0f, std::cos(static_cast<float>(i) * 1.7f) * 110.0f);
        const auto      hit = runtime.game().raycast(p, {0, -1, 0}, 1000.0f, runtime.game().entity(balls[0]));
        if (!hit || !hit->entity.exists() || (hit->entity.id() == land && std::abs(hit->point.y - ground(p)) > 0.02f)) ++wrong;
        const auto ray = scene.find<Terrain>(scene.findById(land))->raycast(scene.world(scene.findById(land)), p, {0, -1, 0}, 1000.0f);
        if (!ray || std::abs(200.0f - *ray - ground(p)) > 0.02f) ++wrong;
    }
    CHECK(wrong == 0);
    runtime.step(5.0f);
    int through = 0;
    for (const EntityId id : balls) {
        const glm::vec3 p = runtime.game().entity(id).position();
        if (std::abs(p.x) < 100.0f && std::abs(p.z) < 100.0f && p.y < ground(p) + 0.3f) ++through;
    }
    CHECK(through == 0);

    // Digging beneath something lets it fall.
    oryn::Entity box = runtime.game().entity(balls[5]);
    box.setPosition({0.0f, ground({0, 0, 0}) + 0.6f, 0.0f});
    box.setVelocity({});
    oryn::Entity t       = runtime.game().entity(land);
    Terrain      changed = *t.get<Terrain>();
    terrain::edit(changed, scene.world(scene.findById(land)), {{"op", "raise"}, {"at", {0, 0}}, {"radius", 20}, {"falloff", 0.2}, {"strength", -6}}, {});
    std::cout << "changing the ground during the game takes " << took([&] { t.set(changed); }) << " ms\n";
    runtime.step(2.0f);
    CHECK(box.position().y < ground({0, 0, 0}) + 3.0f && box.position().y > ground(box.position()) + 0.3f);
}

void testSaves() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "oryn_terrain_saves";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const std::string file = files::toUtf8(folder / "Hills.scene");
    Scene             scene;
    Camera            camera;
    const EntityId    land = scene.id(scene.addTerrain({0.0f, 1.0f, 0.0f}));
    scene.find<Terrain>(scene.findById(land))->ground = hilly();
    std::string message;
    CHECK(saveScene(file, scene.state(), camera, message));
    Runtime::keepSaves(files::toUtf8(folder / "saves"), files::toUtf8(folder));
    {
        Runtime    runtime(scene, camera, nullptr, file);
        const auto high = [&] { return *scene.find<Terrain>(scene.findById(land))->heightAt(scene.world(scene.findById(land)), {20.0f, 0.0f, 30.0f}); };
        const float before = high();
        CHECK(runtime.saveGame("Before", message) && message.empty());
        CHECK(!std::filesystem::exists(folder / "saves" / "Before.terrain"));  // it is as in the scene
        runtime.game().entity(land).shapeGround(R"({"op": "raise", "at": [20, 30], "radius": 5, "strength": -2})");
        CHECK(std::abs(high() - before + 2.0f) < 0.01f);
        CHECK(runtime.saveGame("Crater", message) && std::filesystem::exists(folder / "saves" / "Crater.terrain"));
        CHECK(runtime.loadGame("Before", message) && message.empty() && std::abs(high() - before) < 0.01f);
        CHECK(runtime.loadGame("Crater", message) && message.empty() && std::abs(high() - before + 2.0f) < 0.01f);
        CHECK(runtime.game().deleteSavedGame("Crater") && !std::filesystem::exists(folder / "saves" / "Crater.terrain"));
        CHECK_THROWS(runtime.game().entity(land).shapeGround(R"({"op": "raise"})"));
    }
    Runtime::keepSaves("", "");
    std::filesystem::remove_all(folder);
}

void testWalking() {
    Scene              scene;
    const entt::entity e = scene.addTerrain({});
    scene.environment.groundCollision = false;
    // A wall across the middle, too steep to walk, with a gap.
    auto edit = [&](const json& change) { terrain::edit(*scene.find<Terrain>(e), scene.world(e), change, {}); };
    edit({{"op", "raise"}, {"path", {{-127, 0}, {127, 0}}}, {"radius", 3}, {"falloff", 0.3}, {"strength", 8}});
    NavMesh mesh;
    std::cout << "walkable ground of 255 m takes " << took([&] { CHECK(mesh.update(scene)); }) << " ms\n";
    CHECK(!mesh.path({0, 0, 20}, {0, 0, -20}).complete && mesh.path({0, 0, 20}, {40, 0, 30}).complete);
    edit({{"op", "flatten"}, {"path", {{60, -10}, {60, 10}}}, {"radius", 4}, {"falloff", 0.2}, {"height", 0}});
    std::cout << "after a change " << took([&] { CHECK(mesh.update(scene)); }) << " ms\n";
    CHECK(!mesh.update(scene));
    const auto path = mesh.path({0, 0, 20}, {0, 0, -20});
    CHECK(path.complete && std::any_of(path.points.begin(), path.points.end(), [](const glm::vec3& p) { return std::abs(p.x - 60.0f) < 6.0f; }));
}

void testPlants() {
    Terrain land;
    land.ground = terrain::flat(4, 1.0f);
    TerrainPlant grass, trees;
    grass.setKind(TerrainPlant::Kind::Grass), trees.setKind(TerrainPlant::Kind::Tree);
    grass.amount = 900.0f, trees.amount = 2.0f, trees.patches = 1.0f;
    const auto count = [&](const TerrainPlant& p, const glm::vec2& a, const glm::vec2& b) { return plants::within(land, p, a, b).size(); };
    // As many as asked for, the same each time, and none twice where rectangles meet.
    const auto all = count(grass, {-50, -50}, {50, 50});
    CHECK(all > 88000 && all < 92000);
    CHECK(count(grass, {-50, -50}, {7.3f, 50}) + count(grass, {7.3f, -50}, {50, 50}) == all);
    const auto a = plants::within(land, trees, {-60, -60}, {60, 60}), b = plants::within(land, trees, {-60, -60}, {60, 60});
    CHECK(a.size() == b.size() && !a.empty() && a.front().at == b.front().at && a.back().yaw == b.back().yaw);
    for (const plants::Place& p : a) CHECK(p.at.y == 0.0f && p.size > 0.69f && p.size < 1.31f && p.normal.y > 0.999f);
    // Only on their material, and not on slopes.
    grass.layer = "Grass";
    terrain::edit(land, {}, {{"op", "paint"}, {"at", {0, 0}}, {"radius", 20}, {"falloff", 0}, {"layer", "Rock"}}, {});
    CHECK(count(grass, {-10, -10}, {10, 10}) == 0 && count(grass, {30, 30}, {50, 50}) > 3000);
    grass.layer = "Moss";
    CHECK(count(grass, {30, 30}, {50, 50}) == 0);
    grass.layer.clear();
    const auto level = count(grass, {60, 60}, {80, 80});
    terrain::edit(land, {}, {{"op", "raise"}, {"at", {70, 70}}, {"radius", 12}, {"strength", 20}}, {});
    CHECK(count(grass, {60, 60}, {80, 80}) < level * 0.8);
    grass.patches = 0.5f;
    const auto part = static_cast<double>(count(grass, {-120, -120}, {-20, 120})) / (count(trees, {0, 0}, {0, 0}) + 216000.0);
    CHECK(part > 0.25 && part < 0.75);
    // Files.
    Scene              scene;
    const entt::entity e = scene.addTerrain({});
    trees.layer          = "Grass";
    scene.find<Terrain>(e)->plants = {grass, trees};
    scene.environment.wind         = 7.0f;
    const auto j     = SceneJson::toJson(scene.state(), {});
    auto       again = j;
    SceneState state;
    std::string warning;
    SceneJson::read(again, state, {}, warning);
    CHECK(warning.empty() && state.environment.wind == 7.0f && SceneJson::toJson(state, {}) == j);
    // Trunks stop what falls and who walks, also on hills; thin air doesn't.
    scene.find<Terrain>(e)->plants = {trees};
    const auto solid = plants::trunks(*scene.find<Terrain>(e));
    CHECK(solid.size() > 1000);
    PhysicsWorld physics(scene);
    const glm::vec3 one = solid[solid.size() / 2].at;
    const auto      hit = physics.raycast(scene, one + glm::vec3(-1.0f, 1.0f, 0.0f), {1, 0, 0}, 3.0f, entt::null);
    CHECK(hit && std::abs(hit->distance - (1.0f - solid[solid.size() / 2].radius)) < 0.05f);
    const uint64_t key = plants::trunkKey(*scene.find<Terrain>(e));
    scene.find<Terrain>(e)->plants[0].color.x += 0.1f;
    CHECK(key && key == plants::trunkKey(*scene.find<Terrain>(e)));
    scene.find<Terrain>(e)->plants[0].trunk = 0.0f;
    CHECK(plants::trunkKey(*scene.find<Terrain>(e)) == 0);
    scene.find<Terrain>(e)->plants[0].trunk = 0.4f;
    NavMesh mesh;
    std::cout << "walkable ground between " << solid.size() << " trunks takes " << took([&] { CHECK(mesh.update(scene)); }) << " ms\n";
    const auto path = mesh.path(one + glm::vec3(-3, 0, 0), one + glm::vec3(3, 0, 0));
    CHECK(path.complete && std::none_of(path.points.begin(), path.points.end(), [&](const glm::vec3& p) { return glm::distance(glm::vec2(p.x, p.z), glm::vec2(one.x, one.z)) < 0.4f; }));
    std::cout << "a cell of 4096 tufts takes " << took([&] { for (int i = 0; i < 20; ++i) count(grass, {0, 0}, {21, 21}); }) / 20.0f << " ms\n";
}

// While playing, only the changed part of the collision shape is made again. It has to stay the ground that is seen.
void testDigging() {
    Scene              scene;
    const entt::entity land = scene.addTerrain({});
    scene.transform(land).scale    = {1.5f, 2.0f, 1.0f};
    scene.transform(land).position = {3.0f, 1.0f, -2.0f};
    Terrain& t = *scene.registry().try_get<Terrain>(land);
    PhysicsWorld physics(scene);
    uint32_t     random = 11;
    const auto   any    = [&](float low, float high) { return low + (high - low) * static_cast<float>((random = random * 1664525u + 1013904223u) >> 8) / 16777216.0f; };
    const float  half   = t.ground->size() * 0.5f;
    float        worst  = 0.0f, anew = 0.0f;  // the largest difference; and with a shape that is made anew. In steep places, Jolt is less exact
    for (int i = 0; i < 300; ++i) {
        // Also at the edges, and in the end deeper than there was room for.
        const glm::vec3 at(any(-half, half), 0.0f, any(-half, half));
        t.ground = terrain::apply(t.ground, {.op = i % 5 == 4 ? terrain::Op::Smooth : terrain::Op::Raise, .radius = any(1.0f, 12.0f), .strength = i % 5 == 4 ? 0.5f : any(-0.8f, 0.7f) * (i > 200 ? 12.0f : 1.0f), .line = {at}});
        physics.refresh(scene, land);
        const WorldTransform where = scene.world(land);
        const PhysicsWorld   fresh(scene);
        for (int k = 0; k < 40; ++k) {
            const glm::vec3 local = k < 30 ? at + glm::vec3(any(-14.0f, 14.0f), 0.0f, any(-14.0f, 14.0f)) : glm::vec3(any(-half, half), 0.0f, any(-half, half));
            if (std::max(std::abs(local.x), std::abs(local.z)) > half - 0.01f) continue;
            const glm::vec3 from = where.position + where.scale * (local + glm::vec3(0.0f, 200.0f, 0.0f));
            const auto      hit  = physics.raycast(scene, from, {0, -1, 0}, 1000.0f, entt::null);
            const auto      seen = t.heightAt(where, from);
            CHECK(hit && seen);
            if (hit && seen) worst = std::max(worst, std::abs(hit->point.y - *seen));
            if (const auto other = fresh.raycast(scene, from, {0, -1, 0}, 1000.0f, entt::null); other && seen) anew = std::max(anew, std::abs(other->point.y - *seen));
        }
    }
    std::cout << "after digging, physics is up to " << worst * 1000.0f << " mm beside the ground that is seen; made anew, " << anew * 1000.0f << " mm\n";
    CHECK(worst < 0.05f && worst < anew + 0.002f && t.ground->high() - t.ground->low() > 8.0f);
}

void testSpeed() {
    TerrainPtr g = terrain::flat(32, 1.0f);
    std::cout << "2048 x 2048: landscape " << took([&] { g = terrain::landscape(g, {.erosion = 0.3f}); });
    terrain::Brush b{.op = terrain::Op::Raise, .radius = 40.0f, .strength = 0.1f, .line = {{100.0f, 0.0f, 100.0f}}};
    float          stroke = took([&] { for (int i = 0; i < 20; ++i) g = terrain::apply(g, b); }) / 20.0f;
    std::cout << " ms, a brush of 80 m " << stroke;
    b.op = terrain::Op::Smooth;
    stroke = took([&] { for (int i = 0; i < 20; ++i) g = terrain::apply(g, b); }) / 20.0f;
    std::cout << " ms, smoothing " << stroke << " ms, cover " << took([&] { g = terrain::paint(g, {.layer = 1, .minSlope = 25.0f}); }) << " ms\n";
    const std::string path = files::toUtf8(std::filesystem::temp_directory_path() / "oryn_speed.terrain");
    std::cout << "  saving " << took([&] { terrain::save(path, {g}); });
    std::filesystem::rename(files::toPath(path), files::toPath(path + "2"));
    std::cout << " ms, reading " << took([&] { terrain::load(path + "2"); }) << " ms, " << std::filesystem::file_size(files::toPath(path + "2")) / 1024 << " KB\n";
    std::filesystem::remove(files::toPath(path + "2"));
    CHECK(stroke < 100.0f);
}

}  // namespace

// How long it takes to make a landscape of 2048 x 2048 samples, to save and to load it: engine_tests benchTerrain.
void benchTerrain() {
    const auto ms = [](const auto& f) {
        double best = 1e9;
        for (int i = 0; i < 3; ++i) {
            const auto start = std::chrono::steady_clock::now();
            f();
            best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        return best;
    };
    const TerrainPtr   flat = terrain::flat(32, 1.0f);
    terrain::Landscape what;
    what.erosion = 0.0f;
    std::cout << "without rain: " << ms([&] { terrain::landscape(flat, what); }) << " ms\n";
    what.erosion = 1.0f;
    TerrainPtr made;
    std::cout << "with rain: " << ms([&] { made = terrain::landscape(flat, what); }) << " ms\n";
}

void testTerrain() {
    std::cout << "terrain\n";
    {  // plants stand where these numbers say, so they must never change
        noise::Cells cells;
        bool         same = true;
        for (int i = 0; i < 20000; ++i) {
            const glm::vec2 p(static_cast<float>(i % 200) * 0.137f - 9.0f, static_cast<float>(i / 200) * 0.21f - 7.0f);
            same &= noise::layered(p, 7, 6, 0.5f, 0.3f) == noise::layered(p, 7, 6, 0.5f, 0.3f, cells);
        }
        CHECK(same && noise::smooth({0.3f, 0.6f}, 9) == -0.188340813f && noise::layered({12.34f, -5.6f}, 7, 5, 0.5f, 0.25f) == 0.197033048f);
    }
    testBrushes();
    testRays();
    testWhole();
    testFiles();
    testEdits();
    testBodies();
    testSaves();
    testWalking();
    testDigging();
    testPlants();
    testSpeed();
}
