// Tests of areas: parts of a large world that are only there while somebody is near.
#include "script/Scripting.h"

#include "assets/Files.h"
#include "assets/Image.h"
#include "check.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SplitAreas.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>

namespace {

namespace fs = std::filesystem;

fs::path folder() { return fs::temp_directory_path() / "vulkan_engine_tests" / "areas"; }
std::string write(const std::string& name, const std::string& text) {
    fs::create_directories(folder());
    std::ofstream(folder() / name, std::ios::binary) << text;
    const std::string path = files::normalized(files::toUtf8(folder() / name));
    scripting::forget(path);
    return path;
}

std::string model(const std::string& name) {
    std::vector<uint8_t> png = encodePng({2, 2, std::vector<uint8_t>(16, 200)});
    write(name + ".png", std::string(png.begin(), png.end()));
    write(name + ".mtl", "newmtl m\nmap_Kd " + name + ".png\n");
    return write(name + ".obj", "mtllib " + name + ".mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl m\nf 1/1 3/3 2/2\nf 1/1 2/2 4/3\nf 1/1 4/2 3/3\nf 2/1 3/2 4/3\n");
}

struct World {
    Scene                    scene;
    Camera                   camera;
    std::unique_ptr<Runtime> game;

    entt::entity find(const std::string& name) const {
        for (const entt::entity e : scene.entities()) if (scene.name(e) == name) return e;
        return entt::null;
    }
    bool has(const std::string& name) const { return find(name) != entt::null; }
    void open(const std::string& path) {
        SceneState  state;
        std::string message;
        CHECK(loadScene(path, state, camera, message, true) && message.empty());
        scene.load(std::move(state));
        start(path);
        game->freeUnused = true;
    }
    void start(const std::string& path) { game = std::make_unique<Runtime>(scene, camera, nullptr, path); }
    void go(float x) {
        game->game().find("Player").setPosition({x, 1.0f, 0.0f});
        game->update(1.0f / 60.0f, {});
        game->update(1.0f / 60.0f, {});  // the camera follows
    }
    // Files are read on other threads, so this takes as long as it takes.
    bool until(const std::function<bool()>& done) {
        for (int i = 0; i < 600; ++i) {
            if (done()) return true;
            game->update(1.0f / 60.0f, {});
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
    std::string value(const std::string& entity, const std::string& name) { return game->scripts()->value(scene.id(find(entity)), name).dump(); }
    std::vector<std::string> logs() const {
        std::vector<std::string> list;
        for (const oryn::Event& e : game->events()) if (e.type == oryn::Event::Type::Log || e.type == oryn::Event::Type::Error) list.push_back(e.text);
        return list;
    }
};

entt::entity area(Scene& s, const char* name, float x, float distance = 100.0f) {
    const entt::entity e = s.addEmpty({x, 0, 0});
    s.name(e)            = name;
    s.registry().emplace<Area>(e, Area{distance});
    return e;
}

std::string world() {
    Scene s;
    s.addSun();
    s.name(s.addPlayer({0, 1, 0})) = "Player";
    const entt::entity near = area(s, "Near", 0), far = area(s, "Far", 500), dull = area(s, "Dull", -900);
    const auto box = [&](const char* name, float x, entt::entity in) {
        const entt::entity e = s.add(PrimitiveType::Cube, {x, 0.5f, 5});
        s.name(e) = name;
        s.setParent(e, in);
        return e;
    };
    box("Stone", 3, near);
    std::string error;
    const entt::entity house = s.addModel(MeshLibrary::load(model("house"), error), {500, 1, 0}, "House");
    s.name(house) = "House";
    s.setParent(house, far);
    const entt::entity guard = box("Guard", 505, far);
    s.registry().emplace<Scripts>(guard, Scripts{{{write("guard.py", R"PY(from oryn import Script, game
class Guard(Script):
    def start(self):
        self.steps, self.rang = 0, 0
        self.friend = game.find("Lamp").get_script("Lamp")
        game.after(1.0, self.ring)
        game.every(0.1, self.tick)
        self.ticks = 0
        print("start")
    def tick(self): self.ticks += 1
    def ring(self): self.rang += 1
    def update(self, dt):
        self.steps += 1
        self.friend.seen = self.steps
)PY"), {}}}});
    const entt::entity lamp = box("Lamp", 510, far);
    s.registry().emplace<Scripts>(lamp, Scripts{{{write("lamp.py", "from oryn import Script\nclass Lamp(Script):\n    seen = 0\n"), {}}}});
    const entt::entity hut = s.addModel(MeshLibrary::load(model("hut"), error), {-900, 1, 0});
    s.name(hut) = "Hut";
    s.setParent(hut, dull);
    const std::string path = files::normalized(files::toUtf8(folder() / "world.scene"));
    CHECK(saveScene(path, s.state(), {}, error));
    s.clear();
    releaseUnusedAssets(s);
    return path;
}

void testCome() {
    const std::string path = world(), house = files::normalized(files::toUtf8(folder() / "house.obj")), picture = house + "#0";
    CHECK(!MeshLibrary::loaded(house));
    World w;
    w.open(path);
    CHECK(w.has("Stone") && w.has("Far") && !w.has("House") && !w.has("Guard") && !MeshLibrary::loaded(house) && w.game->areas().waiting() == 4);
    CHECK(!w.game->game().find("Far").areaLoaded() && w.game->game().find("Near").areaLoaded() && w.game->areas().whole().entities.size() == 10);

    // From some way off, it is read while the game goes on.
    w.go(420.0f);
    CHECK(!w.has("House"));
    CHECK(w.until([&] { return w.has("House"); }));
    CHECK(MeshLibrary::loaded(house) && w.logs() == std::vector<std::string>{"start"});
    CHECK(w.scene.parent(w.find("House")) == w.find("Far") && w.scene.find<MeshRenderer>(w.find("House"))->modelId >= 0);
    CHECK(w.game->game().raycast({505, 5, 5}, {0, -1, 0}, 10.0f)->entity.name() == "Guard");
    CHECK(!w.has("Hut") && !w.has("Stone"));
    const int texture = MeshLibrary::get(w.scene.find<MeshRenderer>(w.find("House"))->modelId).materials[0].baseColorMap;
    CHECK(texture >= 0 && TextureLibrary::get(texture).loaded);

    // Scripts pause, and go on with the same values and friends. What has moved stays where it was.
    w.game->game().find("House").setPosition({498, 1, 0});
    w.game->step(0.5f);
    const EntityId    guard = w.scene.id(w.find("Guard"));
    const std::string steps = w.value("Guard", "steps"), ticks = w.value("Guard", "ticks");
    w.go(0.0f);
    CHECK(w.until([&] { return !w.has("House"); }) && !MeshLibrary::loaded(house) && !TextureLibrary::get(texture).loaded && w.has("Stone") && !w.game->game().raycast({505, 5, 5}, {0, -1, 0}, 4.0f));
    const std::string rested = w.game->scripts()->value(guard, "steps").dump();
    w.game->step(2.0f);
    CHECK(w.game->scripts()->value(guard, "steps").dump() == rested && w.game->scripts()->value(guard, "rang").dump() == "0" && std::stoi(rested) >= std::stoi(steps));

    w.go(500.0f);  // right into it: everything is there at once
    CHECK(w.has("House") && w.scene.id(w.find("Guard")) == guard && MeshLibrary::loaded(house) && std::abs(w.scene.world(w.find("House")).position.x - 498.0f) < 0.01f);
    w.game->step(1.0f);
    CHECK(std::stoi(w.value("Guard", "steps")) > std::stoi(rested) + 50 && w.value("Guard", "rang") == "1" && w.value("Lamp", "seen") == w.value("Guard", "steps"));
    CHECK(w.logs() == std::vector<std::string>{"start"});

    // The one that is away goes with its entity.
    w.game->game().find("Dull").destroy();
    w.game->step(0.1f);
    CHECK(w.game->areas().whole().entities.size() == 8 && w.game->areas().list().size() == 2);
    w.game.reset();
}

void testSaved() {
    const std::string path = world();
    Runtime::keepSaves(files::toUtf8(folder() / "saved"), files::toUtf8(folder()));
    std::string problem;
    World       w;
    w.open(path);
    w.go(500.0f);
    CHECK(w.has("Guard"));
    w.game->step(0.5f);
    const std::string steps = w.value("Guard", "steps");
    w.go(0.0f);
    CHECK(w.until([&] { return !w.has("Guard"); }));
    CHECK(w.game->saveGame("one", problem) && problem.empty());

    World v;
    v.open(path);
    CHECK(v.game->loadGame("one", problem) && problem.empty() && !v.has("Guard") && v.has("Stone") && v.game->areas().whole().entities.size() == 10);
    v.game->step(0.2f);
    v.go(500.0f);
    CHECK(v.has("Guard") && v.has("House") && std::stoi(v.value("Guard", "steps")) >= std::stoi(steps) && std::stoi(v.value("Guard", "steps")) < std::stoi(steps) + 20);
    v.game->step(1.0f);
    CHECK(v.value("Guard", "rang") == "1" && v.logs().empty());
    w.game.reset();
    v.game.reset();
    Runtime::keepSaves("", "");
}

// In the editor, nothing is freed, and an area with the player in it is always there.
void testAlways() {
    Scene s;
    s.addSun();
    const entt::entity home = area(s, "Home", 0), outer = area(s, "Outer", 1000), inner = area(s, "Inner", 1000);
    s.setParent(inner, outer);
    const entt::entity player = s.addPlayer({0, 1, 0});
    s.name(player) = "Player";
    s.setParent(player, home);
    s.setParent(s.add(PrimitiveType::Cube, {1000, 1, 0}), inner);
    World w;
    w.scene.load(s.state());
    w.start("");
    CHECK(w.game->areas().waiting() == 2 && w.game->areas().whole().entities.size() == 6 && w.game->areas().whole().entities[4].name == "Inner");
    w.game->game().find("Player").setPosition({1000, 1, 5});
    w.game->step(0.1f);
    CHECK(w.has("Inner") && w.game->areas().waiting() == 0 && w.scene.entities().size() == 6);
    // Somebody takes the component away: what is in it stays.
    w.game->game().find("Player").setPosition({0, 1, 5});
    CHECK(w.until([&] { return w.game->areas().waiting() == 2; }));
    w.game->game().find("Outer").remove<Area>();
    w.game->step(0.1f);
    CHECK(w.has("Inner") && w.game->areas().list().size() == 2);
    w.game.reset();
}

// What was moving goes on moving.
void testMoving() {
    Scene s;
    s.addSun();
    s.name(s.addPlayer({0, 1, 0})) = "Player";
    const entt::entity far = area(s, "Far", 500), ball = s.add(PrimitiveType::Sphere, {500, 200, 0}), stone = s.add(PrimitiveType::Cube, {500, 0.5f, 5});
    s.name(ball) = "Ball", s.name(stone) = "Stone";
    for (const entt::entity e : {ball, stone}) {
        s.registry().get_or_emplace<RigidBody>(e).type = RigidBody::Type::Dynamic;
        s.setParent(e, far);
    }
    World w;
    w.scene.load(s.state());
    w.start("");
    w.go(480.0f);
    CHECK(w.has("Ball"));
    w.game->game().find("Ball").setVelocity({1, 0, 0});
    w.game->step(0.5f);
    const float speed = w.game->game().find("Ball").velocity().y;
    CHECK(speed < -4.0f);
    w.game->game().find("Player").setPosition({-100, 1, 0});
    CHECK(w.until([&] { return !w.has("Ball"); }));
    w.game->step(1.0f);
    w.go(480.0f);
    const glm::vec3 after = w.game->game().find("Ball").velocity();
    CHECK(after.y <= speed && after.y > speed - 2.0f && std::abs(after.x - 1.0f) < 0.1f && glm::length(w.game->game().find("Stone").velocity()) < 0.1f);
    w.game.reset();
}

void testSplit() {
    Scene s;
    s.addSun();
    s.addPlayer({0, 1, 0});
    for (int i = 0; i < 100; ++i) s.add(PrimitiveType::Cube, {float(i % 10) * 30.0f - 140.0f, 0.5f, float(i / 10) * 30.0f - 140.0f});
    const entt::entity table = s.add(PrimitiveType::Cube, {40, 1, 40}), cup = s.add(PrimitiveType::Cube, {40, 2, 40}), plate = s.add(PrimitiveType::Plane, {0, 0, 0});
    s.name(table) = "Table", s.name(cup) = "Cup";
    s.setParent(cup, table);
    s.transform(plate).scale = glm::vec3(1000);
    const EntityId id = s.id(cup);
    const areas::Split r = areas::split(s, 100.0f, 80.0f);
    CHECK(r.objects == 101 && r.areas == 16 && s.entities().size() == 105 + 16);
    CHECK(glm::distance(s.world(s.findById(id)).position, glm::vec3(40, 2, 40)) < 1e-4f && s.depth(s.findById(id)) == 2 && s.entities().size() == s.state().entities.size());
    int alone = 0;
    for (const entt::entity e : s.entities()) alone += s.parent(e) == entt::null && !s.has<Area>(e);
    CHECK(alone == 3 && areas::split(s, 100.0f, 80.0f).areas == 0);
    // Houses are seen from farther away than what is in them.
    Scene town;
    for (int i = 0; i < 4; ++i) town.transform(town.add(PrimitiveType::Cube, {10.0f + float(i) * 8.0f, 1, 10})).scale = glm::vec3(i ? 1.0f : 6.0f);
    CHECK(areas::split(town, 100.0f, 80.0f, 5.0f, 500.0f).areas == 2);
    float far = 0.0f, near_ = 1e9f;
    for (const auto [e, a] : town.registry().view<const Area>().each()) {
        (a.distance > 100.0f ? far : near_) = a.distance;
        CHECK(town.subtree(e).size() == (a.distance > 100.0f ? 2u : 4u));
    }
    CHECK(far == 500.0f && near_ == 80.0f);
}

}  // namespace

// How long frames take while somebody runs through a large world, and what it needs compared to having everything in memory.
void benchAreas() {
    scripting::install();
    fs::remove_all(folder());
    fs::create_directories(folder());
    const auto  source = fs::path(__FILE__).parent_path().parent_path() / "assets" / "characters" / "mannequin.glb";
    std::string error;
    const auto  ms = [](auto since) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count(); };
    std::string path = files::normalized(files::toUtf8(folder() / "large.scene"));
    {
        Scene s;
        s.addSun();
        s.name(s.addPlayer({0, 1, 0})) = "Player";
        for (int a = 0; a < 25; ++a) {
            const float        x = float(a) * 100.0f;
            const entt::entity e = area(s, ("Area " + std::to_string(a)).c_str(), x, 150.0f);
            const fs::path     to = folder() / ("figure" + std::to_string(a) + ".glb");
            fs::copy_file(source, to);
            std::vector<EntityData> all;
            for (int i = 0; i < 300; ++i) {
                EntityData d;
                d.name               = "Thing";
                d.id                 = s.nextId() + static_cast<EntityId>(i);
                d.parent             = s.id(e);
                d.transform.position = {float(i % 20) * 4.0f - 40.0f, 1.0f, float(i / 20) * 4.0f + 5.0f};
                d.get<MeshRenderer>().emplace();
                if (i < 10) d.get<MeshRenderer>()->modelPath = files::normalized(files::toUtf8(to));
                d.get<Surface>().emplace();
                d.get<RigidBody>().emplace().type = RigidBody::Type::Static;
                all.push_back(std::move(d));
            }
            s.addChildren(e, all);
        }
        CHECK(saveScene(path, s.state(), {}, error));
    }
    World w;
    auto  t = std::chrono::steady_clock::now();
    w.open(path);
    std::cout << "opening with areas " << ms(t) << " ms, " << w.scene.entities().size() << " entities\n";
    double worst = 0.0, sum = 0.0;
    int    frames = 0, most = 0, slow = 0;
    float  x = 0.0f;
    while (x < 2400.0f) {  // at 50 m/s
        t = std::chrono::steady_clock::now();
        w.game->game().find("Player").setPosition({x, 1.0f, 0.0f});
        w.game->update(1.0f / 60.0f, {});
        const double took = ms(t);
        worst = std::max(worst, took), sum += took, ++frames, slow += took > 8.0;
        int there = 0;
        for (int a = 0; a < 25; ++a) there += MeshLibrary::loaded(files::normalized(files::toUtf8(folder() / ("figure" + std::to_string(a) + ".glb"))));
        most = std::max(most, there);
        CHECK(w.game->game().raycast({std::floor(x / 100.0f + 0.5f) * 100.0f, 5, 5}, {0, -1, 0}, 4.8f));
        x += 50.0f / 60.0f;
        std::this_thread::sleep_for(std::chrono::microseconds(std::max(0, static_cast<int>(16000.0 - took * 1000.0))));
    }
    std::cout << "running through it: " << sum / frames << " ms per frame, at worst " << worst << " ms, " << slow << " of " << frames << " above 8 ms, at most " << most << " of 25 models in memory\n";
    w.game.reset();
    w.scene.clear();
    releaseUnusedAssets(w.scene);
    SceneState  state;
    std::string message;
    t = std::chrono::steady_clock::now();
    CHECK(loadScene(path, state, w.camera, message));
    std::cout << "opening all of it at once " << ms(t) << " ms\n";
}

void testAreas() {
    scripting::install();
    fs::remove_all(folder());
    testCome();
    testSaved();
    testAlways();
    testSplit();
    testMoving();
}
