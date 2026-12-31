// Tests of the building blocks of games: joints, collision layers, navigation and particles.
#include "check.h"
#include "core/Jobs.h"
#include "navigation/NavMesh.h"
#include "particles/Particles.h"
#include "physics/BodyOutlines.h"
#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>

using oryn::Event;

namespace {

bool near1(float a, float b, float limit) {
    if (std::abs(a - b) <= limit) return true;
    std::cerr << "  " << a << " is not " << b << "\n";
    return false;
}

struct World {
    Scene  scene;
    Camera camera;

    entt::entity box(const glm::vec3& at, const glm::vec3& size, RigidBody::Type type = RigidBody::Type::Dynamic, float mass = 1.0f) {
        const entt::entity e              = scene.add(PrimitiveType::Cube, at);
        scene.transform(e).scale          = size;
        scene.find<RigidBody>(e)->type    = type;
        scene.find<RigidBody>(e)->mass    = mass;
        return e;
    }
    Joint& joint(entt::entity e, Joint::Type type, entt::entity target = entt::null) {
        Joint j;
        j.type   = type;
        j.target = target == entt::null ? 0 : scene.id(target);
        return scene.registry().emplace_or_replace<Joint>(e, j);
    }
    size_t count(const Runtime& r, Event::Type type) { return static_cast<size_t>(std::count_if(r.events().begin(), r.events().end(), [&](const Event& e) { return e.type == type; })); }
};

void testHinge() {
    World              w;
    const entt::entity door = w.box({0, 1.2f, 0}, {1, 2, 0.1f}, RigidBody::Type::Dynamic, 20.0f);
    Joint&             j    = w.joint(door, Joint::Type::Hinge);
    j.anchor  = {-0.5f, 0, 0};
    j.limited = true;
    j.min     = 0.0f;
    j.max     = 90.0f;
    const EntityId id = w.scene.id(door);
    Runtime        runtime(w.scene, w.camera);
    oryn::Entity   e = runtime.game().entity(id);
    runtime.step(1.0f);
    CHECK(near1(e.position().y, 1.2f, 0.01f) && near1(e.jointPosition(), 0.0f, 0.5f));  // it hangs there
    // Pushed at its free edge, it swings around the other one, up to the limit.
    e.applyImpulse({0, 0, -60.0f}, e.position() + glm::vec3(0.5f, 0, 0));
    runtime.step(1.5f);
    CHECK(near1(e.jointPosition(), 90.0f, 25.0f));
    const glm::vec3 edge = e.position() + e.rotation() * glm::vec3(-0.5f, 0, 0);
    CHECK(glm::distance(edge, glm::vec3(-0.5f, 1.2f, 0)) < 0.02f);

    // Game code opens and closes it, and the angle is that from the start, however often the body is made again.
    Joint motor = *e.get<Joint>();
    motor.motor = Joint::Motor::Position;
    motor.goal  = 60.0f;
    motor.damping = 1.0f;
    e.set(motor);
    runtime.step(2.0f);
    CHECK(near1(e.jointPosition(), 60.0f, 1.0f));
    RigidBody body = *e.get<RigidBody>();
    body.friction  = 0.1f;
    e.set(body);
    e.setScale({1, 2, 0.2f});
    runtime.step(0.5f);
    CHECK(near1(e.jointPosition(), 60.0f, 1.0f));
    motor.goal = 0.0f;
    e.set(motor);
    runtime.step(2.0f);
    CHECK(near1(e.jointPosition(), 0.0f, 1.0f) && near1(e.rotation().y, 0.0f, 0.01f));
    e.remove<Joint>();
    runtime.step(1.0f);
    CHECK(e.position().y < 1.05f && e.jointPosition() == 0.0f);  // fell down
}

// A motor swings as often per second as it is told, whatever the body looks like and wherever it is held.
void testMotors() {
    const auto swing = [](const glm::vec3& size, const glm::vec3& anchor, Joint::Type type, float damping, float goal, bool free = false) {
        World w;
        w.scene.environment.gravity = 0.0f;
        const entt::entity frame = free ? w.box({0, 5, 3}, {1, 1, 1}, RigidBody::Type::Dynamic, 4.0f) : entt::entity{entt::null};
        const entt::entity door  = w.box({0, 5, 0}, size, RigidBody::Type::Dynamic, 20.0f);
        Joint&             j     = w.joint(door, type, frame);
        j.anchor                 = anchor;
        j.motor                  = Joint::Motor::Position;
        j.goal                   = goal;
        j.damping                = damping;
        const EntityId id        = w.scene.id(door);
        Runtime        runtime(w.scene, w.camera);
        const oryn::Entity e     = runtime.game().entity(id);
        float          most = 0.0f, when = 0.0f;
        for (int i = 1; i <= 120; ++i) {
            runtime.step(1.0f / 60.0f);
            if (e.jointPosition() / goal > most) most = e.jointPosition() / goal, when = static_cast<float>(i) / 60.0f;
        }
        return glm::vec3(most, when, e.jointPosition() / goal);
    };
    using T = Joint::Type;
    // With 2 swings per second and a damping of 0.5, it goes up to 16 % too far after 0.29 s.
    const auto good = [&](const glm::vec3& r) { return near1(r.x, 1.13f, 0.05f) && near1(r.y, 0.29f, 0.05f) && near1(r.z, 1.0f, 0.01f); };
    CHECK(good(swing({1, 2, 0.08f}, {-0.5f, 0, 0}, T::Hinge, 0.5f, 90.0f)));
    CHECK(good(swing({1, 2, 0.08f}, {0, 0, 0}, T::Hinge, 0.5f, 90.0f)));
    CHECK(good(swing({0.25f, 0.3f, 0.02f}, {-0.125f, 0, 0}, T::Hinge, 0.5f, 90.0f)));
    CHECK(good(swing({1, 2, 0.08f}, {-1.5f, 0.6f, 0}, T::Hinge, 0.5f, 45.0f)));
    CHECK(good(swing({1, 2, 0.08f}, {0.5f, 1.0f, 0}, T::Slider, 0.5f, 1.0f)));
    // Without swinging past its goal.
    CHECK(swing({1, 2, 0.08f}, {-0.5f, 0, 0}, T::Hinge, 1.0f, 90.0f).x < 1.01f);
    const glm::vec3 both = swing({1, 2, 0.08f}, {-0.5f, 0, 0}, T::Slider, 1.0f, 0.5f, true);
    CHECK(both.x < 1.02f && near1(both.z, 1.0f, 0.02f));
}

void testShapeKinds() {
    using S = RigidBody::Shape;
    // How high something comes to rest that falls on the floor.
    const auto rest = [](S shape, const glm::vec3& size, const glm::vec3& at, int axis = 1, PrimitiveType mesh = PrimitiveType::Cube) {
        World              w;
        const entt::entity e = w.scene.add(mesh, {0, 2, 0});
        w.scene.transform(e).scale = {1, 2, 1};
        RigidBody& b = *w.scene.find<RigidBody>(e);
        b.type = RigidBody::Type::Dynamic, b.shape = shape, b.shapeSize = size, b.shapeOffset = at, b.shapeAxis = axis, b.bounciness = 0.0f;
        b.lockTurn = glm::bvec3(true);
        const EntityId id = w.scene.id(e);
        Runtime        r(w.scene, w.camera);
        r.step(2.0f);
        return r.game().entity(id).position().y;
    };
    CHECK(near1(rest(S::Mesh, {1, 1, 1}, {0, 0, 0}), 1.0f, 0.03f));
    CHECK(near1(rest(S::Box, {1, 0.5f, 1}, {0, 0, 0}), 0.5f, 0.03f));
    CHECK(near1(rest(S::Box, {1, 0.5f, 1}, {0, 0.25f, 0}), 0.0f, 0.03f));  // its upper half
    CHECK(near1(rest(S::Sphere, {0.5f, 0.5f, 0.5f}, {0, 0, 0}), 0.5f, 0.03f));  // as large as the longest side
    CHECK(near1(rest(S::Capsule, {1, 1, 1}, {0, 0, 0}), 1.0f, 0.03f));
    CHECK(near1(rest(S::Capsule, {2, 0.25f, 0.5f}, {0, 0, 0}, 0), 0.25f, 0.03f));  // lies along X
    CHECK(near1(rest(S::Cylinder, {0.5f, 1, 0.5f}, {0, 0, 0}), 1.0f, 0.03f));
    CHECK(near1(rest(S::Cylinder, {0.5f, 0.25f, 2}, {0, 0, 0}, 2), 0.25f, 0.03f));
    CHECK(near1(rest(S::Hull, {1, 0.5f, 1}, {0, 0, 0}, 1, PrimitiveType::Cylinder), 0.5f, 0.04f));

    // A sphere rolls down a slope, on which the same thing as a box stays. A trigger area can be round, too.
    for (const S shape : {S::Box, S::Sphere}) {
        World              w;
        const entt::entity slope = w.box({0, 0, 0}, {30, 1, 30}, RigidBody::Type::Static), thing = w.box({0, 1.2f, 0}, {1, 1, 1});
        w.scene.environment.groundCollision   = false;
        w.scene.transform(slope).rotation     = {0, 0, 10};
        w.scene.transform(thing).rotation     = {0, 0, 10};
        w.scene.find<RigidBody>(thing)->shape = shape;
        const EntityId id = w.scene.id(thing);
        Runtime        r(w.scene, w.camera);
        r.step(2.0f);
        CHECK((r.game().entity(id).position().x < -1.0f) == (shape == S::Sphere));
    }
    World              w;
    const entt::entity area = w.box({0, 1, 0}, {4, 4, 4}, RigidBody::Type::Trigger), corner = w.box({1.7f, 0.2f, 1.7f}, {0.3f, 0.3f, 0.3f}), middle = w.box({1.5f, 0.2f, 0}, {0.3f, 0.3f, 0.3f});
    w.scene.find<RigidBody>(area)->shape = S::Sphere;
    const EntityId in = w.scene.id(middle), out = w.scene.id(corner);
    {
        Runtime r(w.scene, w.camera);
        r.step(0.5f);
        CHECK(w.count(r, Event::Type::TriggerEnter) == 1);
        CHECK(std::any_of(r.events().begin(), r.events().end(), [&](const Event& e) { return e.type == Event::Type::TriggerEnter && (e.other == in || e.entity == in); }));
        CHECK(std::none_of(r.events().begin(), r.events().end(), [&](const Event& e) { return e.type == Event::Type::TriggerEnter && e.other == out; }));
        // Changed while playing: now it is as large as it looks.
        oryn::Entity a    = r.game().entity(w.scene.id(area));
        RigidBody    body = *a.get<RigidBody>();
        body.shape        = S::Box;
        a.set(body);
        r.step(0.2f);
        CHECK(std::any_of(r.events().begin(), r.events().end(), [&](const Event& e) { return e.type == Event::Type::TriggerEnter && (e.other == out || e.entity == out); }));
    }

    // A player with a shape of its own, which also crouches with it.
    World              p;
    const entt::entity player = p.box({0, 1, 0}, {1, 2, 1});
    p.scene.registry().emplace<PlayerController>(player);
    p.scene.find<RigidBody>(player)->shape     = S::Capsule;
    p.scene.find<RigidBody>(player)->shapeSize = {0.5f, 1, 0.5f};
    p.box({0, 1, -3}, {0.4f, 2, 0.4f}, RigidBody::Type::Static);
    const EntityId id = p.scene.id(player);
    p.box({-0.75f, 1, -2}, {0.8f, 2, 0.4f}, RigidBody::Type::Static), p.box({0.75f, 1, -2}, {0.8f, 2, 0.4f}, RigidBody::Type::Static);
    Runtime r(p.scene, p.camera);
    r.step(1.0f, {}, glm::vec2(0, -1));
    CHECK(near1(r.game().entity(id).position().z, -2.55f, 0.1f));  // through a gap of 0.7 m, up to the post
}

void testLocks() {
    World              w;
    const entt::entity flat = w.box({0, 5, 0}, {1, 1, 1}), upright = w.box({4, 1, 0}, {0.5f, 2, 0.5f}), fixed = w.box({8, 3, 0}, {1, 1, 1}), slab = w.box({0, 0.5f, 6}, {6, 1, 1}, RigidBody::Type::Static);
    w.scene.transform(slab).rotation             = {20, 0, 0};
    w.scene.find<RigidBody>(flat)->lockMove      = {false, false, true};
    w.scene.find<RigidBody>(flat)->lockTurn      = {true, true, false};
    w.scene.find<RigidBody>(upright)->lockTurn   = {true, false, true};
    w.scene.find<RigidBody>(fixed)->lockMove     = w.scene.find<RigidBody>(fixed)->lockTurn = glm::bvec3(true);
    const EntityId a = w.scene.id(flat), b = w.scene.id(upright), c = w.scene.id(fixed);
    Runtime        r(w.scene, w.camera);
    oryn::Entity   f = r.game().entity(a), u = r.game().entity(b), x = r.game().entity(c);
    f.setVelocity({1, 0, 5});
    u.applyImpulse({3, 0, 2}, u.position() + glm::vec3(0, 0.9f, 0));
    x.setVelocity({3, 3, 3}), x.applyImpulse({5, 5, 5});
    r.step(1.0f);
    CHECK(near1(f.position().z, 0.0f, 1e-3f) && f.position().x > 0.5f && f.position().y < 1.5f && f.velocity().z == 0.0f);
    CHECK(near1(glm::dot(u.rotation() * glm::vec3(0, 1, 0), glm::vec3(0, 1, 0)), 1.0f, 1e-4f) && u.position().x > 4.05f);
    CHECK(glm::distance(x.position(), glm::vec3(8, 3, 0)) < 1e-4f && x.velocity() == glm::vec3(0.0f));
    // Free again.
    RigidBody body = *x.get<RigidBody>();
    body.lockMove  = {true, false, true};
    x.set(body);
    r.step(1.0f);
    CHECK(near1(x.position().y, 0.5f, 0.05f) && near1(x.position().x, 8.0f, 1e-3f));
}

void testOutlines() {
    World              w;
    const entt::entity box = w.box({0, 1, 0}, {1, 1, 1}, RigidBody::Type::Static), ball = w.box({3, 1, 0}, {1, 1, 1});
    w.scene.find<RigidBody>(ball)->shape = RigidBody::Shape::Sphere;
    const entt::entity ramp = w.scene.add(PrimitiveType::Cylinder, {-3, 1, 0});
    w.scene.find<RigidBody>(ramp)->type = RigidBody::Type::Static, w.scene.find<RigidBody>(ramp)->shape = RigidBody::Shape::Hull;
    const glm::mat4        all = glm::scale(glm::mat4(1.0f), glm::vec3(0.01f, 0.01f, 0.01f)) * glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, 50));
    BodyOutlines           outlines;
    std::vector<DebugLine> lines;
    outlines.collect(w.scene, nullptr, all, lines, box);
    CHECK(lines.size() == 12);
    for (const DebugLine& l : lines) for (const glm::vec3& p : {l.from, l.to}) {
        const glm::vec3 d = glm::abs(p - glm::vec3(0, 1, 0));
        CHECK(glm::all(glm::lessThan(glm::abs(d - 0.5f), glm::vec3(1e-3f))));
    }
    lines.clear();
    outlines.collect(w.scene, nullptr, all, lines, ball);
    CHECK(lines.size() == 96);
    for (const DebugLine& l : lines) CHECK(near1(glm::distance(l.from, glm::vec3(3, 1, 0)), 0.5f, 1e-3f));
    lines.clear();
    outlines.collect(w.scene, nullptr, all, lines, ramp);
    CHECK(lines.size() > 40 && lines.size() < 400);  // a hull, without the lines across its flat ends
    lines.clear();
    outlines.collect(w.scene, nullptr, all, lines);
    CHECK(lines.size() > 150);
    lines.clear();
    outlines.collect(w.scene, nullptr, glm::translate(glm::mat4(1.0f), glm::vec3(100, 0, 0)), lines);  // nothing in the picture
    CHECK(lines.empty());

    // Too many: boxes instead, and never more than so many.
    World many;  // all at once, as adding them one by one takes long
    many.scene.find<RigidBody>(many.box({0, 0, 0}, {0.5f, 0.5f, 0.5f}))->shape = RigidBody::Shape::Sphere;
    SceneState state = many.scene.state();
    for (int i = 1; i < 6000; ++i) {
        EntityData d              = state.entities[0];
        d.id                      = state.entities[0].id + static_cast<EntityId>(i);
        d.transform.position      = {static_cast<float>(i % 80) - 40.0f, 0.0f, static_cast<float>(i / 80) - 40.0f};
        state.entities.push_back(std::move(d));
    }
    many.scene.load(std::move(state));
    lines.clear();
    const auto begin = std::chrono::steady_clock::now();
    outlines.collect(many.scene, nullptr, all, lines);
    std::cerr << "  outlines of 6000 bodies: " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() << " ms, " << lines.size() << " lines\n";
    CHECK(lines.size() > 100000 && lines.size() <= BodyOutlines::kMaxLines);
}

// The ground that others walk on knows the shapes, too: a tree is only in the way with its trunk.
void testShapesInTheWay() {
    for (const bool trunk : {false, true}) {
        World              w;
        const entt::entity tree = w.box({0, 2, 0}, {6, 4, 6}, RigidBody::Type::Static);
        if (trunk) {
            RigidBody& b = *w.scene.find<RigidBody>(tree);
            b.shape = RigidBody::Shape::Cylinder, b.shapeSize = {0.1f, 1, 0.1f};
        }
        NavMesh ground;
        ground.update(w.scene);
        const NavMesh::Path path = ground.path({-8, 0, 1.5f}, {8, 0, 1.5f});
        float               length = 0.0f;
        for (size_t i = 1; i < path.points.size(); ++i) length += glm::distance(path.points[i - 1], path.points[i]);
        CHECK(path.complete && (trunk ? length < 16.2f : length > 16.5f));
    }
}

void testShapeFiles() {
    SceneState  state, back;
    EntityData  e;
    RigidBody   b;
    b.shape = RigidBody::Shape::Capsule, b.shapeSize = {0.5f, 1, 0.25f}, b.shapeOffset = {0, -0.25f, 0}, b.shapeAxis = 2;
    b.lockMove = {false, false, true}, b.lockTurn = {true, false, true};
    e.id = 1, e.name = "Log", e.get<RigidBody>() = b;
    state.entities.push_back(e);
    std::string warning;
    auto        j = SceneJson::toJson(state, {});
    const auto  text = j.dump();
    SceneJson::read(j, back, std::filesystem::path(), warning);
    CHECK(back.entities.size() == 1 && back.entities[0].get<RigidBody>() == b);
    CHECK(text.find("\"lockTurn\":\"xz\"") != std::string::npos && text.find("\"shapeAxis\":\"z\"") != std::string::npos);
}

// A model of 100,000 triangles collides with far fewer, or who walks against it would stop the game. It is still where one sees it, and thin rails are still there.
void testDetailedShapes() {
    const auto dir = std::filesystem::temp_directory_path() / "oryn_detailed_shapes";
    std::filesystem::create_directories(dir);
    // Tubes along Y whose radius depends on the height, from -1 to 1.
    const auto tubes = [&](const char* name, int count, float apart, int sides, int rings, const std::function<float(float)>& radius) {
        std::ofstream out(dir / name);
        for (int t = 0; t < count; ++t) for (int r = 0; r <= rings; ++r) for (int s = 0; s < sides; ++s) {
            const float y = -1.0f + 2.0f * static_cast<float>(r) / static_cast<float>(rings), a = 6.2831853f * static_cast<float>(s) / static_cast<float>(sides);
            out << "v " << (static_cast<float>(t) - 0.5f * static_cast<float>(count - 1)) * apart + radius(y) * std::cos(a) << ' ' << y << ' ' << radius(y) * std::sin(a) << '\n';
        }
        for (int t = 0; t < count; ++t) for (int r = 0; r < rings; ++r) for (int s = 0; s < sides; ++s) {
            const int first = 1 + (t * (rings + 1) + r) * sides, a = first + s, b = first + (s + 1) % sides;
            out << "f " << a << ' ' << a + sides << ' ' << b + sides << ' ' << b << '\n';
        }
        out.close();
        std::string error;
        const int   id = MeshLibrary::load(MeshLibrary::toUtf8(dir / name), error);
        CHECK(id >= 0 && MeshLibrary::get(id).data.indices.size() / 3 >= 90'000);
        return id;
    };
    const auto check = [&](int id, float longest, const std::function<void(Runtime&)>& rays) {
        World              w;
        const entt::entity e = w.scene.addModel(id, {0, 0, 0});
        w.scene.environment.groundCollision = false;
        w.scene.transform(e) = {};
        w.scene.transform(e).scale = glm::vec3(longest);
        RigidBody still;
        still.type = RigidBody::Type::Static;
        w.scene.registry().emplace_or_replace<RigidBody>(e, still);
        std::vector<DebugLine> lines;
        BodyOutlines           outlines;
        outlines.collect(w.scene, nullptr, glm::mat4(1.0f), lines, e);
        std::cout << "  detailed shape: " << lines.size() << " lines\n";
        CHECK(!lines.empty() && lines.size() < 30'000);  // of 135,000 or more
        Runtime runtime(w.scene, w.camera);
        runtime.step(0.1f);
        rays(runtime);
    };
    check(tubes("ball.obj", 1, 0.0f, 300, 160, [](float y) { return std::sqrt(std::max(1.0f - y * y, 0.0f)); }), 2.0f, [](Runtime& r) {
        for (int i = 0; i < 100; ++i) {
            const float     y = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / 100.0f, a = 2.4f * static_cast<float>(i), side = std::sqrt(1.0f - y * y);
            const glm::vec3 out(side * std::cos(a), y, side * std::sin(a));
            const auto      hit = r.game().raycast(out * 3.0f, -out, 5.0f);
            CHECK(hit && near1(glm::length(hit->point), 1.0f, 0.015f));
        }
    });
    check(tubes("rails.obj", 40, 0.12f, 24, 60, [](float) { return 0.02f; }), 0.12f * 39.0f + 0.04f, [](Runtime& r) {
        for (int i = 0; i < 40; ++i) for (const float y : {-0.9f, -0.3f, 0.02f, 0.5f, 0.95f}) {
            const float x   = (static_cast<float>(i) - 19.5f) * 0.12f;
            const auto  hit = r.game().raycast({x, y, 2}, {0, 0, -1}, 5.0f);
            CHECK(hit && near1(hit->point.z, 0.02f, 0.015f));
        }
    });
}

void testOtherJoints() {
    {  // A chain that hangs from something fixed, and is not torn by other things that change.
        World              w;
        const entt::entity hook = w.box({0, 5, 0}, glm::vec3(0.2f), RigidBody::Type::Static);
        entt::entity       last = hook;
        std::vector<EntityId> links;
        for (int i = 0; i < 6; ++i) {
            const entt::entity link = w.box({0.3f + 0.3f * static_cast<float>(i), 5, 0}, {0.3f, 0.05f, 0.05f}, RigidBody::Type::Dynamic, 0.5f);
            w.joint(link, Joint::Type::Ball, last).anchor = {i ? -0.15f : -0.3f, 0, 0};
            links.push_back(w.scene.id(link));
            last = link;
        }
        Runtime runtime(w.scene, w.camera);
        runtime.step(0.5f);
        oryn::Entity end = runtime.game().entity(links.back());
        CHECK(end.position().y < 4.8f);
        runtime.step(9.0f);
        CHECK(near1(end.position().y, 5.0f - 0.3f * 6 + 0.0f, 0.3f));
        for (size_t i = 1; i < links.size(); ++i) {
            CHECK(glm::distance(runtime.game().entity(links[i]).position(), runtime.game().entity(links[i - 1]).position()) < 0.33f);
        }
        runtime.game().entity(links[2]).destroy();  // the rest falls
        runtime.step(2.0f);
        CHECK(end.position().y < 1.0f && runtime.game().entity(links[1]).position().y > 4.0f);
    }
    {  // A lift, and a drawer that is pulled back by a spring.
        World              w;
        const entt::entity lift = w.box({0, 1, 0}, {2, 0.2f, 2}, RigidBody::Type::Dynamic, 50.0f);
        Joint&             j    = w.joint(lift, Joint::Type::Slider);
        j.limited = true, j.max = 3.0f, j.motor = Joint::Motor::Speed, j.speed = 1.0f;
        const EntityId id = w.scene.id(lift), crate = w.scene.id(w.box({0, 1.6f, 0}, glm::vec3(1.0f), RigidBody::Type::Dynamic, 10.0f));
        Runtime        runtime(w.scene, w.camera);
        oryn::Entity   e = runtime.game().entity(id);
        runtime.step(1.0f);
        CHECK(near1(e.jointPosition(), 1.0f, 0.1f) && near1(e.position().y, 2.0f, 0.1f) && near1(runtime.game().entity(crate).position().y, 2.6f, 0.15f));
        runtime.step(4.0f);
        CHECK(near1(e.jointPosition(), 3.0f, 0.05f));
        Joint down = *e.get<Joint>();
        down.speed = -2.0f;
        e.set(down);
        runtime.step(3.0f);
        CHECK(near1(e.jointPosition(), 0.0f, 0.05f));
    }
    {  // Springs and rods.
        World              w;
        const entt::entity a = w.box({0, 2, 0}, glm::vec3(0.5f)), b = w.box({3, 2, 0}, glm::vec3(0.5f));
        Joint&             s = w.joint(a, Joint::Type::Spring);
        s.targetAnchor = {0, 5, 0};
        s.stiffness    = 1.0f;
        s.damping      = 0.2f;
        Joint& rod     = w.joint(b, Joint::Type::Spring);
        rod.targetAnchor = {3, 5, 0};
        rod.stiffness    = 0.0f;
        const EntityId ia = w.scene.id(a), ib = w.scene.id(b);
        Runtime        runtime(w.scene, w.camera);
        runtime.step(0.5f);
        CHECK(runtime.game().entity(ia).position().y < 1.9f && near1(runtime.game().entity(ib).position().y, 2.0f, 0.01f));
        runtime.step(9.5f);
        // At rest it hangs lower by g / (2 pi f)^2.
        CHECK(near1(runtime.game().entity(ia).position().y, 2.0f - 9.81f / (4.0f * 9.8696f), 0.02f) && near1(runtime.game().entity(ia).jointPosition(), 3.25f, 0.02f));
    }
}

void testBreaking() {
    World              w;
    const entt::entity beam = w.box({0, 5, 0}, glm::vec3(0.4f), RigidBody::Type::Static);
    const entt::entity lamp = w.box({0, 4, 0}, glm::vec3(0.4f), RigidBody::Type::Dynamic, 2.0f);
    w.joint(lamp, Joint::Type::Fixed, beam).breakForce = 200.0f;
    const EntityId id = w.scene.id(lamp);
    Runtime        runtime(w.scene, w.camera);
    oryn::Entity   e = runtime.game().entity(id);
    std::vector<Event> broken;
    runtime.game().on(Event::Type::JointBreak, [&](const Event& x) { broken.push_back(x); });
    runtime.step(1.0f);
    CHECK(broken.empty() && near1(e.position().y, 4.0f, 0.01f));  // its weight alone is 20 N
    e.applyImpulse({0, -20.0f, 0});  // 1200 N for one step
    runtime.step(1.0f);
    CHECK(broken.size() == 1 && broken[0].entity == id && broken[0].name == "Cube 2" && broken[0].otherName == "Cube 1" && !e.get<Joint>() && e.position().y < 1.0f);
}

// A car: a body and four wheels that drive it. The wheels overlap with the body.
void testCar() {
    World              w;
    const entt::entity car = w.box({0, 0.6f, 0}, {1.6f, 0.4f, 3}, RigidBody::Type::Dynamic, 200.0f);
    std::vector<EntityId> wheels;
    for (const float x : {-0.8f, 0.8f}) for (const float z : {-1.1f, 1.1f}) {
        const entt::entity wheel = w.scene.add(PrimitiveType::Cylinder, {x, 0.4f, z});
        w.scene.transform(wheel).scale    = {0.8f, 0.3f, 0.8f};
        w.scene.transform(wheel).rotation = {0, 0, 90};  // the axis of a cylinder is Y
        w.scene.find<RigidBody>(wheel)->type = RigidBody::Type::Dynamic;
        w.scene.find<RigidBody>(wheel)->mass = 15.0f;
        w.scene.find<RigidBody>(wheel)->friction = 1.0f;
        Joint& j = w.joint(wheel, Joint::Type::Hinge, car);
        j.motor  = Joint::Motor::Speed;
        j.speed  = 360.0f;  // around -X of the world
        j.force  = 200.0f;
        wheels.push_back(w.scene.id(wheel));
    }
    const EntityId id = w.scene.id(car);
    Runtime        runtime(w.scene, w.camera);
    runtime.step(4.0f);
    const oryn::Entity e = runtime.game().entity(id);
    // 360 degrees per second with a radius of 0.4 m.
    CHECK(near1(std::abs(e.velocity().z), 2.51f, 0.3f) && near1(e.position().y, 0.6f, 0.05f) && std::abs(e.position().x) < 0.3f);
    CHECK(w.count(runtime, Event::Type::CollisionBegin) == 4);  // only the wheels with the floor
}

void testLayers() {
    CollisionLayers layers;
    layers.names = {"Default", "Player", "Debris"};
    layers.setCollide("Debris", "Player", false);
    layers.setCollide("Debris", "Debris", false);
    layers.setCollide("Debris", "Debris", false);
    CHECK(!layers.collide("Player", "Debris") && !layers.collide("Debris", "Player") && layers.collide("Player", "Player") && layers.apart.size() == 2);
    // In files and for agents.
    CollisionLayers read;
    SceneJson::read(SceneJson::toJson(layers), read);
    CHECK(read == layers);
    SceneJson::read({{"Ghost", {"Default", "Ghost"}}, {"Player", nullptr}}, read);
    CHECK(read.names == std::vector<std::string>({"Default", "Debris", "Ghost"}) && !read.collide("Default", "Ghost") && read.collide("Debris", "Ghost") && read.apart.size() == 3);
    for (const SceneJson::json bad : {SceneJson::json{{"Default", nullptr}}, SceneJson::json{{"A", {"nobody"}}}, SceneJson::json{{"", SceneJson::json::array()}}}) {
        bool            failed = false;
        CollisionLayers x;
        try { SceneJson::read(bad, x); } catch (const std::exception&) { failed = true; }
        CHECK(failed);
    }

    World w;
    w.scene.environment.collision = layers;
    auto layer = [&](entt::entity e, const char* name) { w.scene.find<RigidBody>(e)->layer = name; return w.scene.id(e); };
    // Debris falls through other debris and through the player, but not through the platform or the floor.
    w.box({0, 1, 0}, {2, 0.2f, 2}, RigidBody::Type::Static);
    const entt::entity player = w.scene.addPlayer({0, 2.2f, 0});
    if (!w.scene.has<RigidBody>(player)) w.scene.registry().emplace<RigidBody>(player);
    layer(player, "Player");
    const EntityId     playerId = w.scene.id(player);
    const EntityId     one = layer(w.box({0, 4, 0}, glm::vec3(0.3f)), "Debris"), two = layer(w.box({0, 5, 0}, glm::vec3(0.3f)), "Debris");
    const EntityId     beside = layer(w.box({5, 2, 0}, glm::vec3(0.3f)), "Debris");
    const EntityId     lost = layer(w.box({0.7f, 3, 0.7f}, glm::vec3(0.3f)), "No such layer");  // like Default
    // A trigger that only sees the player.
    const entt::entity area = w.box({0, 2, 0}, glm::vec3(3.0f), RigidBody::Type::Trigger);
    layer(area, "Debris");
    w.scene.environment.collision.setCollide("Debris", "Default", true);
    Runtime runtime(w.scene, w.camera);
    runtime.step(2.0f);
    oryn::Game& game = runtime.game();
    CHECK(near1(game.entity(one).position().y, 1.25f, 0.02f) && near1(game.entity(two).position().y, 1.25f, 0.02f) && near1(game.entity(beside).position().y, 0.15f, 0.02f));
    CHECK(glm::distance(game.entity(playerId).position(), glm::vec3(0, game.entity(playerId).position().y, 0)) < 0.05f && near1(game.entity(lost).position().y, 1.25f, 0.02f));
    for (const Event& e : runtime.events()) if (e.type == Event::Type::TriggerEnter) CHECK(e.other == lost);
    CHECK(w.count(runtime, Event::Type::TriggerEnter) == 1);
    // Rays can look for some layers only. The layer can change during the game.
    const auto hit = [&](const std::vector<std::string>& in) { const auto h = game.raycast({0, 10, 0}, {0, -1, 0}, 100.0f, {}, in); return h ? h->entity.id() : 0; };
    CHECK(hit({}) == playerId && (hit({"Debris"}) == one || hit({"Debris"}) == two) && hit({"Player"}) == playerId && hit({"Nothing"}) == 0 && hit({"Default", "Player"}) == playerId);
    RigidBody body = *game.entity(one).get<RigidBody>();
    body.layer     = "Default";
    game.entity(one).set(body);
    game.entity(one).setPosition({0, 6, 0});
    runtime.step(2.0f);
    CHECK(game.entity(one).position().y < 0.3f || game.entity(one).position().y > 1.4f);  // on the other or on the player, or rolled off
}

void testSaving() {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "blocks";
    std::filesystem::create_directories(dir);
    World              w;
    const entt::entity a = w.box({0, 1, 0}, glm::vec3(1.0f), RigidBody::Type::Static), b = w.box({1, 1, 0}, glm::vec3(1.0f));
    w.scene.find<RigidBody>(b)->layer = "Debris";
    w.scene.environment.collision.names.push_back("Debris");
    w.scene.environment.collision.setCollide("Debris", "Debris", false);
    for (const Joint::Type type : {Joint::Type::Fixed, Joint::Type::Hinge, Joint::Type::Slider, Joint::Type::Ball, Joint::Type::Spring}) {
        Joint& j = w.joint(b, type, a);
        j.anchor = {0.5f, 0, 0}, j.breakForce = 7.0f, j.collide = true;
        if (type == Joint::Type::Hinge) j.axis = {1, 0, 0}, j.limited = true, j.min = -10, j.max = 20, j.motor = Joint::Motor::Position, j.goal = 5, j.force = 3, j.stiffness = 4, j.damping = 0.1f;
        if (type == Joint::Type::Slider) j.motor = Joint::Motor::Speed, j.speed = 2, j.friction = 1;
        if (type == Joint::Type::Spring) j.targetAnchor = {0, 1, 0}, j.length = 2, j.stiffness = 1;
        SceneState  loaded;
        std::string message;
        CHECK(saveScene((dir / "joints.scene").string(), w.scene.state(), w.camera, message) && loadScene((dir / "joints.scene").string(), loaded, w.camera, message) && message.empty());
        CHECK(loaded == w.scene.state());
    }
    // Copies refer to the copy where that was copied, too.
    const entt::entity group = w.scene.addEmpty({0, 0, 0});
    CHECK(w.scene.setParent(a, group) && w.scene.setParent(b, group));
    const entt::entity copy = w.scene.duplicate(group);
    const Joint*       j    = w.scene.find<Joint>(w.scene.subtree(copy)[2]);
    CHECK(j && j->target == w.scene.id(w.scene.subtree(copy)[1]));
}

// ---- Navigation ----

struct Walk : World {
    entt::entity walker(const glm::vec3& at, float speed = 3.5f) {
        const entt::entity e     = scene.add(PrimitiveType::Cylinder, at + glm::vec3(0, 0.9f, 0));
        scene.transform(e).scale = {0.8f, 1.8f, 0.8f};
        Navigator n;
        n.speed = speed;
        scene.registry().emplace<Navigator>(e, n);
        return e;
    }
};
float length(const std::vector<glm::vec3>& path) {
    float sum = 0.0f;
    for (size_t i = 1; i < path.size(); ++i) sum += glm::distance(path[i - 1], path[i]);
    return sum;
}

void testGround() {
    Walk w;
    // A wall with a gap at one end, and a platform with a ramp.
    w.box({0, 1, 0}, {10, 2, 0.5f}, RigidBody::Type::Static);
    w.box({20, 1.0f, 0}, {4, 2, 4}, RigidBody::Type::Static);
    const entt::entity ramp      = w.box({15.36f, 0.9f, 0}, {6, 0.2f, 2}, RigidBody::Type::Static);
    w.scene.transform(ramp).rotation = {0, 0, 20};
    w.box({0, 0.5f, 5}, glm::vec3(1), RigidBody::Type::Dynamic);  // in nobody's way for good
    NavMesh mesh;
    CHECK(mesh.update(w.scene) && !mesh.update(w.scene));
    const auto around = mesh.path({0, 0, -3}, {0, 0, 3});
    CHECK(around.complete && around.points.size() >= 4 && near1(length(around.points), 2 * std::hypot(5.4f, 2.4f) + 1.1f, 0.6f));
    for (const glm::vec3& p : around.points) CHECK(near1(p.y, 0.0f, 0.15f));
    CHECK(mesh.path({3, 0, 5}, {-3, 0, 5}).points.size() == 2 && mesh.clear({3, 0, 5}, {-3, 0, 5}) && !mesh.clear({0, 0, -3}, {0, 0, 3}));
    const auto up = mesh.path({10, 0, 0}, {20, 2, 0});
    CHECK(up.complete && near1(up.points.back().y, 2.0f, 0.15f) && length(up.points) < 11.5f);
    CHECK(!mesh.path({0, 0, -3}, {0, 1, 0}).complete);  // in the wall
    CHECK(!mesh.path({0, 0, -3}, {5000, 0, 0}).complete && mesh.path({5000, 0, 0}, {0, 0, 3}).points.empty());
    CHECK(mesh.nearest({0, 0.2f, 0.3f}) && mesh.nearest({0, 0.2f, 0.3f})->z > 0.55f && !mesh.nearest({500, 0, 0}));
    // Only the tiles change that have to: the wall gets longer, then goes away.
    const entt::entity wall = w.scene.entities()[0];
    w.scene.transform(wall).scale.x = 14;
    CHECK(mesh.update(w.scene) && length(mesh.path({0, 0, -3}, {0, 0, 3}).points) > length(around.points) + 2.0f);
    w.scene.remove(wall);
    CHECK(mesh.update(w.scene) && mesh.path({0, 0, -3}, {0, 0, 3}).points.size() == 2);
    // Too steep, and too high to step on.
    w.scene.environment.navigation.slope = 10.0f;
    CHECK(mesh.update(w.scene) && !mesh.path({10, 0, 0}, {20, 2, 0}).complete);
    // Without a floor, there is only what is built.
    w.scene.environment.groundCollision = false;
    CHECK(mesh.update(w.scene) && mesh.path({0, 0, -3}, {0, 0, 3}).points.empty() && mesh.nearest({20, 2, 0}));
    uint32_t seed = 1;
    for (int i = 0; i < 50; ++i) {
        const auto p = mesh.randomPlace({20, 2, 0}, 1.0f, [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / 16777216.0f; });
        CHECK(p && glm::distance(glm::vec2(p->x, p->z), glm::vec2(20, 0)) < 1.05f && near1(p->y, 2.0f, 0.15f));
    }
    CHECK(!mesh.triangles({20, 2, 0}, 5.0f).empty() && mesh.triangles({200, 2, 0}, 5.0f).empty());
}

// A lot that is new comes in portions, first what is near, with the same result in the end.
void testGroundInParts() {
    Walk    w;
    NavMesh parts;
    w.box({150, 0.5f, 150}, glm::vec3(1), RigidBody::Type::Static), w.box({-150, 0.5f, -150}, glm::vec3(1), RigidBody::Type::Static);
    CHECK(parts.update(w.scene, 4) && !parts.pending());  // all of it the first time
    for (int i = 0; i < 200; ++i) w.box({float(i % 20) * 12.0f - 114.0f, 1, float(i / 20) * 20.0f - 90.0f}, {8, 2, 1}, RigidBody::Type::Static);
    const glm::vec3 near[] = {{-114, 0, -90}};
    CHECK(parts.update(w.scene, 6, near) && parts.pending());
    CHECK(!parts.clear({-114, 0, -92}, {-114, 0, -88}) && parts.clear({114, 0, 88}, {114, 0, 92}));  // there already, and not yet
    w.box({114, 1, 110}, {20, 2, 1}, RigidBody::Type::Static);  // something else in between
    CHECK(parts.update(w.scene, 6, near) && parts.pending());
    int more = 0;
    while (parts.build(6, near)) ++more;
    CHECK(more > 3 && !parts.pending() && !parts.update(w.scene, 6) && !parts.clear({114, 0, 88}, {114, 0, 92}) && !parts.clear({114, 0, 108}, {114, 0, 112}));
    NavMesh whole;
    CHECK(whole.update(w.scene) && whole.info().tiles == parts.info().tiles && whole.info().triangles == parts.info().triangles);
    const auto a = whole.path({-120, 0, -100}, {120, 0, 100}), b = parts.path({-120, 0, -100}, {120, 0, 100});
    CHECK(a.complete && b.complete && std::abs(length(a.points) - length(b.points)) < 1.0f);

    // In a game: somebody goes to a place far away while a lot is new, and gets there.
    const EntityId id = w.scene.id(w.walker({-120, 0, -100}));
    Runtime        runtime(w.scene, w.camera);
    runtime.step(0.2f);
    for (int i = 0; i < 100; ++i) {
        EntityData d;
        d.transform.position = {-118.0f + float(i % 10) * 24.0f, 1.0f, -80.0f + float(i / 10) * 20.0f};
        d.transform.scale    = {4, 2, 1};
        d.get<MeshRenderer>().emplace();
        d.get<RigidBody>().emplace().type = RigidBody::Type::Static;
        runtime.game().spawn(d);
    }
    oryn::Entity e = runtime.game().entity(id);
    e.goTo({-60, 0, -40});
    runtime.step(60.0f);
    CHECK(!e.navigating() && glm::distance(glm::vec2(e.position().x, e.position().z), glm::vec2(-60, -40)) < 1.0f);
}

void testWalking() {
    {  // Around a wall, up a ramp, with an event at the end.
        Walk w;
        w.box({0, 1, 0}, {10, 2, 0.5f}, RigidBody::Type::Static);
        const EntityId id = w.scene.id(w.walker({0, 0, -3}));
        Runtime        runtime(w.scene, w.camera);
        oryn::Entity   e = runtime.game().entity(id);
        runtime.step(0.2f);
        CHECK(!e.navigating() && glm::distance(e.position(), glm::vec3(0, 0.9f, -3)) < 0.05f);
        CHECK(e.goTo({0, 0, 3}) && e.navigating() && runtime.navigators().way(id).size() >= 3);
        runtime.step(1.0f, {{"Move", {1, 0}}, {"Jump", {1, 0}}});  // the keyboard is not for it
        CHECK(glm::length(e.velocity()) > 3.0f && e.position().y < 1.0f);
        const glm::vec3 looks = e.rotation() * glm::vec3(0, 0, 1);
        CHECK(glm::dot(looks, glm::normalize(e.velocity())) > 0.95f);
        runtime.step(5.0f);
        CHECK(!e.navigating() && glm::distance(e.position(), glm::vec3(0, 0.9f, 3)) < 0.45f && w.count(runtime, Event::Type::Arrive) == 1);
        // A door closes: the way there is gone, so it goes as near as it can.
        w.count(runtime, Event::Type::Arrive);
        for (const glm::vec3& at : {glm::vec3(20, 1, -2), glm::vec3(20, 1, 2)}) {
            EntityData d;
            d.transform.position = at, d.transform.scale = {4.5f, 2, 0.5f};
            d.get<RigidBody>().emplace().type = RigidBody::Type::Static;
            runtime.game().spawn(d);
        }
        for (const glm::vec3& at : {glm::vec3(18, 1, 0), glm::vec3(22, 1, 0)}) {
            EntityData d;
            d.transform.position = at, d.transform.scale = {0.5f, 2, 4.5f};
            d.get<RigidBody>().emplace().type = RigidBody::Type::Static;
            runtime.game().spawn(d);
        }
        CHECK(!e.goTo({20, 0, 0}) && runtime.game().findPath(e.position(), {20, 0, 0}).empty() && runtime.game().findPath(e.position(), {15, 0, 0}).size() >= 2);
        runtime.step(9.0f);
        CHECK(!e.navigating() && runtime.events().back().type == Event::Type::Arrive && runtime.events().back().text == "unreachable" && near1(e.position().x, 17.3f, 0.6f));
        e.goTo({0, 0, 3});
        runtime.step(1.0f);
        e.stop();
        runtime.step(0.5f);
        CHECK(!e.navigating() && glm::length(e.velocity()) < 0.1f);
    }
    {  // Follows a player who walks on, and waits beside.
        Walk               w;
        const entt::entity player = w.scene.addPlayer({0, 1, 0}), dog = w.walker({-6, 0, 0}, 6.0f);
        w.scene.find<Navigator>(dog)->target       = w.scene.id(player);
        w.scene.find<Navigator>(dog)->stopDistance = 1.5f;
        const EntityId id = w.scene.id(dog), playerId = w.scene.id(player);
        Runtime        runtime(w.scene, w.camera);
        oryn::Entity   e = runtime.game().entity(id), p = runtime.game().entity(playerId);
        const auto     distance = [&] { return glm::distance(glm::vec2(e.position().x, e.position().z), glm::vec2(p.position().x, p.position().z)); };
        runtime.step(2.0f);
        CHECK(near1(distance(), 1.5f, 0.3f) && w.count(runtime, Event::Type::Arrive) == 1);
        runtime.step(3.0f, {}, glm::vec2(0, 1));
        CHECK(p.position().z > 10.0f && distance() < 4.0f && e.navigating());
        runtime.step(2.0f);
        CHECK(near1(distance(), 1.5f, 0.4f) && !e.navigating() && w.count(runtime, Event::Type::Arrive) >= 2);
        CHECK(w.scene.has<PlayerController>(w.scene.findById(playerId)));
    }
    {  // Two groups that walk through each other keep apart, and everybody arrives.
        Walk                  w;
        std::vector<EntityId> all;
        for (int i = 0; i < 12; ++i) all.push_back(w.scene.id(w.walker({i % 2 ? -8.0f : 8.0f, 0, (i / 2) * 1.2f - 3.0f})));
        Runtime runtime(w.scene, w.camera);
        for (size_t i = 0; i < all.size(); ++i) runtime.game().entity(all[i]).goTo({i % 2 ? 8.0f : -8.0f, 0, static_cast<float>(i / 2) * 1.2f - 3.0f});
        float nearest = 1e9f;
        for (int step = 0; step < 100; ++step) {
            runtime.step(0.1f);
            for (size_t i = 0; i < all.size(); ++i) for (size_t k = 0; k < i; ++k) {
                nearest = std::min(nearest, glm::distance(runtime.game().entity(all[i]).position(), runtime.game().entity(all[k]).position()));
            }
        }
        CHECK(w.count(runtime, Event::Type::Arrive) == all.size() && nearest > 0.7f);
        for (size_t i = 0; i < all.size(); ++i) CHECK(std::abs(runtime.game().entity(all[i]).position().x - (i % 2 ? 8.0f : -8.0f)) < 0.6f);
    }
}

}  // namespace

void testNavigation() {
    testGround();
    testGroundInParts();
    testWalking();
}

void benchNavigation() {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); };
    Walk w;
    uint32_t seed = 7;
    const auto random = [&](float a, float b) { seed = seed * 1664525u + 1013904223u; return a + (b - a) * float(seed >> 8) / 16777216.0f; };
    // How well they get past each other at the end of a wall: one who goes to the other side, and one who comes from there, to the first one or elsewhere.
    for (const bool follows : {false, true}) {
        float sum = 0.0f, worst = 0.0f;
        for (int i = 0; i < 200; ++i) {
            Walk m;
            m.box({0, 1, 0}, {10, 2, 0.5f}, RigidBody::Type::Static);
            const entt::entity a = m.walker({random(-1, 1), 0, random(-4, -2)}), b = m.walker({random(1, 4), 0, random(3, 7)});
            const EntityId     ia = m.scene.id(a), ib = m.scene.id(b);
            if (follows) m.scene.find<Navigator>(b)->target = ia;
            Runtime r(m.scene, m.camera);
            r.game().entity(ia).goTo({random(-1, 1), 0, random(2, 4)});
            if (!follows) r.game().entity(ib).goTo({random(-1, 1), 0, random(-4, -2)});
            float time = 0.0f;
            while (time < 30.0f && (r.game().entity(ia).navigating() || (!follows && r.game().entity(ib).navigating()))) r.step(0.1f), time += 0.1f;
            sum += time, worst = std::max(worst, time);
        }
        std::cout << "two who meet at a corner" << (follows ? ", one follows the other: " : ": ") << sum / 200.0f << " s until they are there, at worst " << worst << " s\n";
    }
    for (int i = 0; i < 3000; ++i) w.box({random(-150, 150), 1, random(-150, 150)}, {random(0.5f, 6), 2, random(0.5f, 6)}, RigidBody::Type::Static);
    NavMesh    mesh;
    auto       start = Clock::now();
    mesh.update(w.scene);
    const auto info = mesh.info();
    std::cout << "ground of 340 x 340 m with 3000 obstacles: " << ms(start) << " ms, " << info.tiles << " tiles, " << info.triangles << " triangles\n";
    w.scene.transform(w.scene.entities()[5]).position.x += 0.5f;
    start = Clock::now();
    mesh.update(w.scene);
    std::cout << "one obstacle moved: " << ms(start) << " ms\n";
    {  // like an area that arrives
        const auto before = w.scene.state();
        for (int i = 0; i < 1000; ++i) w.box({random(-150, 150), 1, random(-150, 150)}, {random(0.5f, 6), 2, random(0.5f, 6)}, RigidBody::Type::Static);
        start        = Clock::now();
        double worst = 0.0;
        int    parts = 1;
        mesh.update(w.scene, static_cast<size_t>(jobs::threads()));
        for (worst = ms(start); mesh.pending(); ++parts) start = Clock::now(), mesh.build(static_cast<size_t>(jobs::threads())), worst = std::max(worst, ms(start));
        std::cout << "1000 more obstacles at once: " << parts << " frames, at worst " << worst << " ms; ";
        w.scene.setState(before, 0);
        start = Clock::now();
        mesh.update(w.scene);
        std::cout << ms(start) << " ms if all is done in one\n";
    }
    start = Clock::now();
    int complete = 0;
    for (int i = 0; i < 500; ++i) complete += mesh.path({random(-140, 140), 0, random(-140, 140)}, {random(-140, 140), 0, random(-140, 140)}).complete;
    std::cout << "a path across it: " << ms(start) / 500 << " ms, " << complete << " of 500 complete\n";
    std::vector<EntityId> all;
    for (int i = 0; i < 300; ++i) {
        const auto at = mesh.nearest({random(-60, 60), 0, random(-60, 60)}, 8.0f);
        if (at) all.push_back(w.scene.id(w.walker(*at)));
    }
    Runtime runtime(w.scene, w.camera);
    for (const EntityId id : all) runtime.game().entity(id).goTo({random(-60, 60), 0, random(-60, 60)});
    start = Clock::now();
    runtime.step(5.0f);
    const double with = ms(start) / 300;
    int going = 0;
    for (const EntityId id : all) going += runtime.game().entity(id).navigating();
    for (const EntityId id : all) runtime.game().entity(id).stop();
    start = Clock::now();
    runtime.step(2.0f);
    std::cout << all.size() << " walkers: " << with << " ms for each step, " << ms(start) / 120 << " ms while they stand; " << going << " still on their way after 5 s\n";
}

void testShapes() {
    testShapeKinds();
    testLocks();
    testOutlines();
    testShapesInTheWay();
    testShapeFiles();
    testDetailedShapes();
}

void testJoints() {
    testHinge();
    testMotors();
    testOtherJoints();
    testBreaking();
    testCar();
    testLayers();
    testSaving();
}

// ---- Particles ----

namespace {

struct Emitters {
    Scene     scene;
    Particles particles;

    ParticleEmitter& add(ParticleEmitter::Effect effect = ParticleEmitter::Effect::Sparks) {
        return *scene.find<ParticleEmitter>(scene.addEffect(effect, {1.0f, 2.0f, 3.0f}));
    }
    // What the GPU relies on. Returns how many were born.
    uint64_t check(const Particles::Frame& f, float life = 1e9f) {
        uint64_t born = 0;
        CHECK(f.draws.size() == f.emitters.size());
        for (size_t i = 0; i < f.emitters.size(); ++i) {
            const Particles::Emitter& e = f.emitters[i];
            CHECK(e.ring.y >= 64 && (e.ring.y & (e.ring.y - 1)) == 0 && e.ring.w > 0 && e.ring.w <= e.ring.y && e.ring.x + e.ring.y <= f.places);
            for (size_t k = 0; k < i; ++k) CHECK(e.ring.x + e.ring.y <= f.emitters[k].ring.x || f.emitters[k].ring.x + f.emitters[k].ring.y <= e.ring.x);
            uint32_t next = 0;
            for (uint32_t b = e.extra.x; b < e.extra.x + e.extra.y; ++b) {
                const Particles::Birth& x = f.births.at(b);
                CHECK(x.which.x >= next && x.which.y > 0 && x.from.w >= x.to.w - 1e-4f && x.to.w >= -1e-4f && x.from.w <= life + 0.05f);
                next = x.which.x + x.which.y;
                born += x.which.y;
            }
            CHECK(next == 0 || next == e.ring.w);
        }
        size_t groups = 0;
        for (const auto& e : f.emitters) groups += (e.ring.w + Particles::kGroup - 1) / Particles::kGroup;
        CHECK(groups == f.groups.size());
        return born;
    }
    uint64_t run(float seconds, bool linger = true, float step = 1.0f / 60.0f) {
        uint64_t born = 0;
        for (int i = static_cast<int>(seconds / step + 0.5f); i > 0; --i) {
            particles.update(scene, step, linger);
            born += check(particles.take());
        }
        return born;
    }
};

void testEmission() {
    {   // As many as asked for, for as long as they live.
        Emitters x;
        auto&    p = x.add();
        p.rate = 100.0f, p.lifetime = 1.0f;
        CHECK(near1(float(x.run(3.0f)), 300.0f, 2.0f) && near1(float(x.particles.alive()), 104.0f, 12.0f));
        p.active = false;
        CHECK(x.run(0.5f) == 0 && x.particles.alive() > 40);
        x.run(0.7f);
        CHECK(x.particles.alive() == 0 && x.particles.take().emitters.empty());
        p.active = true, p.burst = 40, p.duration = 0.5f;  // from the beginning
        CHECK(near1(float(x.run(2.0f)), 90.0f, 2.0f) && x.particles.alive() == 0);
        x.particles.restart(x.scene.id(x.scene.entities()[0]));
        CHECK(near1(float(x.run(2.0f)), 90.0f, 2.0f));
        p.duration = 0.0f, p.burst = 0, p.rate = 0.5f;  // rarely
        x.particles.restart(x.scene.id(x.scene.entities()[0]));
        CHECK(near1(float(x.run(20.0f)), 10.0f, 1.0f));
    }
    {   // Warm: as if it had been there before.
        Emitters x;
        auto&    p = x.add(ParticleEmitter::Effect::Smoke);
        p.rate = 50.0f, p.lifetime = 4.0f;
        x.particles.update(x.scene, 1.0f / 60.0f, true);
        const auto f = x.particles.take();
        CHECK(near1(float(x.check(f, 4.0f)), 200.0f, 3.0f) && near1(f.births.at(0).from.w, 4.0f, 0.1f) && f.moves);
        CHECK(f.emitters[0].hit.x == 0.0f);
        p.hit = ParticleEmitter::Hit::Vanish, p.bounce = 0.7f;
        x.particles.update(x.scene, 1.0f / 60.0f, true);
        CHECK(x.particles.take().emitters[0].hit == glm::vec4(3.0f, 0.7f, 0.0f, 0.0f));
        x.particles.update(x.scene, 0.0f, true);  // paused
        CHECK(!x.particles.take().moves && x.particles.alive() > 190);
    }
    {   // Without anybody who draws, or in large steps.
        Emitters x;
        auto&    p = x.add();
        p.rate = 1000.0f, p.lifetime = 0.5f;
        for (int i = 0; i < 6000; ++i) x.particles.update(x.scene, 1.0f / 60.0f, true);
        auto f = x.particles.take();
        CHECK(near1(float(x.check(f)), float(x.particles.alive()), 0.0f) && near1(float(f.alive), 520.0f, 50.0f) && f.births.size() <= 33);
        x.particles.update(x.scene, 10.0f, true);
        f = x.particles.take();
        CHECK(x.check(f, 0.5f) == f.alive && near1(float(f.alive), 500.0f, 3.0f));
    }
    {   // More, less and too many: the old ones stay where they are, and rings never overlap.
        Emitters x;
        auto&    p = x.add();
        p.rate = 20.0f, p.lifetime = 1.0f;
        x.run(1.0f);
        p.rate = 20000.0f;
        x.run(0.5f);
        CHECK(near1(float(x.particles.alive()), 10010.0f, 60.0f));
        x.run(1.0f);
        CHECK(near1(float(x.particles.alive()), 21000.0f, 1500.0f) && x.particles.take().emitters.size() == 1);
        p.rate = 20.0f;
        x.run(3.0f);
        CHECK(x.particles.take().places <= 1024 && x.particles.alive() < 30);
        p.rate = 100000.0f, p.lifetime = 100.0f;
        for (int i = 0; i < 6; ++i) x.scene.duplicate(x.scene.entities()[0]);
        x.run(8.0f, true, 0.1f);
        CHECK(x.particles.take().places <= Particles::kMostPlaces && x.particles.alive() <= Particles::kMostPlaces && x.particles.alive() > Particles::kMostPlaces / 2);
    }
    {   // What is gone, and where it was.
        Emitters           x;
        const entt::entity e = x.scene.addEffect(ParticleEmitter::Effect::Sparks, {0, 0, 0});
        auto&              p = *x.scene.find<ParticleEmitter>(e);
        p.rate = 0.0f, p.lifetime = 1.0f;
        x.run(0.1f);
        x.particles.burst(x.scene, e, 500);
        x.scene.transform(e).position = {50, 0, 0};
        x.particles.burst(x.scene, e, 20);
        CHECK(x.particles.alive(x.scene.id(e)) == 520);
        x.scene.remove(e);  // at once
        x.particles.update(x.scene, 0.25f, true);
        const auto f = x.particles.take();
        CHECK(x.check(f) == 520 && near1(f.births.at(0).to.w, 0.25f, 0.01f) && f.births.back().to.x == 50.0f);
        CHECK(std::any_of(f.draws.begin(), f.draws.end(), [](const auto& d) { return glm::distance(d.center, glm::vec3(50, 0, 0)) < 26.0f && d.radius > 4.0f; }));
        x.run(0.9f);
        CHECK(x.particles.alive() == 0);
        x.add().rate = 100.0f;
        x.run(0.5f);
        CHECK(x.particles.alive() > 30);
        x.scene.remove(x.scene.entities()[0]);
        x.run(0.1f, false);
        CHECK(x.particles.alive() == 0);
    }
}

void testEmitters() {
    {   // In files: an effect sets what suits it, and the rest comes on top.
        SceneState state;
        std::string warning;
        SceneJson::json file = SceneJson::json::parse(R"({"version": 6, "entities": [{"id": 1, "name": "A", "particles": {"effect": "smoke", "rate": 33, "area": [1, -2, 3], "lifetime": 1e9}}]})");
        SceneJson::read(file, state, ".", warning);
        const auto& p = state.entities.at(0).get<ParticleEmitter>();
        CHECK(p && p->effect == ParticleEmitter::Effect::Smoke && p->lit && !p->additive && p->rate == 33.0f && p->lifetime == 120.0f && p->area == glm::vec3(1, 0, 3));
        SceneState again;
        file = SceneJson::toJson(state, ".");
        SceneJson::read(file, again, ".", warning);
        CHECK(warning.empty() && again.entities.at(0).get<ParticleEmitter>() == p);
        Scene scene;
        const entt::entity fire = scene.addEffect(ParticleEmitter::Effect::Fire, {0, 0, 0});
        CHECK(scene.has<Light>(fire) && scene.name(fire) == "Fire 1" && !scene.has<Light>(scene.addEffect(ParticleEmitter::Effect::Smoke, {0, 0, 0})));
    }
    {   // In a game, which can be saved.
        World              w;
        const entt::entity e = w.scene.addEffect(ParticleEmitter::Effect::Smoke, {0, 1, 0});
        auto&              p = *w.scene.find<ParticleEmitter>(e);
        p.warm = false, p.rate = 20.0f, p.lifetime = 2.0f;
        const EntityId id = w.scene.id(e);
        const auto     folder = std::filesystem::temp_directory_path() / "oryn_particle_saves";
        std::filesystem::remove_all(folder);
        Runtime::keepSaves(folder.string(), "");
        Runtime runtime(w.scene, w.camera);
        runtime.step(1.0f);
        CHECK(near1(float(runtime.particles().alive(id)), 20.0f, 2.0f));
        std::string problem;
        CHECK(runtime.saveGame("a", problem));
        runtime.step(3.0f);
        CHECK(near1(float(runtime.particles().alive(id)), 42.0f, 4.0f));
        oryn::Entity entity = runtime.game().entity(id);
        entity.burst(300);
        entity.destroy();
        runtime.step(0.5f);
        CHECK(runtime.particles().alive(id) >= 300);
        CHECK(runtime.loadGame("a", problem) && problem.empty() && runtime.particles().alive() == 0);
        runtime.step(1.0f / 60.0f);
        CHECK(near1(float(runtime.particles().alive(id)), 20.0f, 2.0f));  // as after the first second
        Runtime::keepSaves("", "");
        std::filesystem::remove_all(folder);
    }
}

}  // namespace

void testParticles() {
    testEmission();
    testEmitters();
}

void benchParticles() {
    using Clock = std::chrono::steady_clock;
    for (const int count : {10, 1000, 5000}) {
        Emitters x;
        for (int i = 0; i < count; ++i) x.scene.addEffect(ParticleEmitter::Effect(i % 3), {float(i % 70), 0.0f, float(i / 70)});
        x.particles.update(x.scene, 1.0f / 60.0f, true);
        x.particles.take();
        const auto start = Clock::now();
        for (int i = 0; i < 200; ++i) {
            x.particles.update(x.scene, 1.0f / 60.0f, true);
            x.particles.take();
        }
        std::cout << count << " emitters with " << x.particles.alive() << " particles: " << std::chrono::duration<double, std::milli>(Clock::now() - start).count() / 200.0 << " ms per frame on the CPU\n";
    }
}
