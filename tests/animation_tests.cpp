// Tests of importing models that move, and of moving them.
#include "animation/Animation.h"
#include "check.h"
#include "gltf_builder.h"
#include "render/MeshLibrary.h"
#include "runtime/Runtime.h"
#include "scene/SceneIO.h"
#include "scene/Snapshot.h"
#include "scene/WorldTransforms.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>

using oryn::Event;

namespace {

int robot() {
    std::string error;
    const int   id = MeshLibrary::load(files::toUtf8(files::toPath(TEST_DATA_DIR) / "../../assets/models/robot.glb"), error);
    CHECK(id >= 0 && error.empty());
    return id;
}

// The largest distance between the vertices in the pose and in the imported mesh.
float offBy(const Scene& scene, entt::entity e) {
    const MeshRenderer& mesh = *scene.find<MeshRenderer>(e);
    const auto          p    = animation::positions(mesh, *scene.find<AnimationPose>(e));
    float               most = p.size() == mesh.mesh().vertices.size() ? 0.0f : 1e9f;
    for (size_t i = 0; i < p.size() && most < 1e8f; ++i) most = std::max(most, glm::distance(p[i], mesh.mesh().vertices[i].position));
    return most;
}

Animator still() {  // no clip: the default pose
    Animator a;
    a.layers.clear();
    return a;
}

AnimationState state(const char* name, const char* clip) {
    AnimationState s;
    s.name = name;
    s.clip = clip;
    return s;
}

struct Play {
    Scene        scene;
    Camera       camera;
    entt::entity entity;
    explicit Play(const Animator& a) {
        scene.environment.groundCollision = true;
        entity = scene.addModel(robot(), {0, 0, 0});
        scene.registry().remove<RigidBody>(entity);
        *scene.find<Animator>(entity) = a;
    }
    glm::vec3 at(const char* bone) { return animation::bone(scene, entity, bone)->position; }
};

void testImport() {
    const MeshLibrary::Asset& asset = MeshLibrary::get(robot());
    const Rig&                rig   = asset.rig;
    CHECK(rig.clips.size() == 5 && rig.findClip("Walk") == 1 && std::abs(rig.clips[1].duration - 1.0f) < 1e-4f && rig.findClip("Fly") < 0);
    CHECK(rig.morphs == std::vector<std::string>({"BigHead"}) && asset.data.skin.size() == asset.data.vertices.size() && !asset.data.morphs.empty());
    for (size_t i = 0; i < rig.nodes.size(); ++i) CHECK(rig.nodes[i].parent < static_cast<int>(i));
    CHECK(!asset.data.lods.empty() && asset.notes.empty());

    Play p(still());
    animation::refresh(p.scene);
    CHECK(offBy(p.scene, p.entity) < 1e-3f);
    // The morph target makes the head larger, and nothing else.
    p.scene.find<Animator>(p.entity)->morphs = {{"BigHead", 1.0f}};
    animation::refresh(p.scene);
    CHECK(offBy(p.scene, p.entity) > 0.03f);
    // Everything that is drawn lies within the radius used for culling.
    for (const char* clip : {"Jump", "Run", "Wave"}) {
        CHECK(animation::preview(p.scene, p.entity, clip, 0.5f) == false || animation::previewing(p.scene, p.entity));
        *p.scene.find<Animator>(p.entity) = {};
        for (const float t : {0.1f, 0.5f, 0.8f}) {
            CHECK(animation::preview(p.scene, p.entity, clip, t));
            const AnimationPose& pose = *p.scene.find<AnimationPose>(p.entity);
            const auto           v    = animation::positions(*p.scene.find<MeshRenderer>(p.entity), pose);
            CHECK(std::all_of(v.begin(), v.end(), [&](const glm::vec3& x) { return glm::length(x) <= pose.radius; }) && pose.radius < 1.5f);
        }
    }
}

// Files made here: moving parts without a skin, all kinds of interpolation, morph targets, mirrored and flat shaded.
void testChannels() {
    Builder      b;
    const float  times[] = {0, 1, 2};
    const int    t = b.accessor(times, sizeof(times), 3, 5126, "SCALAR");
    const float  move[] = {0, 0, 0, 2, 0, 0, 2, 4, 0}, cubic[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0};
    const float  h = std::sqrt(0.5f), turn[] = {0, 0, 0, 1, 0, 0, h, h, 0, 0, -1, 0};
    const float  delta[] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1}, weights[] = {0, 1, 0};
    const int    m = b.accessor(move, sizeof(move), 3, 5126, "VEC3"), c = b.accessor(cubic, sizeof(cubic), 9, 5126, "VEC3"), r = b.accessor(turn, sizeof(turn), 3, 5126, "VEC4");
    const int    d = b.accessor(delta, sizeof(delta), 4, 5126, "VEC3"), w = b.accessor(weights, sizeof(weights), 3, 5126, "SCALAR");
    b.primitive()["targets"] = json::array({json{{"POSITION", d}}});
    b.primitive()["attributes"].erase("NORMAL");
    b.doc["nodes"] = {{{"name", "Base"}, {"children", {1}}, {"translation", {0, 1, 0}}}, {{"name", "Arm"}, {"mesh", 0}, {"scale", {-1, 1, 1}}}, {{"name", "Arm"}, {"mesh", 0}, {"translation", {9, 0, 0}}}};
    b.doc["scenes"] = json::array({json{{"nodes", {0, 2}}}});
    auto clip = [&](const char* path, int output, const char* mode) {
        const json target = {{"node", std::string(path) == "weights" ? 1 : 0}, {"path", path}};
        return json{{"name", std::string(path) + mode}, {"samplers", json::array({json{{"input", t}, {"output", output}, {"interpolation", mode}}})}, {"channels", json::array({json{{"sampler", 0}, {"target", target}}})}};
    };
    b.doc["animations"] = {clip("translation", m, "LINEAR"), clip("translation", m, "STEP"), clip("translation", c, "CUBICSPLINE"), clip("rotation", r, "LINEAR"), clip("weights", w, "LINEAR")};
    const std::string path = b.save(tempDir("animation") / "parts.glb");

    Scene              scene;
    std::string        error;
    const entt::entity e = scene.addModel(MeshLibrary::load(path, error), {0, 0, 0});
    const Rig*         rig = animation::rigOf(scene.find<MeshRenderer>(e));
    CHECK(rig && rig->clips.size() == 5 && rig->nodes.size() == 3 && rig->findNode("Arm 2") >= 0);
    if (!rig) return;
    *scene.find<Animator>(e) = still();
    animation::refresh(scene);
    CHECK(offBy(scene, e) < 1e-5f);
    *scene.find<Animator>(e) = {};
    // In the space of the file.
    const glm::mat4 toFile = glm::inverse(rig->toModel);
    auto            node   = [&](const char* clip, float phase) {
        CHECK(animation::preview(scene, e, clip, phase));
        return glm::vec3(toFile * scene.find<AnimationPose>(e)->nodes[static_cast<size_t>(rig->findNode("Base"))][3]);
    };
    CHECK(near(node("translationLINEAR", 0.25f), {1, 0, 0}, 2e-3f) && near(node("translationLINEAR", 0.75f), {2, 2, 0}, 2e-3f));
    CHECK(near(node("translationSTEP", 0.49f), {0, 0, 0}, 2e-3f) && near(node("translationSTEP", 0.51f), {2, 0, 0}, 2e-3f));
    CHECK(near(node("translationCUBICSPLINE", 0.25f), {1, 0, 0}, 2e-3f) && near(node("translationCUBICSPLINE", 0.125f), {2 * (3 * 0.0625f - 2 * 0.015625f), 0, 0}, 2e-3f));
    animation::preview(scene, e, "rotationLINEAR", 0.25f);  // the short way to 45 degrees around z
    const glm::vec3 x = glm::normalize(glm::vec3(scene.find<AnimationPose>(e)->nodes[0][0]));
    CHECK(std::abs(x.x - h) < 1e-2f && std::abs(x.y - h) < 1e-2f);
    animation::preview(scene, e, "weightsLINEAR", 0.25f);
    CHECK(std::abs(scene.find<AnimationPose>(e)->morphs[0] - 0.5f) < 1e-3f && scene.find<AnimationPose>(e)->morphs[1] == 0.0f);

    // Damaged ones are skipped, with a note.
    b.doc["animations"][0]["samplers"][0]["output"] = t;
    const ImportedModel damaged = importModel(b.save(tempDir("animation") / "damaged.glb"));
    CHECK(damaged.notes.size() == 1 && damaged.rig.clips.size() == 4);
    // Models that cannot move have no rig, and so cost nothing.
    Builder plain;
    CHECK(importModel(plain.save(tempDir("animation") / "plain.glb")).rig.empty());
}

void testStates() {
    Animator a;
    a.parameters = {{"speed", AnimationParameter::Kind::Number, 0.0f, ""}, {"jump", AnimationParameter::Kind::Trigger, 0.0f, ""}};
    AnimationState move;
    move.name   = "Move";
    move.blendX = "speed";
    move.points = {{"Walk", {1.5f, 0}}, {"Run", {5, 0}}};
    AnimationState jump = state("Jump", "Jump");
    jump.loop           = false;
    a.layers[0].states  = {state("Idle", "Idle"), move, jump};
    using T = AnimationCondition::Test;
    a.layers[0].transitions = {{"", "Jump", 0.1f, -1.0f, {{"jump", T::Is, 1.0f}}}, {"Idle", "Move", 0.2f, -1.0f, {{"speed", T::Above, 0.5f}}}, {"Move", "Idle", 0.2f, -1.0f, {{"speed", T::Below, 0.5f}}}, {"Jump", "Idle", 0.2f, 1.0f, {}}};
    a.marks = {{"Walk", 0.25f, "left"}, {"Walk", 0.75f, "right"}, {"Idle", 0.0f, "begin"}};
    CHECK(animation::problem(a, &MeshLibrary::get(robot()).rig).empty());

    Play         p(a);
    Runtime      runtime(p.scene, p.camera);
    oryn::Entity robo = runtime.game().find(p.scene.name(p.entity));
    std::vector<std::string> events;
    runtime.game().on(Event::Type::Animation, robo, [&](const Event& e) { events.push_back(e.text); });
    CHECK(robo.animation() == "Idle");
    runtime.step(0.5f, {});
    CHECK(robo.animation() == "Idle" && events.size() <= 1);
    events.clear();
    CHECK(robo.setParameter("speed", 1.5f) && !robo.setParameter("height", 1.0f) && robo.parameter("speed") == 1.5f);
    runtime.step(2.0f + 1.0f / 60.0f, {});  // only walking: two rounds of one second
    CHECK(robo.animation() == "Move" && events == std::vector<std::string>({"left", "right", "left", "right"}));
    // A trigger works once; the state ends by itself.
    robo.setParameter("jump", 1.0f);
    runtime.step(0.3f, {});
    CHECK(robo.animation() == "Jump" && robo.parameter("jump") == 0.0f);
    runtime.step(0.8f, {});
    CHECK(robo.animation() != "Jump");
    robo.setParameter("speed", 0.0f);
    runtime.step(0.3f, {});
    CHECK(robo.animation() == "Idle");
    // Clips can be played directly; what does not exist cannot.
    CHECK(robo.play("Run", 0.1f) && robo.animation() == "Run" && !robo.play("Fly") && !robo.play("Run", 0.1f, 3));

    // Fading never jumps: a hand goes on about as fast as before when another state begins.
    float     most = 0.0f, last = 0.0f;
    glm::vec3 before = robo.bonePosition("HandL");
    for (int i = 0; i < 120; ++i) {
        if (i % 17 == 0) robo.play(i % 2 ? "Jump" : "Run", 0.25f);
        runtime.step(1.0f / 60.0f, {});
        const float moved = glm::distance(before, robo.bonePosition("HandL"));
        if (i % 17 == 0 && i > 0) most = std::max(most, std::abs(moved - last));
        last   = moved;
        before = robo.bonePosition("HandL");
    }
    CHECK(most < 0.03f && last > 0.0f);

    // Changing the component during the game takes effect.
    Animator simple;
    simple.layers[0].states[0].clip = "Wave";
    robo.set(simple);
    runtime.step(0.1f, {});
    CHECK(robo.animation() == "Wave" && robo.get<Animator>() == simple);
    robo.remove<Animator>();
    runtime.step(0.1f, {});
    CHECK(robo.animation().empty() && !p.scene.find<AnimationPose>(p.entity));
}

void testLayersAndSources() {
    Animator a;
    a.layers[0].states = {state("Walk", "Walk")};
    AnimationLayer arm;
    arm.bone   = "UpperArmR";
    arm.states = {state("Nothing", ""), state("Wave", "Wave")};
    arm.transitions = {{"Nothing", "Wave", 0.0f, -1.0f, {{"wave", AnimationCondition::Test::Is, 1.0f}}}};
    a.parameters    = {{"wave", AnimationParameter::Kind::Bool, 0.0f, "input:Jump"}, {"speed", AnimationParameter::Kind::Number, 0.0f, "speed"}};
    a.layers.push_back(arm);
    Play plain(a), waving(a);
    {
        Runtime one(plain.scene, plain.camera), two(waving.scene, waving.camera);
        one.step(0.4f, {});
        two.step(0.4f, {{"Jump", {1, 0}}});
        CHECK(near(plain.at("FootL"), waving.at("FootL"), 1e-4f) && near(plain.at("HandL"), waving.at("HandL"), 1e-4f));
        CHECK(waving.at("HandR").y > waving.at("Head").y && plain.at("HandR").y < plain.at("Chest").y);
        CHECK(two.game().entities()[0].animation(1) == "Wave" && one.game().entities()[0].animation(1) == "Nothing");
    }
    // The speed of a body.
    Play p(a);
    p.scene.registry().emplace<PlayerController>(p.entity);
    Runtime runtime(p.scene, p.camera);
    runtime.step(0.5f, {{"Move", {0, 1}}});
    CHECK(std::abs(runtime.game().entities()[0].parameter("speed") - 5.0f) < 0.3f);
}

void testIkAndBones() {
    Animator a = still();
    a.layers.emplace_back().states[0].clip = "Idle";
    Play               p(a);
    const float        size   = p.scene.transform(p.entity).scale.x;
    const entt::entity target = p.scene.addEmpty({0.35f, 1.35f, 0.35f}), ball = p.scene.add(PrimitiveType::Sphere, {0, 0, 0}), step = p.scene.add(PrimitiveType::Cube, {0.12f, 0.1f, 0});
    p.scene.transform(step).scale = {0.24f, 0.2f, 2.0f};
    p.scene.find<RigidBody>(step)->type = RigidBody::Type::Static;
    p.scene.registry().remove<RigidBody>(ball);
    p.scene.transform(p.entity).rotation = {0, 20, 0};
    animation::refresh(p.scene);
    const float upper = glm::distance(p.at("UpperArmL"), p.at("LowerArmL")), lower = glm::distance(p.at("LowerArmL"), p.at("HandL"));

    a.ik = {{AnimationIk::Kind::Reach, "HandL", p.scene.id(target), 1.0f}, {AnimationIk::Kind::Look, "Head", p.scene.id(target), 1.0f}};
    *p.scene.find<Animator>(p.entity) = a;
    animation::refresh(p.scene);
    CHECK(near(p.at("HandL"), p.scene.transform(target).position, 5e-3f));
    CHECK(std::abs(glm::distance(p.at("UpperArmL"), p.at("LowerArmL")) - upper) < 1e-3f && std::abs(glm::distance(p.at("LowerArmL"), p.at("HandL")) - lower) < 1e-3f);
    // Out of reach: stretched towards it.
    p.scene.transform(target).position = {5, 1.4f, 0};
    animation::refresh(p.scene);
    CHECK(std::abs(glm::distance(p.at("UpperArmL"), p.at("HandL")) - upper - lower) < 0.01f);
    a.ik[0].weight = 0.0f;
    *p.scene.find<Animator>(p.entity) = a;
    animation::refresh(p.scene);
    CHECK(p.at("HandL").y < 1.0f);

    // Something in the hand goes along with it, also for the renderer. Its transform is relative to the bone.
    CHECK(p.scene.setParent(ball, p.entity));
    p.scene.registry().emplace<BoneAttachment>(ball).bone = "HandR";
    p.scene.transform(ball) = {{0, 0, 0}, {0, 0, 0}, glm::vec3(0.1f)};
    animation::refresh(p.scene);
    CHECK(near(p.scene.world(ball).position, p.at("HandR"), 1e-4f) && std::abs(p.scene.world(ball).scale.x - 0.1f * size) < 1e-4f);
    animation::preview(p.scene, p.entity, "Wave", 0.5f);
    const glm::vec3 raised = p.scene.world(ball).position;
    CHECK(near(raised, p.at("HandR"), 1e-4f) && raised.y > 1.5f);
    WorldTransforms all;
    all.update(p.scene);
    CHECK(near(all[ball].position, raised, 1e-4f));
    p.scene.setWorld(ball, {{1, 2, 3}, glm::quat(1, 0, 0, 0), glm::vec3(0.2f)});
    CHECK(near(p.scene.world(ball).position, {1, 2, 3}, 1e-3f));
    // Undo and copies keep the bone; another parent lets go of it, without moving it.
    const SceneSnapshot snapshot(p.scene, {});
    const EntityId      ids[] = {p.scene.id(p.entity), p.scene.id(ball), p.scene.id(target)};
    CHECK(p.scene.setParent(ball, target) && !p.scene.has<BoneAttachment>(ball) && near(p.scene.world(ball).position, {1, 2, 3}, 1e-3f));
    snapshot.restore(p.scene, 0);
    animation::refresh(p.scene);
    p.entity = p.scene.findById(ids[0]);
    CHECK(p.scene.find<BoneAttachment>(p.scene.findById(ids[1]))->bone == "HandR" && p.scene.find<Animator>(p.entity)->ik[1].target == ids[2]);
    const entt::entity copy = p.scene.duplicate(p.entity);
    CHECK(p.scene.subtree(copy).size() == 2 && p.scene.has<BoneAttachment>(p.scene.subtree(copy)[1]) && p.scene.find<Animator>(copy)->ik[1].target == ids[2]);
    p.scene.remove(copy);

    // Feet find the ground: the left one stands on the step.
    Animator walk;
    walk.layers[0].states[0].clip = "Idle";
    walk.ik = {{AnimationIk::Kind::Ground, "FootL", 0, 1.0f}, {AnimationIk::Kind::Ground, "FootR", 0, 1.0f}};
    *p.scene.find<Animator>(p.entity)    = walk;
    p.scene.transform(p.entity).rotation = {0, 0, 0};
    Runtime runtime(p.scene, p.camera);
    runtime.step(1.0f, {});
    CHECK(std::abs(p.at("FootL").y - p.at("FootR").y - 0.2f) < 0.02f && p.at("FootR").y < 0.12f);
}

// What the editor shows of states, blends and transitions, without a game.
void testLooks() {
    Animator a;
    a.parameters       = {{"speed"}, {"angry", AnimationParameter::Kind::Bool}};
    a.layers[0].states = {state("Stand", "Idle"), state("Move", "")};
    a.layers[0].states[1].blendX = "speed";
    a.layers[0].states[1].points = {{"Walk", {1, 0}}, {"Run", {3, 0}}};
    a.layers[0].states[1].place  = glm::vec2(250, -40);
    a.layers[0].transitions      = {{"Stand", "Move", 0.5f, -1.0f, {{"speed", AnimationCondition::Test::Above, 0.1f}}}, {"", "Stand", 0.2f}, {"", "Nowhere", 0.2f}};
    Play       p(a);
    const Rig& rig = *animation::rigOf(p.scene.find<MeshRenderer>(p.entity), &a);
    // Which clips a blend consists of, with values that are only tried out.
    const auto half = animation::shares(rig, a, "Move", {{"speed", 2.0f}}), low = animation::shares(rig, a, "Move"), one = animation::shares(rig, a, "Wave");
    CHECK(half.size() == 2 && half[0].first == "Walk" && std::abs(half[0].second - 0.5f) < 1e-4f && low.size() == 1 && low[0].first == "Walk" && one.size() == 1 && one[0].first == "Wave" && animation::shares(rig, a, "Nowhere").empty());
    CHECK(std::abs(animation::duration(rig, a, "Move", {{"speed", 3.0f}}) - rig.clips[static_cast<size_t>(rig.findClip("Run"))].duration) < 1e-4f);
    const auto hand = [&](const animation::Look& look) { return animation::preview(p.scene, p.entity, look) ? p.at("FootL") : glm::vec3(1e9f); };
    CHECK(near(hand({"Move", 0.3f, {{"speed", 3.0f}}, {}}), hand({"Run", 0.3f, {}, {}}), 1e-4f) && !near(hand({"Move", 0.3f, {{"speed", 3.0f}}, {}}), hand({"Move", 0.3f, {}, {}}), 1e-3f));
    // Between two states: like the one, like the other, or in between.
    const glm::vec3 from = hand({"Stand", 0.5f, {}, {}}), to = hand({"Move", 0.25f, {}, {}}), between = hand({"Stand", 0.5f, {}, "Move", 0.25f, 0.5f});
    CHECK(near(hand({"Stand", 0.5f, {}, "Move", 0.25f, 0.0f}), from, 1e-4f) && near(hand({"Stand", 0.5f, {}, "Move", 0.25f, 1.0f}), to, 1e-4f) && !near(from, to, 0.02f) && glm::distance(between, from) < glm::distance(from, to) && glm::distance(between, to) < glm::distance(from, to));
    // A transition with what is before and after.
    const auto start = animation::transitionAt(rig, a, 0, 0, 0.0f), middle = animation::transitionAt(rig, a, 0, 0, (0.7f + 0.25f) / 2.1f), last = animation::transitionAt(rig, a, 0, 0, 1.0f);
    CHECK(start && middle && last && std::abs(start->seconds - 2.1f) < 1e-4f && start->look.next.empty() && start->look.name == "Stand" && middle->look.next == "Move" && std::abs(middle->look.fade - 0.5f) < 1e-3f && last->look.fade >= 1.0f);
    CHECK(animation::transitionAt(rig, a, 0, 1, 0.5f)->look.name == "Move" && !animation::transitionAt(rig, a, 0, 2, 0.5f) && !animation::transitionAt(rig, a, 0, 9, 0.5f) && !animation::transitionAt(rig, a, 3, 0, 0.5f));
    for (int i = 0; i <= 20; ++i) CHECK(hand(animation::transitionAt(rig, a, 0, 0, static_cast<float>(i) / 20.0f, {{"speed", 2.0f}})->look).y < 1e8f);
}

void testFiles() {
    Animator a;
    a.parameters  = {{"speed", AnimationParameter::Kind::Number, 0.5f, "speed"}, {"go", AnimationParameter::Kind::Trigger, 0.0f, "input:Jump"}};
    a.layers[0].states = {state("Idle", "Idle"), state("Move", "")};
    a.layers[0].states[1].blendX = "speed";
    a.layers[0].states[1].blendY = "go";
    a.layers[0].states[1].points = {{"Walk", {1, 0}}, {"Run", {4, 1}}};
    a.layers[0].states[0].speed  = 0.5f;
    a.layers[0].states[0].loop   = false;
    a.layers[0].states[1].place  = glm::vec2(250.0f, -40.0f);
    a.layers[0].transitions      = {{"", "Move", 0.3f, 0.5f, {{"speed", AnimationCondition::Test::Above, 0.2f}, {"go", AnimationCondition::Test::Is, 0.0f}}}, {"Move", "Idle", 0.0f, -1.0f, {{"speed", AnimationCondition::Test::Below, 0.2f}}}};
    AnimationLayer second;
    second.name   = "Arm";
    second.weight = 0.7f;
    second.bone   = "Chest";
    a.layers.push_back(second);
    a.marks  = {{"Walk", 0.25f, "step"}};
    a.morphs = {{"BigHead", 0.25f}};
    Play               p(a);
    const entt::entity target = p.scene.addEmpty({1, 1, 1});
    a.ik = {{AnimationIk::Kind::Look, "Head", p.scene.id(target), 0.5f}, {AnimationIk::Kind::Ground, "FootL", 0, 1.0f}};
    *p.scene.find<Animator>(p.entity) = a;
    Animator simple;
    simple.layers[0].states[0].clip  = "Run";
    simple.layers[0].states[0].speed = -2.0f;
    const entt::entity other = p.scene.addModel(robot(), {3, 0, 0}), hat = p.scene.addEmpty({0, 0, 0});
    *p.scene.find<Animator>(other) = simple;
    p.scene.setParent(hat, other);
    p.scene.registry().emplace<BoneAttachment>(hat).bone = "Head";

    const std::string path = files::toUtf8(tempDir("animation") / "a.scene");
    std::string       message;
    SceneState        loaded;
    CHECK(saveScene(path, p.scene.state(), p.camera, message) && loadScene(path, loaded, p.camera, message) && message.empty());
    CHECK(loaded == p.scene.state());
    // Loading gives new ids, and the target follows.
    p.scene.load(loaded);
    const entt::entity first = p.scene.entities()[0];
    CHECK(p.scene.findById(p.scene.find<Animator>(first)->ik[0].target) == p.scene.entities()[1]);
}

int mannequin() {
    std::string error;
    const int   id = MeshLibrary::load(files::toUtf8(files::toPath(TEST_DATA_DIR) / "../../assets/characters/mannequin.glb"), error);
    CHECK(id >= 0 && error.empty());
    return id;
}

// A file without a mesh, with one clip that moves one bone by `by` within a second.
std::string clipOnly(const std::filesystem::path& path, const char* bone, const glm::vec3& rest, const glm::vec3& by) {
    Builder         b;
    const glm::vec3 to = rest + by;
    const float     times[] = {0, 1}, move[] = {rest.x, rest.y, rest.z, to.x, to.y, to.z};
    const int       t = b.accessor(times, sizeof(times), 2, 5126, "SCALAR"), m = b.accessor(move, sizeof(move), 2, 5126, "VEC3");
    b.doc.erase("meshes");
    b.doc["nodes"]      = json::array({json{{"name", bone}, {"translation", {rest.x, rest.y, rest.z}}}});
    b.doc["animations"] = json::array({json{{"name", "Take 001"}, {"samplers", json::array({json{{"input", t}, {"output", m}}})},
                                            {"channels", json::array({json{{"sampler", 0}, {"target", {{"node", 0}, {"path", "translation"}}}}})}}});
    return b.save(path);
}

void testClipFiles() {
    const auto  dir   = tempDir("animation");
    Builder     model;
    model.doc["nodes"] = json::array({json{{"name", "Left_Arm"}, {"mesh", 0}, {"translation", {0, 1, 0}}}});
    const float times[] = {0, 1}, none[] = {0, 1, 0, 0, 2, 0};
    const int   t = model.accessor(times, sizeof(times), 2, 5126, "SCALAR"), m = model.accessor(none, sizeof(none), 2, 5126, "VEC3");
    model.doc["animations"] = json::array({json{{"name", "Own"}, {"samplers", json::array({json{{"input", t}, {"output", m}}})},
                                                {"channels", json::array({json{{"sampler", 0}, {"target", {{"node", 0}, {"path", "translation"}}}}})}}});
    // Twice as large, and its bones are called a little differently.
    const std::string slide = clipOnly(dir / "Slide.glb", "mixamorig:LeftArm", {0, 2, 0}, {4, 0, 0}), other = clipOnly(dir / "Other.glb", "Tail", {0, 2, 0}, {4, 0, 0});
    CHECK(failure(slide).find("no triangles") != std::string::npos);
    std::string        error;
    Scene              scene;
    const entt::entity e = scene.addModel(MeshLibrary::load(model.save(dir / "arm.glb"), error), {0, 0, 0});
    Animator&          a = *scene.find<Animator>(e);
    CHECK(MeshLibrary::loadClips(slide, error) && MeshLibrary::loadClips(other, error) && !MeshLibrary::loadClips(files::toUtf8(dir / "none.glb"), error) && !error.empty());
    a.clipFiles = {slide, other};
    const auto* set = MeshLibrary::withClips(scene.find<MeshRenderer>(e)->modelId, a.clipFiles);
    CHECK(set && set->rig.clips.size() == 2 && set->rig.findClip("Slide") == 1 && set->notes.size() == 1 && set->notes[0].starts_with("Other.glb"));
    const glm::mat4 toFile = glm::inverse(set->rig.toModel);
    auto            node   = [&] { return glm::vec3(toFile * scene.find<AnimationPose>(e)->nodes[0][3]); };
    CHECK(animation::preview(scene, e, "Slide", 0.5f) && near(node(), {1, 1, 0}, 2e-3f));
    // A changed file is read again.
    clipOnly(slide, "mixamorig:LeftArm", {0, 2, 0}, {8, 0, 0.5f});
    std::filesystem::last_write_time(files::toPath(slide), std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5));
    CHECK(MeshLibrary::reload({slide}, error) == std::vector<std::string>{"Slide.glb"});
    CHECK(animation::preview(scene, e, "Slide", 0.5f) && near(node(), {2, 1, 0.125f}, 2e-3f));
    a.clipFiles.clear();
    CHECK(!animation::preview(scene, e, "Slide", 0.5f) && animation::preview(scene, e, "Own", 0.5f));

    // The clips of the same skeleton look the same as its own.
    Scene              people;
    const entt::entity p = people.addModel(mannequin(), {0, 0, 0});
    people.find<Animator>(p)->clipFiles = {people.find<MeshRenderer>(p)->modelPath};
    for (const char* clip : {"Walk_Loop", "Roll_RM"}) {
        CHECK(animation::preview(people, p, clip, 0.3f));
        const auto own = people.find<AnimationPose>(p)->nodes;
        CHECK(animation::preview(people, p, std::string("mannequin/") + clip, 0.3f));
        const auto& shared = people.find<AnimationPose>(p)->nodes;
        bool        same   = own.size() == shared.size();
        for (size_t i = 0; i < own.size() && same; ++i) for (int c = 0; c < 4; ++c) same &= glm::distance(own[i][c], shared[i][c]) < 1e-3f;
        CHECK(same);
    }
    CHECK(MeshLibrary::withClips(robot(), {people.find<MeshRenderer>(p)->modelPath})->notes.size() == 1);

    // Saved with the scene, relative to it.
    Camera      camera;
    SceneState  loaded;
    std::string message;
    people.find<Animator>(p)->rootMotion = true;
    people.registry().emplace<PlayerController>(p).turnSpeed = 300.0f;
    const std::string file = files::toUtf8(dir / "clips.scene");
    CHECK(saveScene(file, people.state(), camera, message) && loadScene(file, loaded, camera, message) && message.empty() && loaded == people.state());
    people.find<Animator>(p)->clipFiles = {files::toUtf8(dir / "gone.glb")};
    CHECK(saveScene(file, people.state(), camera, message) && loadScene(file, loaded, camera, message) && message.find("gone.glb") != std::string::npos);
}

struct Walker {
    Scene        scene;
    Camera       camera;
    entt::entity entity;
    explicit Walker(const char* clip, bool loop, bool rootMotion, bool body) {
        scene.environment.groundCollision = true;
        entity = scene.addModel(mannequin(), {0, 0, 0});
        if (!body) scene.registry().remove<RigidBody>(entity);
        Animator& a = *scene.find<Animator>(entity);
        a.layers[0].states[0].clip = clip;
        a.layers[0].states[0].loop = loop;
        a.rootMotion               = rootMotion;
        scene.transform(entity).rotation.y = 90.0f;  // +Z of the model is +X
    }
    glm::vec3 hips() { return animation::bone(scene, entity, "DEF-hips")->position; }
};

void testRootMotion() {
    const Rig& rig = MeshLibrary::get(mannequin()).rig;
    for (const AnimationClip& c : rig.clips) CHECK((c.mover >= 0) == c.name.ends_with("_RM"));
    const AnimationClip& roll = rig.clips[static_cast<size_t>(rig.findClip("Roll_RM"))];

    // It looks the same whether the clip or the entity moves, turned as it is.
    Walker  own("Roll_RM", false, false, false), moved("Roll_RM", false, true, false);
    Runtime ownGame(own.scene, own.camera), movedGame(moved.scene, moved.camera);
    float   most = 0.0f;
    for (float t = 0.0f; t < roll.duration + 0.2f; t += 0.05f) {
        ownGame.step(0.05f, {}, std::nullopt);
        movedGame.step(0.05f, {}, std::nullopt);
        most = std::max(most, glm::distance(own.hips(), moved.hips()));
    }
    CHECK(most < 0.02f);
    const glm::vec3 end = moved.scene.transform(moved.entity).position;
    CHECK(std::abs(end.x - 4.99f) < 0.05f && std::abs(end.z) < 0.05f && near(own.scene.transform(own.entity).position, {0, end.y, 0}));

    // Repeating adds up, and backwards it leads back.
    Walker  twice("Roll_RM", true, true, false);
    Runtime twiceGame(twice.scene, twice.camera);
    twiceGame.step(roll.duration * 2.0f, {}, std::nullopt);
    CHECK(std::abs(twice.scene.transform(twice.entity).position.x - 9.98f) < 0.25f);
    twice.scene.find<Animator>(twice.entity)->layers[0].states[0].speed = -1.0f;
    twiceGame.step(roll.duration * 2.0f, {}, std::nullopt);
    CHECK(std::abs(twice.scene.transform(twice.entity).position.x) < 0.5f);

    // Played once backwards, it begins at its end, and can be left.
    Walker         there("Roll_RM", false, true, false);
    Animator&      both  = *there.scene.find<Animator>(there.entity);
    AnimationState again = state("Back", "Roll_RM");
    both.layers[0].states[0].name = "Roll";
    again.loop                    = false;
    again.speed                   = -1.0f;
    both.layers[0].states.push_back(again);
    both.layers[0].states.push_back(state("Rest", "Idle_Loop"));
    both.layers[0].transitions = {{"Roll", "Back", 0.0f, 1.0f}, {"Back", "Rest", 0.0f, 1.0f}};
    both.marks = {{"Roll_RM", roll.duration * 0.5f, "half"}, {"Roll_RM", roll.duration, "end"}};
    Runtime thereGame(there.scene, there.camera);
    const auto fired = [&](const char* name) { return std::count_if(thereGame.events().begin(), thereGame.events().end(), [&](const Event& e) { return e.type == Event::Type::Animation && e.text == name; }); };
    thereGame.step(roll.duration + 0.05f, {}, std::nullopt);
    CHECK(animation::current(there.scene, there.entity) == "Back" && there.scene.transform(there.entity).position.x > 4.8f && fired("half") == 1);
    thereGame.step(roll.duration + 0.1f, {}, std::nullopt);
    CHECK(animation::current(there.scene, there.entity) == "Rest" && std::abs(there.scene.transform(there.entity).position.x) < 0.05f);
    CHECK(fired("half") == 2 && fired("end") == 2);  // once in each direction

    // A player goes as far, but not through walls.
    for (const bool wall : {false, true}) {
        Walker w("Roll_RM", false, true, true);
        w.scene.registry().emplace<PlayerController>(w.entity);
        if (wall) {
            const entt::entity x = w.scene.add(PrimitiveType::Cube, {3, 1, 0});
            w.scene.transform(x).scale        = {0.5f, 4, 6};
            w.scene.find<RigidBody>(x)->type = RigidBody::Type::Static;
        }
        Runtime game(w.scene, w.camera);
        game.step(roll.duration + 0.3f, {}, std::nullopt);
        const float x = w.scene.transform(w.entity).position.x;
        if (wall) CHECK(x > 2.0f && x < 2.75f);
        else CHECK(std::abs(x - 4.99f) < 0.1f);
        // Afterwards it follows the controls again.
        game.step(0.5f, {}, glm::vec2(0.0f, 1.0f));
        CHECK(w.scene.transform(w.entity).position.z > 1.5f);
    }
}

void testMannequin() {
    // Set up by the names of the clips, and the speeds of the feet.
    Scene scene;
    scene.environment.groundCollision = true;
    const entt::entity e = scene.addModel(mannequin(), {0, 0, 0});
    CHECK(animation::setUpPlayer(scene, e));
    const Animator&         a      = *scene.find<Animator>(e);
    const PlayerController& player = *scene.find<PlayerController>(e);
    const auto&             points = a.layers[0].states[0].points;
    CHECK(animation::problem(a, animation::rigOf(scene.find<MeshRenderer>(e))).empty() && points.size() == 4 && a.ik.size() == 2 && a.layers[0].states.size() == 4);
    if (points.size() != 4) return;
    CHECK(points[0].clip == "Idle_Loop" && points[1].clip == "Walk_Loop" && points[2].clip == "Jog_Fwd_Loop" && points[3].clip == "Sprint_Loop" && a.layers[0].states[1].clip == "Jump_Loop");
    CHECK(points[1].at.x > 0.7f && points[1].at.x < 2.5f && points[2].at.x > 2.5f && points[3].at.x > points[2].at.x && points[3].at.x < 12.0f && player.moveSpeed == points[2].at.x);
    CHECK(player.walkSpeed == points[1].at.x && player.sprintSpeed == points[3].at.x && player.crouchSpeed > 1.0f && player.crouchSpeed < 2.0f);
    CHECK(a.layers[0].states[2].clip == "Crouch_Idle_Loop" && a.layers[0].states[3].clip == "Crouch_Fwd_Loop");

    Camera          camera;
    Runtime         game(scene, camera);
    const glm::vec3 start = scene.transform(e).position;
    game.step(1.0f, {}, glm::vec2(1.0f, 0.0f));
    const glm::vec3 ahead = scene.transform(e).orientation() * glm::vec3(0, 0, 1);
    CHECK(std::abs(scene.transform(e).position.x - start.x - player.moveSpeed + 0.44f) < 0.1f && ahead.x > 0.99f && std::abs(scene.transform(e).position.y - start.y) < 0.05f);
    CHECK(animation::current(scene, e) == "Move" && std::abs(animation::parameter(scene, e, "speed") - player.moveSpeed) < 0.1f);
    game.step(0.3f, {{"Jump", {1, 0}}}, std::nullopt);
    CHECK(animation::current(scene, e) == "Air");
    game.step(1.5f, {}, std::nullopt);
    CHECK(animation::current(scene, e) == "Move" && animation::parameter(scene, e, "speed") < 0.05f);

    // Crouching has its own states, also while it walks and when it lands.
    game.step(0.5f, {{"Crouch", {1, 0}}}, std::nullopt);
    CHECK(animation::current(scene, e) == "Crouch");
    game.step(0.5f, {{"Crouch", {1, 0}}}, glm::vec2(0.0f, 1.0f));
    CHECK(animation::current(scene, e) == "Sneak" && std::abs(animation::parameter(scene, e, "speed") - player.crouchSpeed) < 0.1f);
    game.step(0.3f, {{"Crouch", {1, 0}}, {"Jump", {1, 0}}}, std::nullopt);
    CHECK(animation::current(scene, e) == "Air");
    game.step(1.2f, {{"Crouch", {1, 0}}}, std::nullopt);
    CHECK(animation::current(scene, e) == "Crouch");
    game.step(0.5f, {}, std::nullopt);
    CHECK(animation::current(scene, e) == "Move");

    // Its stretched arms do not collide, but it cannot walk through a wall.
    const glm::vec3 now = scene.transform(e).position;
    CHECK(MeshLibrary::get(mannequin()).halfExtents.x * scene.transform(e).scale.x > 0.6f);
    Scene  narrow;
    Camera view;
    narrow.environment.groundCollision = true;
    const entt::entity n = narrow.addModel(mannequin(), {0, 0, 0});
    CHECK(animation::setUpPlayer(narrow, n) && now.y > 0.8f);
    for (const float side : {-0.8f, 0.8f}) {
        const entt::entity post = narrow.add(PrimitiveType::Cube, {side, 1, 2});
        narrow.transform(post).scale        = {0.8f, 2, 0.8f};
        narrow.find<RigidBody>(post)->type = RigidBody::Type::Static;
    }
    Runtime through(narrow, view);
    through.step(1.5f, {}, glm::vec2(0.0f, 1.0f));
    CHECK(narrow.transform(n).position.z > 3.0f);

    // Each foot on a step of its own: the hips go down so that the lower one gets there.
    Scene steps;
    Camera other;
    const entt::entity s = steps.addModel(mannequin(), {0, 0, 0});
    steps.registry().remove<RigidBody>(s);
    CHECK(animation::setUpWalking(steps, s));
    steps.find<Animator>(s)->layers[0].states[0].points.resize(1);
    const auto ankles = [&](Runtime& g) {
        g.step(1.0f, {}, std::nullopt);
        return std::array<float, 3>{animation::bone(steps, s, "DEF-foot.L")->position.y, animation::bone(steps, s, "DEF-foot.R")->position.y, animation::bone(steps, s, "DEF-hips")->position.y};
    };
    std::array<float, 3> flat, uneven;
    const entt::entity   left = steps.add(PrimitiveType::Cube, {0.5f, -0.5f, 0}), right = steps.add(PrimitiveType::Cube, {-0.5f, -0.5f, 0});
    for (const entt::entity x : {left, right}) steps.find<RigidBody>(x)->type = RigidBody::Type::Static;
    steps.environment.groundCollision = false;
    { Runtime g(steps, other); flat = ankles(g); }
    steps.transform(left).position.y -= 0.25f;
    { Runtime g(steps, other); uneven = ankles(g); }
    CHECK(std::abs(uneven[0] - flat[0] + 0.25f) < 0.02f && std::abs(uneven[1] - flat[1]) < 0.02f && uneven[2] < flat[2] - 0.1f && uneven[2] > flat[2] - 0.3f);
    // In the air, legs hang as in the clip.
    steps.transform(left).position.y = steps.transform(right).position.y = -10.0f;
    { Runtime g(steps, other); uneven = ankles(g); }
    CHECK(std::abs(uneven[2] - flat[2]) < 0.01f && std::abs(uneven[0] - flat[0]) < 0.03f);
}

}  // namespace

void testAnimation() {
    testImport();
    testChannels();
    testStates();
    testLayersAndSources();
    testIkAndBones();
    testFiles();
    testLooks();
    testClipFiles();
    testRootMotion();
    testMannequin();
}
