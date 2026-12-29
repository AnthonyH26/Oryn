#include "physics/Placement.h"

#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace placement {
namespace {
std::optional<WorldBox> own(const Scene& scene, entt::entity e) {
    const MeshRenderer* mesh = scene.find<MeshRenderer>(e);
    const RigidBody*    body = scene.find<RigidBody>(e);
    const Terrain*      land = scene.find<Terrain>(e);
    if (!land && !mesh && !body && !scene.has<PlayerController>(e)) return std::nullopt;
    const WorldTransform w = scene.world(e);
    glm::vec3            half(0.5f), centre(0.0f);
    bool                 round = false;
    if (mesh && mesh->modelId >= 0) half = MeshLibrary::get(mesh->modelId).halfExtents;
    if (mesh && mesh->block && mesh->block->kind == BuildingBlock::Kind::Outline) {
        glm::vec2 low(1e30f), high(-1e30f);
        for (const glm::vec2& p : mesh->block->outline) low = glm::min(low, p), high = glm::max(high, p);
        half   = glm::vec3((high.x - low.x) * 0.5f, half.y, (high.y - low.y) * 0.5f);
        centre = glm::vec3((high.x + low.x) * 0.5f, 0.0f, (high.y + low.y) * 0.5f);
    }
    else if (mesh) {
        round = mesh->shape == PrimitiveType::Sphere;
        if (mesh->shape == PrimitiveType::Plane) half.y = 0.0f;
        if (mesh->shape == PrimitiveType::Torus) half.y = 0.15f;
    } else if (body && body->shape != RigidBody::Shape::Mesh) {
        half *= glm::abs(body->shapeSize);
        centre = body->shapeOffset;
    }
    if (land) {
        const float low = land->ground->low(), high = land->ground->high(), size = land->ground->size() * 0.5f;
        half   = {size, (high - low) * 0.5f, size};
        centre = {0.0f, (low + high) * 0.5f, 0.0f};
    }
    half *= glm::abs(w.scale);
    const glm::mat3 turn = glm::mat3_cast(w.rotation);
    glm::vec3       reach(0.0f);
    for (int axis = 0; axis < 3; ++axis) {
        const glm::vec3 part = glm::abs(turn[axis] * half[axis]);
        reach += round ? part * part : part;
    }
    if (round) reach = glm::sqrt(reach);
    centre = w.position + w.rotation * (centre * w.scale);
    return WorldBox{centre - reach, centre + reach};
}
}  // namespace

std::optional<WorldBox> box(const Scene& scene, entt::entity e, bool whole) {
    if (!whole) return own(scene, e);
    std::optional<WorldBox> all;
    for (const entt::entity x : scene.subtree(e)) {
        const auto b = own(scene, x);
        if (b && all) all->add(*b);
        else if (b) all = b;
    }
    return all;
}

glm::vec4 sphere(const Scene& scene, entt::entity e) {
    const auto all = box(scene, e);
    return all ? glm::vec4(all->centre(), glm::length(all->size()) * 0.5f) : scene.bounds(e);
}

void move(Scene& scene, entt::entity e, const glm::vec3& by) {
    WorldTransform w = scene.world(e);
    w.position += by;
    if (scene.parent(e) == entt::null) scene.transform(e).position = w.position;  // the angles stay as they were written
    else scene.setWorld(e, w);
}

std::optional<Below> below(const Scene& scene, const PhysicsWorld& bodies, entt::entity e) {
    const auto b = box(scene, e);
    if (!b) return std::nullopt;
    constexpr int   kRays = 5;
    constexpr float kFar  = 10'000.0f;
    std::optional<Below> best;
    for (int i = 0; i < kRays * kRays; ++i) {
        const glm::vec2 part = glm::vec2(i % kRays, i / kRays) / float(kRays - 1) * 0.98f + 0.01f;
        glm::vec3       from(glm::mix(b->low.x, b->high.x, part.x), b->high.y + 1e-3f, glm::mix(b->low.z, b->high.z, part.y));
        for (int tries = 0; tries < 16; ++tries) {
            const auto hit = bodies.raycast(scene, from, {0.0f, -1.0f, 0.0f}, kFar, e);
            if (!hit) break;
            if (hit->entity != entt::null && scene.isWithin(hit->entity, e)) {  // a part of it
                from.y = hit->point.y - 2e-3f;
                continue;
            }
            if (hit->distance < 1e-4f) break;  // it starts within something, such as a wall that it touches
            const float gap = b->low.y - hit->point.y;
            if (!best || gap < best->gap) best = Below{hit->entity, gap};
            break;
        }
    }
    return best;
}

std::optional<Below> drop(Scene& scene, const PhysicsWorld& bodies, entt::entity e) {
    const auto found = below(scene, bodies, e);
    if (found) move(scene, e, {0.0f, -found->gap, 0.0f});
    return found;
}

void beside(Scene& scene, entt::entity e, entt::entity other, int axis, bool higher, float gap, bool centre) {
    const auto point = [&](entt::entity x) {
        const auto b = box(scene, x);
        return b ? *b : WorldBox{scene.world(x).position, scene.world(x).position};
    };
    const WorldBox mine = point(e), its = point(other);
    glm::vec3      by   = centre ? its.centre() - mine.centre() : glm::vec3(0.0f);
    if (centre && axis != 1) by.y = its.low.y - mine.low.y;
    by[axis] = higher ? its.high[axis] + gap - mine.low[axis] : its.low[axis] - gap - mine.high[axis];
    move(scene, e, by);
}

std::vector<entt::entity> repeat(Scene& scene, entt::entity e, const glm::ivec3& count, glm::vec3 distance) {
    const glm::ivec3 n = glm::max(count, glm::ivec3(1));
    const auto       b = box(scene, e);
    for (int axis = 0; axis < 3; ++axis) if (distance[axis] == 0.0f) distance[axis] = b && b->size()[axis] > 0.0f ? b->size()[axis] : 1.0f;
    const WorldTransform      first = scene.world(e);
    std::vector<entt::entity> made;
    for (int y = 0; y < n.y; ++y) for (int z = 0; z < n.z; ++z) for (int x = 0; x < n.x; ++x) {
        if (x + y + z == 0) continue;
        if (made.size() >= kMostCopies) return made;
        const entt::entity copy = scene.duplicate(e);
        move(scene, copy, first.position + glm::vec3(x, y, z) * distance - scene.world(copy).position);
        made.push_back(copy);
    }
    return made;
}

}  // namespace placement
