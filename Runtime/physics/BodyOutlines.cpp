#include "physics/BodyOutlines.h"

#include "core/Jobs.h"
#include "physics/PhysicsWorld.h"
#include "physics/Shapes.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <cmath>

struct BodyOutlines::Cache {
    struct Shape {
        std::vector<shapes::Edge> edges;
        std::array<shapes::Edge, 12> box;
        glm::vec3                 centre{0.0f};
        float                     radius = 0.0f;
    };
    std::map<shapes::Key, Shape> shapes;

    static Shape of(const JPH::Shape& shape) {
        Shape s;
        s.edges = shapes::edgesOf(shape);
        glm::vec3 low(1e30f), high(-1e30f);
        for (const auto& [a, b] : s.edges) low = glm::min(low, glm::min(a, b)), high = glm::max(high, glm::max(a, b));
        if (s.edges.empty()) low = high = glm::vec3(0.0f);
        s.centre = (low + high) * 0.5f;
        s.radius = glm::distance(low, high) * 0.5f;
        for (int axis = 0; axis < 3; ++axis) for (int i = 0; i < 4; ++i) {
            glm::vec3 a = low;
            if (i & 1) a[(axis + 1) % 3] = high[(axis + 1) % 3];
            if (i & 2) a[(axis + 2) % 3] = high[(axis + 2) % 3];
            glm::vec3 b = a;
            b[axis]     = high[axis];
            s.box[static_cast<size_t>(axis * 4 + i)] = {a, b};
        }
        return s;
    }
};

BodyOutlines::BodyOutlines() : cache_(std::make_unique<Cache>()) { shapes::startJolt(); }
BodyOutlines::~BodyOutlines() = default;

void BodyOutlines::collect(const Scene& scene, const PhysicsWorld* playing, const glm::mat4& viewProj, std::vector<DebugLine>& lines, entt::entity only) {
    // The six sides of the picture.
    std::array<glm::vec4, 6> planes;
    const glm::mat4          rows = glm::transpose(viewProj);
    planes = {rows[3] + rows[0], rows[3] - rows[0], rows[3] + rows[1], rows[3] - rows[1], rows[2], rows[3] - rows[2]};
    for (glm::vec4& p : planes) p /= std::max(glm::length(glm::vec3(p)), 1e-9f);

    struct Drawn {
        const Cache::Shape* shape;
        WorldTransform      world;
        uint32_t            color;
        size_t              first = 0;
        bool                whole = true;
    };
    std::vector<Drawn>                  drawn;
    std::vector<std::unique_ptr<Cache::Shape>> crouched;
    if (cache_->shapes.size() > 4096) cache_->shapes.clear();  // such as while something is scaled

    const auto add = [&](entt::entity e) {
        const MeshRenderer*  mesh  = scene.find<MeshRenderer>(e);
        const RigidBody*     body  = scene.find<RigidBody>(e);
        const Terrain*       land  = scene.find<Terrain>(e);
        const WorldTransform world = scene.world(e);
        const shapes::Use    use   = shapes::useOf(scene, e, world.scale);
        const Cache::Shape*  shape = nullptr;
        if (const JPH::Shape* low = playing ? playing->crouchedShape(scene, e) : nullptr; low && shapes::walks(scene, e)) {
            shape = crouched.emplace_back(std::make_unique<Cache::Shape>(Cache::of(*low))).get();
        } else {
            const auto [it, isNew] = cache_->shapes.try_emplace(shapes::keyOf(mesh, body, world.scale, use, land));
            if (isNew) if (const auto made = shapes::make(mesh, body, world.scale, use, land)) it->second = Cache::of(*made);
            shape = &it->second;
        }
        const glm::vec4 centre(world.position + world.rotation * shape->centre, 1.0f);
        for (const glm::vec4& p : planes) if (glm::dot(p, centre) < -shape->radius) return;
        const glm::vec3 color = shapes::walks(scene, e) ? kPlayer : shapes::isTrigger(scene, e) ? kTrigger : use == shapes::Use::Surface ? kStatic : kDynamic;
        drawn.push_back({shape, world, glm::packUnorm4x8(glm::vec4(color, 1.0f))});
    };
    if (only != entt::null) {
        if (scene.has<RigidBody>(only) || shapes::walks(scene, only)) add(only);
    } else {
        for (const entt::entity e : scene.registry().view<const RigidBody>()) add(e);
        for (const entt::entity e : scene.registry().view<const PlayerController>()) if (!scene.has<RigidBody>(e)) add(e);
        for (const entt::entity e : scene.registry().view<const Navigator>()) if (!scene.has<RigidBody>(e) && !scene.has<PlayerController>(e)) add(e);
    }

    size_t count = lines.size();
    for (Drawn& d : drawn) {
        d.first = count;
        if (count + d.shape->edges.size() > kMaxLines) d.whole = false;
        count += d.whole ? d.shape->edges.size() : d.shape->box.size();
        if (count > kMaxLines) {
            count = d.first;
            drawn.resize(static_cast<size_t>(&d - drawn.data()));
            break;
        }
    }
    lines.resize(count);
    jobs::parallelFor(drawn.size(), 256, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const Drawn&    d    = drawn[i];
            const glm::mat3 turn = glm::mat3_cast(d.world.rotation);
            DebugLine*      out  = lines.data() + d.first;
            const auto      put  = [&](const auto& edges) {
                for (const shapes::Edge& e : edges) *out++ = {d.world.position + turn * e.from, d.color, d.world.position + turn * e.to};
            };
            if (d.whole) put(d.shape->edges);
            else put(d.shape->box);
        }
    });
}
