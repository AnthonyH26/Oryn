// Tests of how players move: stairs, slopes, speeds, jumping, crouching, and what they push, touch and stand on.
#include "check.h"
#include "render/MeshLibrary.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace {

constexpr float kFrame = 1.0f / 60.0f;

bool close(const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < 1e-3f; }

// A scene with a player on the floor, which is 1 m high and 0.6 m wide.
struct Course {
    Scene        scene;
    entt::entity player;

    explicit Course(const glm::vec3& at = {0, 0.5f, 0}) : player(scene.addPlayer(at)) {}
    PlayerController& settings() { return *scene.find<PlayerController>(player); }
    glm::vec3         at() const { return scene.world(player).position; }
    entt::entity      block(const glm::vec3& at, const glm::vec3& size, const glm::vec3& rotation = {}, RigidBody::Type type = RigidBody::Type::Static) {
        const entt::entity e = scene.add(PrimitiveType::Cube, at);
        scene.transform(e).scale    = size;
        scene.transform(e).rotation = rotation;
        scene.find<RigidBody>(e)->type = type;
        return e;
    }
    // Calls f after every frame.
    template <typename F> void run(PhysicsWorld& world, float seconds, PlayerInput input, F&& f) {
        const int frames = static_cast<int>(seconds / kFrame + 0.5f);
        for (int i = 0; i < frames; ++i) {
            world.update(scene, kFrame, input);
            input.jump = false;
            f();
        }
    }
    void run(PhysicsWorld& world, float seconds, const PlayerInput& input = {}) { run(world, seconds, input, [] {}); }
};

const PlayerInput kEast{{1, 0, 0}}, kWest{{-1, 0, 0}};

void testStairs() {
    Course c;
    for (int i = 0; i < 10; ++i) c.block({2.0f + 0.3f * float(i) + 2.0f, 0.1f * float(i + 1), 0}, {4.0f, 0.2f * float(i + 1), 3});  // up to y = 2 at x = 4.7
    c.settings().moveSpeed = 3.0f;
    PhysicsWorld world(c.scene);
    CHECK(world.grounded(c.scene, c.player));  // from the start
    int   lost = 0;
    float last = c.at().y, most = 0.0f;
    const auto watch = [&] {
        lost += !world.grounded(c.scene, c.player);
        most = std::max(most, std::abs(c.at().y - last));
        last = c.at().y;
    };
    c.run(world, 2.0f, kEast, watch);
    CHECK(std::abs(c.at().y - 2.5f) < 0.03f && std::abs(c.at().x - 5.9f) < 0.2f);  // not slower than on flat ground
    c.run(world, 2.0f, kWest, watch);
    CHECK(std::abs(c.at().y - 0.5f) < 0.03f && c.at().x < 1.0f);
    CHECK(lost == 0 && most < 0.1f);  // glides, although the steps are 0.2 m high

    Course high;
    high.block({3, 0.25f, 0}, {2, 0.5f, 3});
    PhysicsWorld wall(high.scene);
    high.run(wall, 1.0f, kEast);
    CHECK(high.at().x < 1.75f && std::abs(high.at().y - 0.5f) < 0.02f);
    high.settings().stepHeight = 0.6f;  // takes effect at once
    high.run(wall, 0.4f, kEast);
    CHECK(high.at().x > 2.5f && high.at().y > 0.9f);
}

// Players with a skeleton are capsules, which touch edges with their round end.
void testCapsuleOnStairs() {
    Scene              scene;
    std::string        error;
    const int          id = MeshLibrary::load(files::toUtf8(files::toPath(TEST_DATA_DIR) / "../../assets/characters/mannequin.glb"), error);
    const entt::entity e  = scene.addModel(id, {0, 0, 0});
    CHECK(id >= 0 && animation::setUpPlayer(scene, e));
    for (int i = 0; i < 8; ++i) {
        const entt::entity step = scene.add(PrimitiveType::Cube, {2.0f + 0.35f * float(i) + 2.0f, 0.09f * float(i + 1), 0});
        scene.transform(step).scale        = {4.0f, 0.18f * float(i + 1), 3};
        scene.find<RigidBody>(step)->type = RigidBody::Type::Static;
    }
    Camera      camera;
    const float height = scene.transform(e).position.y;
    Runtime     game(scene, camera);
    int         lost = 0;
    for (const float speed : {1.0f, -1.0f, 0.2f, -0.2f}) {
        const int frames = static_cast<int>(1.1f / std::abs(speed) * 60.0f);
        for (int i = 0; i < frames; ++i) {
            game.step(kFrame, {}, glm::vec2(speed, 0));
            lost += animation::current(scene, e) != "Move";
        }
        CHECK(std::abs(scene.transform(e).position.y - height - (speed > 0.0f ? 1.44f : 0.0f)) < 0.05f);
    }
    CHECK(lost == 0);

    // Stairs take hardly longer than flat ground.
    scene.transform(e).position = {0, height, 0};
    game.changed(e);
    game.step(1.0f, {}, glm::vec2(1, 0));
    CHECK(scene.transform(e).position.x > 4.9f);
}

void testSlopes() {
    {  // Up, over the top and down again without taking off, at the same speed as elsewhere.
        Course c;
        c.block({3, 0, 0}, {8, 1, 3}, {0, 0, 30});
        c.block({3 + 2 * 3.2141f, 0, 0}, {8, 1, 3}, {0, 0, -30});
        c.settings().moveSpeed = 4.0f;
        PhysicsWorld world(c.scene);
        int   lost = 0;
        float top  = 0.0f;
        c.run(world, 3.0f, kEast, [&] { lost += !world.grounded(c.scene, c.player); top = std::max(top, c.at().y); });
        CHECK(lost == 0);
        CHECK(top > 2.0f);
    }
    {  // Stands still on a slope of 40 degrees, and slides down one of 60, which it cannot climb.
        Course c({0, 2.0f, 0});
        c.block({0, 0, 0}, {10, 1, 4}, {0, 0, 40});
        PhysicsWorld world(c.scene);
        c.run(world, 1.0f);
        const glm::vec3 before = c.at();
        c.run(world, 2.0f);
        CHECK(world.grounded(c.scene, c.player) && glm::distance(c.at(), before) < 0.01f);
        c.run(world, 1.0f, {{0.3f, 0, 0}});
        CHECK(std::abs(c.at().x - before.x - 1.5f) < 0.1f && std::abs(c.at().y - before.y - 1.5f * std::tan(glm::radians(40.0f))) < 0.1f);

        Course s({0, 3.0f, 0});
        s.block({0, 0, 0}, {10, 1, 4}, {0, 0, 60});
        PhysicsWorld steep(s.scene);
        s.run(steep, 3.0f);
        CHECK(s.at().y < 0.6f && s.at().x < -0.9f);
        const float x = s.at().x;
        s.run(steep, 2.0f, kEast);
        CHECK(s.at().y < 1.0f && s.at().x < x + 1.0f);
        s.settings().maxSlope = 70.0f;
        s.run(steep, 1.0f, {{0.3f, 0, 0}});
        CHECK(s.at().y > 1.2f);
    }
}

void testJumps() {
    // Pressing jump a little too early or too late still works, but only a little.
    for (const auto& [ahead, again] : {std::pair{0.08f, true}, {0.3f, false}}) {
        Course       c;
        PhysicsWorld world(c.scene);
        c.run(world, 0.1f);
        const float flight = 2.0f * std::sqrt(2.0f * 1.2f / 9.81f);
        float       top    = 0.0f;
        c.run(world, flight - ahead, {{}, true}, [&] { top = std::max(top, c.at().y); });
        CHECK(std::abs(top - 1.7f) < 0.03f);
        c.run(world, ahead + 0.1f, {{}, true});
        c.run(world, 0.2f);
        CHECK((c.at().y > 1.0f) == again);
    }
    for (const auto& [late, works] : {std::pair{0.07f, true}, {0.2f, false}}) {
        Course c({0, 3.5f, 0});
        c.block({0, 1.5f, 0}, {2, 3, 2});
        PhysicsWorld world(c.scene);
        for (int i = 0; i < 120 && world.grounded(c.scene, c.player); ++i) c.run(world, kFrame, kEast);
        CHECK(c.at().x > 1.0f && c.at().x < 1.6f);
        c.run(world, late, kEast);
        float top = 0.0f;
        c.run(world, 0.5f, {{1, 0, 0}, true}, [&] { top = std::max(top, c.at().y); });
        CHECK((top > 4.0f) == works);
        c.run(world, 0.1f, {{1, 0, 0}, true});  // not twice
        CHECK(!works || world.velocity(c.scene, c.player).y < 0.5f);
    }
    {  // A ceiling ends the jump.
        Course c;
        c.block({0, 1.75f, 0}, {4, 0.5f, 4});
        PhysicsWorld world(c.scene);
        c.run(world, 0.1f);
        float top = 0.0f;
        c.run(world, 0.6f, {{}, true}, [&] { top = std::max(top, c.at().y); });
        CHECK(top < 1.01f && top > 0.95f && world.grounded(c.scene, c.player));
    }
}

void testSpeeds() {
    Course c;
    c.settings().acceleration = 20.0f;
    PhysicsWorld world(c.scene);
    const auto   speed = [&] { return world.velocity(c.scene, c.player).x; };
    c.run(world, 0.1f, kEast);
    CHECK(std::abs(speed() - 2.0f) < 0.1f);
    c.run(world, 0.5f, kEast);
    CHECK(std::abs(speed() - 5.0f) < 0.01f);
    PlayerInput input = kEast;
    input.sprint      = true;
    c.run(world, 0.5f, input);
    CHECK(std::abs(speed() - 8.0f) < 0.01f);
    input        = kEast;
    input.crouch = true;
    c.run(world, 0.5f, input);
    CHECK(std::abs(speed() - 2.0f) < 0.01f && world.crouching(c.scene, c.player));
    input      = kEast;
    input.walk = true;
    c.run(world, 0.5f, input);
    CHECK(std::abs(speed() - 1.5f) < 0.01f && !world.crouching(c.scene, c.player));
    c.run(world, 0.2f);
    CHECK(speed() == 0.0f);

    for (const float control : {0.0f, 1.0f}) {  // in the air
        c.settings().airControl = control;
        c.run(world, 0.5f, kEast);
        c.run(world, 0.1f, {{1, 0, 0}, true});
        c.run(world, 0.2f);
        CHECK(std::abs(speed() - 5.0f) < 0.01f);  // letting go doesn't stop it
        c.run(world, 0.2f, kWest);
        CHECK(std::abs(speed() - (control > 0.0f ? 1.0f : 5.0f)) < 0.4f);
        c.run(world, 1.0f);
    }
    // Walking against a wall is no movement, and there is no speed left over from it.
    c.block({c.at().x + 2.0f, 1, 0}, {1, 2, 9});
    PhysicsWorld walled(c.scene);
    c.run(walled, 1.0f, kEast);
    CHECK(glm::length(walled.velocity(c.scene, c.player)) < 0.05f && walled.grounded(c.scene, c.player));
}

void testCrouching() {
    Course c;
    c.block({4, 1.3f, 0}, {4, 1, 6});  // its lower side is at 0.8
    PlayerInput low = kEast;
    low.crouch      = true;
    PhysicsWorld world(c.scene);
    c.run(world, 1.0f, kEast);
    CHECK(c.at().x < 1.8f);
    c.run(world, 1.2f, low);
    CHECK(c.at().x > 2.5f && c.at().x < 5.5f && std::abs(c.at().y - 0.5f) < 0.02f && std::abs(world.lowered(c.scene, c.player) - 0.35f) < 0.01f);
    c.run(world, 0.3f);
    CHECK(world.crouching(c.scene, c.player));  // no room to stand up
    world.refresh(c.scene, c.player);           // even if the body is made again
    c.run(world, 0.1f);
    CHECK(world.crouching(c.scene, c.player) && std::abs(c.at().y - 0.5f) < 0.02f);
    c.run(world, 2.5f, kEast);
    CHECK(c.at().x > 6.0f && !world.crouching(c.scene, c.player));
    c.run(world, 1.0f);
    CHECK(world.lowered(c.scene, c.player) == 0.0f);

    // What it wears can be hit and goes down with it, but does not stop it.
    Course             h;
    const entt::entity hat = h.block({0, 1.1f, 0}, {0.6f, 0.2f, 0.6f});
    h.scene.setParent(hat, h.player);
    h.block({4, 1.6f, 0}, {4, 1, 6});  // at 1.1; it is 1.2 with the hat
    PhysicsWorld hatted(h.scene);
    const auto   top = [&] {
        const auto hit = hatted.raycast(h.scene, {h.at().x, 5, 0}, {0, -1, 0}, 10, entt::null);
        return hit && hit->entity == h.player ? hit->point.y : 0.0f;
    };
    CHECK(std::abs(top() - 1.2f) < 0.03f);
    h.run(hatted, 0.2f, {{}, false, false, true});
    CHECK(std::abs(top() - 0.85f) < 0.03f);
    h.run(hatted, 2.0f, kEast);
    CHECK(h.at().x > 7.0f && std::abs(top() - 1.2f) < 0.03f && std::abs(h.at().y - 0.5f) < 0.01f);
}

void testOtherBodies() {
    {  // Pushes what is light enough, and is stopped by the rest.
        Course             c;
        const entt::entity light = c.block({2, 0.5f, 0}, {1, 1, 1}, {}, RigidBody::Type::Dynamic), heavy = c.block({2, 0.5f, 20}, {1, 1, 1}, {}, RigidBody::Type::Dynamic);
        c.scene.find<RigidBody>(light)->mass = 10.0f;
        c.scene.find<RigidBody>(heavy)->mass = 5000.0f;
        PhysicsWorld world(c.scene);
        c.run(world, 1.5f, kEast);
        CHECK(c.scene.transform(light).position.x > 3.0f && c.at().x > 2.0f);
        c.scene.transform(c.player).position = {0, 0.5f, 20};
        world.moved(c.scene, c.player);
        CHECK(close(c.at(), {0, 0.5f, 20}));
        c.run(world, 1.0f, kEast);
        CHECK(c.scene.transform(heavy).position.x < 2.02f && c.at().x < 1.25f);
    }
    {  // Something that came to rest on its head falls when it walks away.
        Course             c;
        const entt::entity box = c.block({0, 1.6f, 0}, {0.8f, 0.4f, 0.8f}, {}, RigidBody::Type::Dynamic);
        PhysicsWorld       world(c.scene);
        c.run(world, 3.0f);
        const glm::vec3 rests = c.scene.transform(box).position;
        CHECK(rests.y > 1.1f && c.at().y > 0.45f && glm::length(glm::vec2(rests.x, rests.z)) < 0.02f);
        float top = 0.0f;
        c.run(world, 0.7f, {{}, true}, [&] { top = std::max(top, c.at().y); });  // as heavy as the player, but it does not nail it to the ground
        CHECK(top > 0.55f);
        c.scene.transform(box).position = rests;
        c.scene.transform(box).rotation = {};
        world.moved(c.scene, box);
        c.run(world, 2.0f);
        CHECK(c.scene.transform(box).position.y > 1.1f);
        c.run(world, 2.0f, kEast);
        CHECK(c.scene.transform(box).position.y < 0.5f && c.at().x > 9.5f);
    }
    {  // Goes along with what it stands on, jumps off with its speed, and can be thrown.
        Course             c({0, 1.5f, 0});
        const entt::entity raft = c.block({0, 0.5f, 0}, {4, 1, 4}, {}, RigidBody::Type::Dynamic);
        c.scene.find<RigidBody>(raft)->mass = 1000.0f;
        PhysicsWorld world(c.scene);
        c.run(world, 0.2f);
        c.run(world, 1.0f, {}, [&] { world.setVelocity(c.scene, raft, {2, 0, 0}); });
        CHECK(std::abs(c.at().x - c.scene.transform(raft).position.x) < 0.15f && c.at().x > 1.7f && world.grounded(c.scene, c.player));
        world.setVelocity(c.scene, c.player, {0, 6, 3});
        c.run(world, 0.3f);
        CHECK(c.at().y > 2.5f && c.at().z > 0.8f && !world.grounded(c.scene, c.player));
        const glm::vec3 before = world.velocity(c.scene, c.player);
        world.refresh(c.scene, c.player);
        CHECK(close(world.velocity(c.scene, c.player), before));
        c.scene.transform(c.player).rotation.y = 90.0f;  // turning it does not hold it up
        world.moved(c.scene, c.player);
        CHECK(close(world.velocity(c.scene, c.player), before));
        world.applyImpulse(c.scene, c.player, {0, 10, 0}, std::nullopt);
        CHECK(std::abs(world.velocity(c.scene, c.player).y - before.y - 10.0f) < 0.01f);  // 1 kg
    }
    {  // Players don't walk through each other, and every contact begins and ends once.
        Course             c;
        const entt::entity wall = c.block({3, 1, 0}, {1, 2, 3}), other = c.scene.addPlayer({0, 0.5f, -3});
        const entt::entity area = c.block({1.2f, 1, 0}, {0.5f, 2, 2}, {}, RigidBody::Type::Trigger);
        PhysicsWorld       world(c.scene);
        std::vector<Contact> seen;
        const auto           watch = [&] { seen.insert(seen.end(), world.contacts().begin(), world.contacts().end()); };
        const auto           count = [&](entt::entity x, bool begins) {
            const EntityId a = c.scene.id(c.player), b = x == entt::null ? 0 : c.scene.id(x);
            return std::count_if(seen.begin(), seen.end(), [&](const Contact& k) { return k.begins == begins && ((k.a == a && k.b == b) || (k.a == b && k.b == a)); });
        };
        c.run(world, 1.5f, kEast, watch);
        CHECK(c.at().x < 2.25f && count(wall, true) == 1 && count(wall, false) == 0 && count(entt::null, true) == 1 && count(entt::null, false) == 0);
        CHECK(count(area, true) == 1 && count(area, false) == 1);
        const auto hit = std::find_if(seen.begin(), seen.end(), [&](const Contact& k) { return k.b == c.scene.id(wall) || k.a == c.scene.id(wall); });
        CHECK(hit != seen.end() && hit->speed > 4.0f && std::abs(hit->normal.x) > 0.9f && std::abs(hit->point.x - 2.5f) < 0.05f);
        c.run(world, 0.5f, kWest, watch);
        CHECK(count(wall, false) == 1);
        const auto ray = world.raycast(c.scene, {c.at().x, 5, 0}, {0, -1, 0}, 10, entt::null);
        CHECK(ray && ray->entity == c.player);
        // Towards each other.
        c.scene.find<PlayerController>(other)->moveSpeed = 0.0f;
        c.run(world, 0.1f);
        c.scene.transform(c.player).position = {0, 0.5f, 0};
        world.moved(c.scene, c.player);
        c.scene.transform(other).position = {0, 0.5f, -3};
        world.moved(c.scene, other);
        c.run(world, 1.0f, {{0, 0, -1}}, watch);
        CHECK(glm::distance(c.at(), c.scene.world(other).position) > 0.59f && c.at().z < -2.2f && count(other, true) == 1);
        world.remove(c.scene, other);
        c.scene.remove(other);
        c.run(world, 0.5f, {{0, 0, -1}}, watch);
        CHECK(c.at().z < -3.5f);
    }
}

// The view stays on the near side of walls, and the settings of cameras do what they say.
void testCameras() {
    using S = InputSource;
    for (const bool without : {false, true}) {  // a camera in the scene, and the view that circles the player
        Course c;
        c.block({0, 2, 2}, {8, 4, 0.2f});
        entt::entity view = entt::null;
        if (!without) view = c.scene.addCamera(GameCamera::Mode::ThirdPerson, {{0, 2, 5}, {}, glm::vec3(1.0f)});
        Camera  camera;
        Runtime game(c.scene, camera);
        camera.yaw = 0.0f, camera.pitch = 0.2f;
        game.step(1.0f, {});
        CHECK(camera.position().z < 1.9f && camera.position().z > 1.2f && camera.position().y > 0.5f);
        game.step(1.0f, {}, glm::vec2(0, -1));
        const float back = camera.position().z - c.at().z;
        CHECK(back > 4.0f || camera.position().z < 1.9f);
        camera.yaw = glm::radians(180.0f);
        game.step(2.0f, {});
        CHECK(c.at().z - camera.position().z > 4.0f);  // room on the other side
        camera.pitch = glm::radians(-60.0f);           // not through the floor
        game.step(0.5f, {});
        CHECK(camera.position().y > 0.1f);
        if (without) continue;
        c.scene.find<GameCamera>(view)->avoidWalls = false;
        camera.pitch                               = glm::radians(-60.0f);
        game.step(0.1f, {});
        CHECK(camera.position().y < -1.0f);
    }
    Course             c;
    const entt::entity view   = c.scene.addCamera(GameCamera::Mode::FirstPerson, {});
    GameCamera&        eyes   = *c.scene.find<GameCamera>(view);
    Camera             camera;
    Runtime            game(c.scene, camera);
    RawInput           mouse{};
    mouse[static_cast<size_t>(S::MouseX)] = 10.0f, mouse[static_cast<size_t>(S::MouseY)] = 5.0f;
    const auto turned = [&] {
        const glm::vec2 was(camera.yaw, camera.pitch);
        game.update(kFrame, mouse);
        const glm::vec2 by = glm::vec2(camera.yaw, camera.pitch) - was;
        camera.yaw = was.x, camera.pitch = was.y;
        return by;
    };
    const glm::vec2 usual = turned();
    CHECK(usual.x < 0.0f && usual.y > 0.0f);
    eyes.sensitivity = 2.0f;
    eyes.invertY     = true;
    const glm::vec2 other = turned();
    CHECK(std::abs(other.x - 2.0f * usual.x) < 1e-5f && std::abs(other.y + 2.0f * usual.y) < 1e-5f);
    const float high = camera.position().y;
    game.step(1.0f, {{"Crouch", {1, 0}}});
    CHECK(std::abs(high - camera.position().y - 0.35f) < 0.01f && game.game().find(c.scene.name(c.player)).crouching());
}

void testFiles() {
    Course c;
    PlayerController& p = c.settings();
    p = {1, 2, 3, 4, 5, 0.6f, 7, 0.08f, 0.09f, 0.5f, 0.11f, 12, 13, 14};
    const entt::entity view = c.scene.addCamera(GameCamera::Mode::ThirdPerson, {});
    GameCamera&        g    = *c.scene.find<GameCamera>(view);
    g.sensitivity = 0.5f, g.invertX = g.invertY = true, g.avoidWalls = false, g.focus = c.scene.id(c.player);
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "character";
    std::filesystem::create_directories(dir);
    Camera      camera;
    SceneState  loaded;
    std::string message;
    CHECK(saveScene((dir / "a.scene").string(), c.scene.state(), camera, message) && loadScene((dir / "a.scene").string(), loaded, camera, message));
    Scene again;
    again.load(loaded);
    CHECK(*again.find<PlayerController>(again.entities()[0]) == p && *again.find<GameCamera>(again.entities()[1]) == g);
}

}  // namespace

void testCharacter() {
    testStairs();
    testCapsuleOnStairs();
    testSlopes();
    testJumps();
    testSpeeds();
    testCrouching();
    testOtherBodies();
    testCameras();
    testFiles();
}

// How long moving many players takes: engine_tests benchCharacters. Not one of the automatic tests, as it depends on the computer.
void benchCharacters() {
    using Clock = std::chrono::steady_clock;
    for (const int side : {8, 16, 32}) {
        Scene scene;
        for (int i = 0; i < side * side; ++i) scene.addPlayer({float(i % side) * 1.5f, 0.5f, float(i / side) * 1.5f});
        for (int i = 0; i < 200; ++i) {
            const entt::entity e = scene.add(PrimitiveType::Cube, {float(i % 20) * 3.0f, 0.1f, float(i / 20) * 5.0f + 0.7f});
            scene.transform(e).scale        = {1, 0.2f, 1};
            scene.find<RigidBody>(e)->type = RigidBody::Type::Static;
        }
        PhysicsWorld world(scene);
        for (int i = 0; i < 30; ++i) world.update(scene, kFrame, kEast);
        const auto start = Clock::now();
        for (int i = 0; i < 240; ++i) world.update(scene, kFrame, i / 60 % 2 ? kEast : kWest);
        std::printf("%d players: %.3f ms per step\n", side * side, std::chrono::duration<double, std::milli>(Clock::now() - start).count() / 240);
    }
}
