#include "scene/CameraDirector.h"

#include "scene/SceneJson.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace {

constexpr float kBall = 0.15f;  // kept free around the view, so that it doesn't look into a wall beside it

glm::quat lookAlong(const glm::vec3& direction, const glm::quat& fallback) {
    const float length = glm::length(direction);
    if (length < 1e-4f) return fallback;
    const glm::vec3 d = direction / length;
    return glm::quatLookAt(d, std::abs(d.y) > 0.999f ? glm::vec3(0, 0, -1) : glm::vec3(0, 1, 0));
}

// Unit vector from what an orbiting camera looks at towards the camera.
glm::vec3 backwards(float yaw, float pitch) {
    return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
}

void lookFrom(const WorldTransform& t, float& yaw, float& pitch) {
    const glm::vec3 back = -t.forward();
    yaw   = std::atan2(back.x, back.z);
    pitch = std::clamp(std::asin(std::clamp(back.y, -1.0f, 1.0f)), glm::radians(-89.0f), glm::radians(89.0f));
}

entt::entity firstPlayer(const Scene& scene) {
    // The one that belongs to whoever plays here, or else the oldest one, which has the lowest id.
    entt::entity first = entt::null;
    for (const entt::entity e : scene.registry().view<const PlayerController>()) {
        if (scene.has<Navigator>(e) || scene.foreign(e)) continue;  // moves by itself, or with another player
        const bool own = scene.has<PlayersEntity>(e), before = first != entt::null && scene.has<PlayersEntity>(first);
        if (first == entt::null || (own != before ? own : scene.id(e) < scene.id(first))) first = e;
    }
    return first;
}

// The entity a camera follows or looks at. Only fixed cameras can do without.
entt::entity targetOf(const Scene& scene, entt::entity camera) {
    const GameCamera&  c = *scene.find<GameCamera>(camera);
    const entt::entity e = c.target ? scene.findById(c.target) : entt::entity{entt::null};
    if (e != entt::null || c.mode == GameCamera::Mode::Fixed) return e == camera ? entt::entity{entt::null} : e;
    return firstPlayer(scene);
}

glm::vec3 pivotOf(const Scene& scene, entt::entity camera) {
    const entt::entity target = targetOf(scene, camera);
    return scene.world(target == entt::null ? camera : target).position;
}

CameraPose poseOf(const Scene& scene, entt::entity e, const glm::vec3& pivot, float yaw, float pitch) {
    const GameCamera& c = *scene.find<GameCamera>(e);
    const WorldTransform t = scene.world(e);
    CameraPose        p{t.position, t.rotation, c.fov, c.nearPlane, std::max(c.farPlane, c.nearPlane + 0.1f), c.orthographic};
    switch (c.mode) {
        case GameCamera::Mode::FirstPerson:
            p.position = pivot + c.offset;
            p.rotation = lookAlong(-backwards(yaw, pitch), p.rotation);
            break;
        case GameCamera::Mode::ThirdPerson:
            p.position = pivot + c.offset + backwards(yaw, pitch) * c.distance;
            p.rotation = lookAlong(-backwards(yaw, pitch), p.rotation);
            break;
        case GameCamera::Mode::Follow:
            p.position = pivot + c.offset;
            p.rotation = lookAlong(-c.offset, p.rotation);
            break;
        default:
            if (targetOf(scene, e) != entt::null) p.rotation = lookAlong(pivot - p.position, p.rotation);
    }
    return p;
}

// Turns the view the short way, until what is in focus is seen beyond the target and a little above the middle.
void turnTo(const glm::vec3& focus, const glm::vec3& center, float dt, float& yaw, float& pitch) {
    const glm::vec3 to   = focus - center;
    const float     flat = std::hypot(to.x, to.z), pull = 1.0f - std::exp(-9.0f * dt);
    if (flat < 0.3f) return;  // right above or below: any direction would be as good
    yaw += std::remainder(std::atan2(-to.x, -to.z) - yaw, glm::two_pi<float>()) * pull;
    // As if it was at least 4 m away: right in front of the target, the view would otherwise look down on both.
    pitch += (std::clamp(std::atan2(-to.y, std::max(flat, 4.0f)) + glm::radians(9.0f), glm::radians(-35.0f), glm::radians(60.0f)) - pitch) * pull;
}

// Comes closer at once, as nothing may be in between, but goes away again slowly.
void follow(float& arm, float room, float dt) { arm = room < arm ? room : glm::mix(arm, room, 1.0f - std::exp(-6.0f * dt)); }

CameraPose poseOf(const Camera& c) {
    return {c.position(), c.rotation ? *c.rotation : lookAlong(c.target - c.position(), {1, 0, 0, 0}), glm::degrees(c.fovY), c.nearPlane, c.farPlane, c.orthographic};
}

}  // namespace

void CameraPose::applyTo(Camera& c) const {
    c.rotation  = rotation;
    c.eye       = position;
    c.fovY      = glm::radians(fov);
    c.nearPlane = nearPlane;
    c.farPlane  = farPlane;
    c.orthographic = orthographic;
    c.distance  = 12.0f;  // the sun's shadows are sharpest around the target
    c.target    = position + rotation * glm::vec3(0.0f, 0.0f, -c.distance);
}

void CameraDirector::start(const Scene& scene, Camera& camera) {
    *this  = {};
    orbit_ = camera;
    update(scene, 0.0f, camera);
}

namespace {
using SceneJson::json;

json toJson(const Camera& c) { return {{"target", SceneJson::toJson(c.target)}, {"yaw", c.yaw}, {"pitch", c.pitch}, {"distance", c.distance}, {"arm", std::min(c.arm, 1e6f)}}; }
void read(const json& j, Camera& c) {
    SceneJson::read(j, "target", c.target);
    SceneJson::read(j, "yaw", c.yaw, -1e6f, 1e6f);
    SceneJson::read(j, "pitch", c.pitch, -1.58f, 1.58f);
    SceneJson::read(j, "distance", c.distance, 0.01f, 1e6f);
    SceneJson::read(j, "arm", c.arm, 0.0f, 1e6f);
}
json toJson(const CameraPose& p) {
    return {{"position", SceneJson::toJson(p.position)}, {"rotation", SceneJson::toJson(p.rotation)}, {"fov", p.fov}, {"near", p.nearPlane}, {"far", p.farPlane}, {"orthographic", p.orthographic}};
}
void read(const json& j, CameraPose& p) {
    SceneJson::read(j, "position", p.position);
    SceneJson::read(j, "rotation", p.rotation);
    SceneJson::read(j, "fov", p.fov, 0.1f, 179.0f);
    SceneJson::read(j, "near", p.nearPlane, 1e-5f, 1e6f);
    SceneJson::read(j, "far", p.farPlane, 1e-5f, 1e9f);
    SceneJson::read(j, "orthographic", p.orthographic, 0.0f, 1e6f);
}
}  // namespace

json CameraDirector::save(const Camera& camera) const {
    return {{"view", toJson(camera)}, {"orbit", toJson(orbit_)}, {"time", time_}, {"active", active_}, {"chosen", chosen_}, {"chosenBlend", chosenBlend_},
            {"from", toJson(from_)}, {"last", toJson(last_)}, {"blend", blend_}, {"blended", blended_}, {"pivot", SceneJson::toJson(pivot_)}, {"arm", arm_}, {"eyes", SceneJson::toJson(eyes_)}, {"entered", entered_}};
}

void CameraDirector::restore(const json& saved, Camera& camera) {
    *this        = {};
    camera.arm   = Camera{}.arm;
    orbit_       = camera;
    read(saved.at("view"), camera);
    read(saved.at("orbit"), orbit_);
    read(saved.at("from"), from_);
    read(saved.at("last"), last_);
    time_        = saved.at("time").get<float>();
    active_      = saved.at("active").get<EntityId>();
    chosen_      = saved.at("chosen").get<EntityId>();
    chosenBlend_ = saved.at("chosenBlend").get<float>();
    blend_       = saved.at("blend").get<float>();
    blended_     = saved.at("blended").get<float>();
    arm_         = saved.at("arm").get<float>();
    entered_     = saved.at("entered").get<std::vector<EntityId>>();
    SceneJson::read(saved, "pivot", pivot_);
    eyes_ = {0.0f, 0.0f, pivot_.y};
    SceneJson::read(saved, "eyes", eyes_);
}

void CameraDirector::use(EntityId camera, float blendSeconds) {
    chosen_      = camera;
    chosenBlend_ = blendSeconds;
}

// The one that started last. Of those that start together, one with a limited duration goes first.
EntityId CameraDirector::scheduled(const Scene& scene) const {
    constexpr float   kTolerance = 1e-4f;  // time is a sum of many small steps
    const GameCamera* best       = nullptr;
    EntityId          bestId     = 0;
    std::vector<entt::entity> cameras;  // in the order they were made
    for (const entt::entity e : scene.registry().view<const GameCamera>()) if (!scene.foreign(e)) cameras.push_back(e);
    std::sort(cameras.begin(), cameras.end(), [&](entt::entity a, entt::entity b) { return scene.id(a) < scene.id(b); });
    for (const entt::entity e : cameras) {
        const GameCamera* c = scene.find<GameCamera>(e);
        if (!c->automatic || !c->picture.empty() || c->startTime > time_ + kTolerance) continue;
        if (c->duration > 0.0f && time_ + kTolerance >= c->startTime + c->duration) continue;
        if (best && (c->startTime < best->startTime || (c->startTime == best->startTime && (best->duration > 0.0f || c->duration <= 0.0f)))) continue;
        best   = c;
        bestId = scene.id(e);
    }
    return bestId;
}

// Walking up stairs lifts a body in jerks, which is hard to look at through its eyes: they follow as if on a spring that doesn't swing.
float CameraDirector::overSteps(float height, bool grounded, float dt) {
    constexpr float kFirm = 20.0f, kMost = 0.35f;
    float&          off   = eyes_.x;
    float&          speed = eyes_.y;
    const float     by    = height - eyes_.z;
    eyes_.z               = height;
    if (std::abs(by) > 0.5f) off = speed = 0.0f;  // it was put somewhere else
    else if (grounded) off = std::clamp(off - by, -kMost, kMost);
    const float pull = speed + kFirm * off, fade = std::exp(-kFirm * dt);
    off   = (off + pull * dt) * fade;
    speed = (speed - kFirm * pull * dt) * fade;
    return height + off;
}

void CameraDirector::update(const Scene& scene, float dt, Camera& camera, const CameraSurroundings& around) {
    const bool first = time_ == 0.0f && active_ == 0;
    time_ += dt;
    auto isCamera = [&](EntityId id) { const entt::entity e = id ? scene.findById(id) : entt::entity{entt::null}; return e != entt::null && scene.has<GameCamera>(e); };
    if (!isCamera(chosen_)) chosen_ = 0;
    const EntityId want = chosen_ ? chosen_ : scheduled(scene);

    if (want == 0) {
        if (active_) {
            orbit_.yaw   = camera.yaw;
            orbit_.pitch = camera.pitch;
            orbit_.frame = camera.frame;
            camera       = orbit_;
            active_      = 0;
        }
        if (const entt::entity player = firstPlayer(scene); player != entt::null) {
            const glm::vec3 center = scene.world(player).position;
            camera.target          = glm::mix(camera.target, center, 1.0f - std::exp(-10.0f * dt));
            if (around.clearance) {
                // The target trails behind the player, and must not cut corners.
                camera.target = glm::mix(center, camera.target, around.clearance(center, camera.target, kBall));
                camera.arm    = std::min(camera.arm, camera.distance);
                follow(camera.arm, camera.distance * around.clearance(camera.target, camera.target + backwards(camera.yaw, camera.pitch) * camera.distance, kBall), dt);
            }
        }
        return;
    }

    const entt::entity e = scene.findById(want);
    const GameCamera&  c = *scene.find<GameCamera>(e);
    const bool         cut    = want != active_;
    const entt::entity target = targetOf(scene, e);
    glm::vec3          pivot  = pivotOf(scene, e);
    if (mouseLook(scene, want) && around.lowered && target != entt::null) pivot.y -= around.lowered(target);
    if (cut) {
        if (!active_ && !first) orbit_ = camera;
        from_    = active_ ? last_ : poseOf(camera);
        blend_   = first ? 0.0f : chosen_ && chosenBlend_ >= 0.0f ? chosenBlend_ : c.blend;
        blended_ = 0.0f;
        active_  = want;
        pivot_   = pivot;
        eyes_    = {0.0f, 0.0f, pivot.y};
        if (std::find(entered_.begin(), entered_.end(), want) == entered_.end()) {
            entered_.push_back(want);
            if (mouseLook(scene, want)) lookFrom(scene.world(e), camera.yaw, camera.pitch);
        }
    }
    if (c.mode == GameCamera::Mode::FirstPerson && target != entt::null && around.grounded) pivot.y = overSteps(pivot.y, around.grounded(target), dt);
    // Eyes are fixed to the head; other cameras trail a little, which hides small bumps.
    const bool trail = c.mode == GameCamera::Mode::ThirdPerson || c.mode == GameCamera::Mode::Follow;
    pivot_           = trail ? glm::mix(pivot_, pivot, 1.0f - std::exp(-12.0f * dt)) : pivot;

    if (const entt::entity focus = c.focus ? scene.findById(c.focus) : entt::entity{entt::null}; c.mode == GameCamera::Mode::ThirdPerson && focus != entt::null && focus != target) {
        turnTo(scene.world(focus).position, pivot_ + c.offset, dt, camera.yaw, camera.pitch);
    }
    CameraPose pose = poseOf(scene, e, pivot_, camera.yaw, camera.pitch);
    if (c.mode == GameCamera::Mode::ThirdPerson) {
        float room = c.distance;
        if (c.avoidWalls && around.clearance) {
            // First from the target to the point that it circles, which can be beside or above it.
            const glm::vec3 center = glm::mix(pivot, pivot_ + c.offset, around.clearance(pivot, pivot_ + c.offset, kBall));
            const glm::vec3 back   = backwards(camera.yaw, camera.pitch);
            room *= around.clearance(center, center + back * c.distance, kBall);
            arm_ = cut ? room : std::min(arm_, c.distance);
            follow(arm_, room, dt);
            pose.position = center + back * arm_;
        } else arm_ = room;
    }
    if (blended_ < blend_) {
        blended_      = std::min(blended_ + dt, blend_);
        const float x = blended_ / blend_, t = x * x * (3.0f - 2.0f * x);
        pose.position = glm::mix(from_.position, pose.position, t);
        pose.rotation = glm::slerp(from_.rotation, pose.rotation, t);
        pose.fov      = glm::mix(from_.fov, pose.fov, t);
        if (from_.orthographic > 0.0f && pose.orthographic > 0.0f) pose.orthographic = glm::mix(from_.orthographic, pose.orthographic, t);
    }
    last_ = pose;
    pose.applyTo(camera);
}

bool CameraDirector::mouseLook(const Scene& scene, EntityId camera) {
    const entt::entity e = camera ? scene.findById(camera) : entt::entity{entt::null};
    const GameCamera*  c = e == entt::null ? nullptr : scene.find<GameCamera>(e);
    return c && (c->mode == GameCamera::Mode::FirstPerson || c->mode == GameCamera::Mode::ThirdPerson);
}

entt::entity CameraDirector::hidden(const Scene& scene, EntityId camera) {
    const entt::entity e = camera ? scene.findById(camera) : entt::entity{entt::null};
    const GameCamera*  c = e == entt::null ? nullptr : scene.find<GameCamera>(e);
    return c && c->mode == GameCamera::Mode::FirstPerson ? targetOf(scene, e) : entt::entity{entt::null};
}

entt::entity CameraDirector::hiddenNow(const Scene& scene) const {
    const entt::entity e = active_ ? scene.findById(active_) : entt::entity{entt::null};
    const GameCamera*  c = e == entt::null ? nullptr : scene.find<GameCamera>(e);
    if (c && c->mode == GameCamera::Mode::ThirdPerson && arm_ < std::min(0.5f, c->distance)) return targetOf(scene, e);
    return hidden(scene, active_);
}

CameraPose CameraDirector::preview(const Scene& scene, entt::entity camera) {
    float yaw = 0.0f, pitch = 0.0f;
    lookFrom(scene.world(camera), yaw, pitch);
    return poseOf(scene, camera, pivotOf(scene, camera), yaw, pitch);
}
