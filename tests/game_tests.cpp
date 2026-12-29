// Tests of input mapping, of the runtime and of the game API, which together run games without an editor.
#include "check.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/Snapshot.h"

#include <algorithm>
#include <filesystem>
#include <functional>

using oryn::Event;

namespace {

bool near3(const glm::vec3& a, const glm::vec3& b, float limit = 1e-3f) { return glm::distance(a, b) < limit; }

RawInput with(std::initializer_list<std::pair<InputSource, float>> values) {
    RawInput raw{};
    for (const auto& [s, v] : values) raw[static_cast<size_t>(s)] = v;
    return raw;
}

void testInput() {
    using S = InputSource;
    for (int i = 0; i < kInputSources; ++i) {
        S found{};
        CHECK(findInputSource(inputSourceName(static_cast<S>(i)), found) && found == static_cast<S>(i));
    }
    InputMap map;
    map.actions.push_back({"Throttle", InputAction::Kind::Axis, {{S::PadRightTrigger, {1, 0}}, {S::Down, {-1, 0}}}});
    Input input;
    input.update(map, with({{S::W, 1.0f}, {S::D, 1.0f}, {S::Space, 1.0f}, {S::MouseX, 12.0f}, {S::PadRightTrigger, 0.4f}}));
    CHECK(std::abs(glm::length(input.value("Move")) - 1.0f) < 1e-4f && input.value("Move").x > 0.7f && input.value("Move").y > 0.7f);  // diagonals are not faster
    CHECK(input.pressed("Jump") && input.held("Jump") && !input.released("Jump"));
    CHECK(input.motion("Look").x == 12.0f && input.value("Look").x == 0.0f && std::abs(input.value("Throttle").x - 0.4f) < 1e-6f);
    input.update(map, with({{S::Space, 1.0f}, {S::Down, 1.0f}, {S::W, 1.0f}, {S::S, 1.0f}}));
    CHECK(!input.pressed("Jump") && input.held("Jump") && input.value("Throttle").x == -1.0f && input.value("Move") == glm::vec2(0.0f));
    input.update(map, {}, {{"Move", {0, -5}}});
    CHECK(input.released("Jump") && input.value("Move") == glm::vec2(0, -1));
    input.update(map, {});
    CHECK(!input.released("Jump") && !input.held("Nothing") && input.value("Nothing") == glm::vec2(0.0f));

    // Saved with the scene, and part of undo.
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "game";
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "input.scene").string();
    Scene             scene;
    const SceneSnapshot before(scene, {});
    scene.environment.input = map;
    CHECK(!before.matches(scene));
    Camera      camera;
    SceneState  loaded;
    std::string message;
    CHECK(saveScene(path, scene.state(), camera, message) && loadScene(path, loaded, camera, message) && loaded.environment.input == map);
    before.restore(scene, 0);
    CHECK(scene.environment.input == InputMap{});
}

struct Play {
    Scene   scene;
    Camera  camera;
    size_t  count(const Runtime& r, Event::Type type) { return static_cast<size_t>(std::count_if(r.events().begin(), r.events().end(), [&](const Event& e) { return e.type == type; })); }
    EntityId id(entt::entity e) { return scene.id(e); }
};

void testGameApi() {
    Play               p;
    const entt::entity crate = p.scene.add(PrimitiveType::Cube, {0, 0.5f, 0}), lamp = p.scene.addLight({3, 2, 0});
    const EntityId     crateId = p.id(crate), lampId = p.id(lamp);
    p.scene.selected = lamp;
    Runtime      runtime(p.scene, p.camera);
    oryn::Game&  game = runtime.game();
    oryn::Entity box  = game.entity(crateId);
    CHECK(box && box.name() == "Cube 1" && game.find("Cube 1") == box && !game.find("nobody") && game.entities().size() == 2);

    // Timers and updates.
    int  ticks = 0, updates = 0;
    std::vector<int> order;
    oryn::TimerId    repeating = game.every(0.1f, [&] { ++ticks; });
    game.after(0.2f, [&] { order.push_back(2); });
    game.after(0.1f, [&] { order.push_back(1); game.after(0.05f, [&] { order.push_back(3); }); });
    game.onUpdate([&] { ++updates; });
    runtime.step(0.5f, {});
    CHECK(ticks == 5 && updates == 30 && order == std::vector<int>({1, 3, 2}) && std::abs(game.time() - 0.5f) < 1e-4f);
    game.cancel(repeating);
    runtime.step(0.5f, {});
    CHECK(ticks == 5);

    // Things that are made during the game fall, hit and can be hit, and don't disturb the selection.
    oryn::Entity ball = game.spawn(PrimitiveType::Sphere, {0, 4, 0});
    CHECK(ball && p.scene.selectedId() == lampId);
    int hits = 0;
    game.on(Event::Type::CollisionBegin, ball, [&](const Event& e) { hits += e.speed > 5.0f && (e.other == crateId || e.entity == crateId); });
    runtime.step(1.0f, {});
    CHECK(hits == 1 && ball.position().y > 1.2f && p.count(runtime, Event::Type::Created) == 1);
    const auto hit = game.raycast({0, 10, 0}, {0, -1, 0});
    CHECK(hit && hit->entity == ball && hit->normal.y > 0.9f && std::abs(hit->distance - (10.0f - hit->point.y)) < 1e-3f);
    const auto below = game.raycast({0, 10, 0}, {0, -5, 0}, 1000.0f, ball);
    CHECK(below && below->entity == box && near3(below->point, {0, 1, 0}, 0.03f));
    const auto floor = game.raycast({50, 1, 0}, {0, -1, 0});
    CHECK(floor && !floor->entity && std::abs(floor->distance - 1.0f) < 1e-3f && !game.raycast({50, 1, 0}, {0, 1, 0}) && !game.raycast({50, 1, 0}, {0, -1, 0}, 0.5f));

    // Velocities, impulses and moving at once.
    ball.setPosition({20, 5, 0});
    ball.setVelocity({3, 0, 0});
    CHECK(near3(ball.position(), {20, 5, 0}) && near3(ball.velocity(), {3, 0, 0}));
    runtime.step(0.5f, {});
    CHECK(std::abs(ball.position().x - 21.5f) < 0.1f && ball.position().y < 4.0f);
    runtime.step(3.0f, {});
    box.applyImpulse({0, 5, 0});  // 1 kg
    CHECK(std::abs(box.velocity().y - 5.0f) < 0.2f);
    runtime.step(0.3f, {});
    CHECK(box.position().y > 1.2f);
    lampId ? game.entity(lampId).setVelocity({1, 1, 1}) : void();  // has no body: nothing happens

    // Something sleeps on a shelf. When that disappears, it falls.
    oryn::Entity shelf = game.spawn(PrimitiveType::Cube, {-20, 2, 0});
    RigidBody    fixed;
    fixed.type = RigidBody::Type::Static;
    shelf.set(fixed);
    oryn::Entity vase = game.spawn(PrimitiveType::Cube, {-20, 3.01f, 0});
    int          ends = 0;
    game.on(Event::Type::CollisionEnd, vase, [&](const Event&) { ++ends; });
    runtime.step(5.0f, {});
    CHECK(std::abs(shelf.position().y - 2.0f) < 1e-4f && std::abs(vase.position().y - 3.0f) < 0.05f && ends == 0);  // falling asleep is no end
    shelf.destroy();
    CHECK(!shelf && shelf.name().empty() && !shelf.get<RigidBody>());
    shelf.setPosition({0, 0, 0});
    runtime.step(0.2f, {});
    CHECK(ends == 1);
    runtime.step(1.5f, {});
    CHECK(std::abs(vase.position().y - 0.5f) < 0.05f && ends == 2 /* bounced once */ && p.count(runtime, Event::Type::Destroyed) == 1);

    // Parents: what is attached moves along and collides; detached, it is on its own.
    oryn::Entity top = game.spawn(PrimitiveType::Cube, {-20, 1.5f, 0});
    CHECK(top.setParent(vase) && !vase.setParent(top) && vase.children() == std::vector<oryn::Entity>({top}) && top.parent() == vase);
    vase.setPosition({-30, 4, 0});
    CHECK(near3(top.position(), {-30, 5, 0}, 0.03f));
    runtime.step(2.0f, {});
    CHECK(std::abs(vase.position().y - 0.5f) < 0.05f && std::abs(top.position().y - 1.5f) < 0.05f);
    const auto part = game.raycast({-30, 9, 0}, {0, -1, 0});
    CHECK(part && part->entity == vase && std::abs(part->point.y - 2.0f) < 0.05f);  // the body belongs to the parent
    CHECK(top.setParent({}));
    top.setVelocity({4, 0, 0});
    runtime.step(1.5f, {});
    CHECK(top.position().x > -29.0f && std::abs(top.position().y - 0.5f) < 0.1f && std::abs(vase.position().x + 30.0f) < 0.3f);

    // Copies, components and scale.
    oryn::Entity twin = game.clone(vase);
    CHECK(twin && twin.name() != vase.name() && near3(twin.position(), vase.position(), 1e-3f));
    twin.setPosition({-40, 0.5f, 0});
    twin.setScale({1, 3, 1});
    twin.setPosition({-40, 6, 0});
    twin.remove<MeshRenderer>();
    runtime.step(2.5f, {});
    CHECK(std::abs(twin.position().y - 1.5f) < 0.1f && near3(twin.scale(), {1, 3, 1}));
    CHECK(!twin.get<MeshRenderer>() && twin.get<RigidBody>()->type == RigidBody::Type::Dynamic);

    game.log("done");
    runtime.step(0.1f, {});
    CHECK(runtime.events().back().text == "done" || p.count(runtime, Event::Type::Log) == 1);
}

void testTriggers() {
    Play               p;
    const entt::entity area = p.scene.addEmpty({0, 1, 0}), ball = p.scene.add(PrimitiveType::Sphere, {0, 8, 0}), hero = p.scene.addPlayer({10, 0.5f, 0});
    p.scene.registry().emplace<RigidBody>(area).type = RigidBody::Type::Trigger;
    p.scene.transform(area).scale = {2, 2, 2};
    // An area around the player, which notices others but not the player.
    const entt::entity aura = p.scene.addEmpty({10, 1, 0});
    p.scene.registry().emplace<RigidBody>(aura).type = RigidBody::Type::Trigger;
    p.scene.transform(aura).scale = {4, 2, 4};
    p.scene.setParent(aura, hero);
    const EntityId ids[] = {p.id(area), p.id(ball), p.id(hero), p.id(aura)};

    Runtime            runtime(p.scene, p.camera);
    std::vector<Event> seen;
    for (const auto type : {Event::Type::TriggerEnter, Event::Type::TriggerExit}) runtime.game().on(type, [&](const Event& e) { seen.push_back(e); });
    runtime.step(3.0f, {});
    CHECK(seen.size() == 1 && seen[0].type == Event::Type::TriggerEnter && seen[0].entity == ids[0] && seen[0].other == ids[1]);
    CHECK(std::abs(runtime.game().entity(ids[1]).position().y - 0.5f) < 0.05f);  // fell through
    runtime.step(5.0f, {});
    CHECK(seen.size() == 1);  // still there, although it sleeps
    runtime.step(1.7f, {}, glm::vec2(-1, 0));  // the player walks there, with the area around it
    CHECK(seen.size() >= 2 && std::any_of(seen.begin(), seen.end(), [&](const Event& e) { return e.entity == ids[3] && e.other == ids[1]; }));
    CHECK(std::none_of(seen.begin(), seen.end(), [&](const Event& e) { return e.entity == ids[3] && e.other == ids[2]; }));
    seen.clear();
    runtime.game().entity(ids[1]).destroy();
    runtime.step(0.2f, {});
    CHECK(std::any_of(seen.begin(), seen.end(), [&](const Event& e) { return e.type == Event::Type::TriggerExit && e.entity == ids[0] && e.other == ids[1] && e.otherName.empty(); }));
}

// Devices to actions to players and cameras, and a game that grows far beyond its first size.
void testRuntime() {
    using S = InputSource;
    Play               p;
    const entt::entity hero = p.scene.addPlayer({0, 0.5f, 0});
    p.camera.yaw            = 0.0f;
    {
        Runtime runtime(p.scene, p.camera);
        for (int i = 0; i < 60; ++i) runtime.update(1.0f / 60.0f, with({{S::W, 1.0f}}));
        CHECK(std::abs(p.scene.transform(hero).position.z + 4.7f) < 0.1f);  // away from the camera, after a moment to get to its speed
        const float yaw = p.camera.yaw;
        runtime.update(1.0f / 60.0f, with({{S::MouseX, 50.0f}}));
        CHECK(p.camera.yaw < yaw);
        float top = 0.0f;
        for (int i = 0; i < 60; ++i) {
            runtime.update(1.0f / 60.0f, with({{S::PadA, i < 10 ? 1.0f : 0.0f}}));
            top = std::max(top, p.scene.transform(hero).position.y);
        }
        CHECK(top > 1.4f && top < 2.0f);
    }
    {
        Play    many;
        many.scene.add(PrimitiveType::Cube, {0, 0.5f, 0});
        const EntityId first = many.scene.id(many.scene.entities()[0]);
        Runtime runtime(many.scene, many.camera);
        int     ends = 0;
        runtime.step(0.3f, {});
        runtime.game().on(Event::Type::CollisionEnd, runtime.game().entity(first), [&](const Event&) { ++ends; });
        for (int i = 0; i < 1500; ++i) runtime.game().spawn(PrimitiveType::Sphere, {5.0f + float(i % 40) * 1.5f, 1.0f, float(i / 40) * 1.5f});
        runtime.game().entity(first).setVelocity({0, 0, -1});
        runtime.step(1.0f, {});
        const auto entities = runtime.game().entities();
        CHECK(entities.size() == 1501 && std::all_of(entities.begin(), entities.end(), [](const oryn::Entity& e) { return e.position().y > 0.3f && e.position().y < 0.7f; }));
        CHECK(ends == 0);  // growing is not noticed
        for (const oryn::Entity& e : entities) if (e.id() != first) oryn::Entity(e).destroy();
        runtime.step(0.1f, {});
        CHECK(many.scene.entities().size() == 1);
    }
}

}  // namespace

void testGame() {
    testInput();
    testGameApi();
    testTriggers();
    testRuntime();
    // Code that is registered runs at the start of each game.
    static int starts = 0;
    oryn::onGameStart([](oryn::Game& game) { ++starts; game.log("hello"); });
    Play    p;
    Runtime a(p.scene, p.camera), b(p.scene, p.camera);
    CHECK(starts == 2 && a.events().size() == 1 && a.events()[0].text == "hello");
}

// Very many bodies that fall onto one pile: how long a step takes, while they fall, collide and come to rest.
void benchPile() {
    constexpr int kSide = 20, kHigh = 25;
    Scene s;
    for (int i = 0; i < kSide * kSide * kHigh; ++i) {
        const int          x = i % kSide, z = i / kSide % kSide, y = i / (kSide * kSide);
        const entt::entity e = s.add(i % 3 ? PrimitiveType::Cube : PrimitiveType::Sphere, {float(x) * 1.1f + 0.07f * float(y % 5), 1.0f + float(y) * 1.2f, float(z) * 1.1f + 0.05f * float(y % 3)});
        s.registry().get_or_emplace<RigidBody>(e).type = RigidBody::Type::Dynamic;
    }
    PhysicsWorld world(s);
    for (int second = 1; second <= 12; ++second) {
        double sum = 0.0, worst = 0.0;
        for (int i = 0; i < 60; ++i) {
            const auto start = std::chrono::steady_clock::now();
            world.update(s, 1.0f / 60.0f, {});
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            sum += ms;
            worst = std::max(worst, ms);
        }
        float top = 0, low = 1; int under = 0; for (const entt::entity e : s.entities()) { const float y = s.world(e).position.y; top += y; low = std::min(low, y); under += y < 0.42f; }
        CHECK(second < 12 || (under == 0 && top > 30000.0f));  // nothing was squeezed into something else
        std::cout << "second " << second << ": " << sum / 60.0 << " ms per step, at worst " << worst << "\n";
    }
}
