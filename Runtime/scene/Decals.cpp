#include "scene/Decals.h"

#include "animation/Animation.h"
#include "render/TextureLibrary.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace decals {

bool moves(const Scene& scene, entt::entity e) {
    for (; e != entt::null; e = scene.parent(e)) {
        const RigidBody* body = scene.find<RigidBody>(e);
        if ((body && body->type == RigidBody::Type::Dynamic) || scene.has<PlayerController>(e) || scene.has<Navigator>(e) || scene.has<Animator>(e) || scene.has<AnimationPose>(e)) return true;
    }
    return false;
}

entt::entity carrier(const Scene& scene, entt::entity decal) {
    entt::entity e = scene.parent(decal);
    if (e == entt::null || !moves(scene, e)) return entt::null;
    while (e != entt::null && !scene.has<MeshRenderer>(e)) e = scene.parent(e);
    return e;
}

glm::quat facing(const glm::vec3& normal, const glm::vec3& up) {
    if (glm::dot(normal, normal) < 1e-12f) return {1.0f, 0.0f, 0.0f, 0.0f};
    const glm::vec3 z = glm::normalize(normal);
    glm::vec3       y = up - z * glm::dot(z, up);
    for (const glm::vec3& other : {glm::vec3(0, 0, -1), glm::vec3(0, 1, 0)}) if (glm::dot(y, y) < 1e-4f) y = other - z * glm::dot(z, other);
    y = glm::normalize(y);
    return glm::normalize(glm::quat_cast(glm::mat3(glm::cross(y, z), y, z)));
}

entt::entity put(Scene& scene, const glm::vec3& point, const glm::vec3& normal, const glm::vec3& up, entt::entity on, const std::string& picture, float size, std::string& error) {
    Surface look;
    look.color     = glm::vec3(1.0f);
    look.roughness = 0.8f;
    glm::vec2 shape(size);
    if (!picture.empty()) {
        if (!assignTexture(look, TextureSlot::Color, picture, error)) return entt::null;
        const auto& t = TextureLibrary::get(look.colorMap.id);
        if (t.width > 0 && t.height > 0) shape *= glm::vec2(t.width, t.height) / static_cast<float>(std::max(t.width, t.height));
    }
    Transform at;
    at.setFromMatrix(glm::translate(glm::mat4(1.0f), point) * glm::mat4_cast(facing(normal, up)));
    at.scale             = glm::vec3(glm::max(shape, glm::vec2(0.01f)), std::max(size * 0.5f, 0.02f));
    const entt::entity e = scene.addDecal(at);
    scene.registry().emplace_or_replace<Surface>(e, look);
    if (on != entt::null && moves(scene, on)) scene.setParent(e, on);
    return e;
}

}  // namespace decals
