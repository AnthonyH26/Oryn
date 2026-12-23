#include "scene/CameraDirector.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace {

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

void lookFrom(const Transform& t, float& yaw, float& pitch) {
    const glm::vec3 back = -t.forward();
    yaw   = std::atan2(back.x, back.z);
    pitch = std::clamp(std::asin(std::clamp(back.y, -1.0f, 1.0f)), glm::radians(-89.0f), glm::radians(89.0f));
}

entt::entity firstPlayer(const Scene& scene) {
    // The lowest id is the oldest one.
    entt::entity first = entt::null;
    for (const entt::entity e : scene.registry().view<const PlayerController>()) {
        if (first == entt::null || scene.id(e) < scene.id(first)) first = e;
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
    return scene.transform(target == entt::null ? camera : target).position;
}

CameraPose poseOf(const Scene& scene, entt::entity e, const glm::vec3& pivot, float yaw, float pitch) {
    const GameCamera& c = *scene.find<GameCamera>(e);
    const Transform&  t = scene.transform(e);
    CameraPose        p{t.position, t.orientation(), c.fov, c.nearPlane, std::max(c.farPlane, c.nearPlane + 0.1f)};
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

CameraPose poseOf(const Camera& c) {
    return {c.position(), c.rotation ? *c.rotation : lookAlong(c.target - c.position(), {1, 0, 0, 0}), glm::degrees(c.fovY), c.nearPlane, c.farPlane};
}

}  // namespace

void CameraPose::applyTo(Camera& c) const {
    c.rotation  = rotation;
    c.eye       = position;
    c.fovY      = glm::radians(fov);
    c.nearPlane = nearPlane;
    c.farPlane  = farPlane;
    c.distance  = 12.0f;  // the sun's shadows are sharpest around the target
    c.target    = position + rotation * glm::vec3(0.0f, 0.0f, -c.distance);
}

void CameraDirector::start(const Scene& scene, Camera& camera) {
    *this  = {};
    orbit_ = camera;
    update(scene, 0.0f, camera);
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
    for (const entt::entity e : scene.registry().view<const GameCamera>()) cameras.push_back(e);
    std::sort(cameras.begin(), cameras.end(), [&](entt::entity a, entt::entity b) { return scene.id(a) < scene.id(b); });
    for (const entt::entity e : cameras) {
        const GameCamera* c = scene.find<GameCamera>(e);
        if (!c->automatic || c->startTime > time_ + kTolerance) continue;
        if (c->duration > 0.0f && time_ + kTolerance >= c->startTime + c->duration) continue;
        if (best && (c->startTime < best->startTime || (c->startTime == best->startTime && (best->duration > 0.0f || c->duration <= 0.0f)))) continue;
        best   = c;
        bestId = scene.id(e);
    }
    return bestId;
}

void CameraDirector::update(const Scene& scene, float dt, Camera& camera) {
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
            camera.target = glm::mix(camera.target, scene.transform(player).position, 1.0f - std::exp(-10.0f * dt));
        }
        return;
    }

    const entt::entity e = scene.findById(want);
    const GameCamera&  c = *scene.find<GameCamera>(e);
    if (want != active_) {
        if (!active_ && !first) orbit_ = camera;
        from_    = active_ ? last_ : poseOf(camera);
        blend_   = first ? 0.0f : chosen_ && chosenBlend_ >= 0.0f ? chosenBlend_ : c.blend;
        blended_ = 0.0f;
        active_  = want;
        pivot_   = pivotOf(scene, e);
        if (std::find(entered_.begin(), entered_.end(), want) == entered_.end()) {
            entered_.push_back(want);
            if (mouseLook(scene, want)) lookFrom(scene.transform(e), camera.yaw, camera.pitch);
        }
    }
    // Eyes are fixed to the head; other cameras trail a little, which hides small bumps.
    const glm::vec3 pivot = pivotOf(scene, e);
    const bool      trail = c.mode == GameCamera::Mode::ThirdPerson || c.mode == GameCamera::Mode::Follow;
    pivot_                = trail ? glm::mix(pivot_, pivot, 1.0f - std::exp(-12.0f * dt)) : pivot;

    CameraPose pose = poseOf(scene, e, pivot_, camera.yaw, camera.pitch);
    if (blended_ < blend_) {
        blended_      = std::min(blended_ + dt, blend_);
        const float x = blended_ / blend_, t = x * x * (3.0f - 2.0f * x);
        pose.position = glm::mix(from_.position, pose.position, t);
        pose.rotation = glm::slerp(from_.rotation, pose.rotation, t);
        pose.fov      = glm::mix(from_.fov, pose.fov, t);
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

CameraPose CameraDirector::preview(const Scene& scene, entt::entity camera) {
    float yaw = 0.0f, pitch = 0.0f;
    lookFrom(scene.transform(camera), yaw, pitch);
    return poseOf(scene, camera, pivotOf(scene, camera), yaw, pitch);
}
