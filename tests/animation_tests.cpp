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

void testFiles() {
    Animator a;
    a.parameters  = {{"speed", AnimationParameter::Kind::Number, 0.5f, "speed"}, {"go", AnimationParameter::Kind::Trigger, 0.0f, "input:Jump"}};
    a.layers[0].states = {state("Idle", "Idle"), state("Move", "")};
    a.layers[0].states[1].blendX = "speed";
    a.layers[0].states[1].blendY = "go";
    a.layers[0].states[1].points = {{"Walk", {1, 0}}, {"Run", {4, 1}}};
    a.layers[0].states[0].speed  = 0.5f;
    a.layers[0].states[0].loop   = false;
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

}  // namespace

void testAnimation() {
    testImport();
    testChannels();
    testStates();
    testLayersAndSources();
    testIkAndBones();
    testFiles();
}
