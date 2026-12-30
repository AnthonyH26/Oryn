#include "scene/ModelParts.h"

#include "assets/Files.h"
#include "render/MeshLibrary.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>
#include <stdexcept>

namespace modelparts {
namespace {

// Without what a transform cannot have, such as leaning.
WorldTransform split(const glm::mat4& m) {
    WorldTransform t;
    glm::mat3      turn(1.0f);
    t.position = glm::vec3(m[3]);
    for (int c = 0; c < 3; ++c) {
        t.scale[c] = glm::length(glm::vec3(m[c]));
        turn[c]    = glm::vec3(m[c]) / t.scale[c];
    }
    turn[1] = glm::normalize(turn[1] - turn[0] * glm::dot(turn[0], turn[1]));
    turn[2] = glm::cross(turn[0], turn[1]);
    t.rotation = glm::normalize(glm::quat_cast(turn));
    return t;
}

}  // namespace

std::vector<EntityData> entities(const ImportedParts& parts, const std::string& path) {
    std::vector<EntityData>     all(1);
    std::vector<WorldTransform> placed(1);
    const std::string       file = files::fileName(path);
    all[0].id   = 1;
    all[0].name = file.substr(0, file.rfind('.'));

    // Which nodes have something to be seen, and how many children of those.
    const size_t           count = parts.nodes.size();
    std::vector<char>      used(count, 0);
    std::vector<int>       below(count, 0);
    std::vector<glm::mat4> world(count);
    std::vector<size_t>    entity(count, 0);  // that its children belong to
    for (size_t i = 0; i < count; ++i) world[i] = parts.nodes[i].parent < 0 ? parts.nodes[i].local : world[static_cast<size_t>(parts.nodes[i].parent)] * parts.nodes[i].local;
    for (size_t i = count; i-- > 0;) {
        used[i] |= parts.nodes[i].mesh >= 0;
        if (used[i] && parts.nodes[i].parent >= 0) used[static_cast<size_t>(parts.nodes[i].parent)] = 1, ++below[static_cast<size_t>(parts.nodes[i].parent)];
    }

    const auto roots = std::ranges::count_if(std::views::iota(size_t(0), count), [&](size_t i) { return used[i] && parts.nodes[i].parent < 0; });

    glm::vec3  lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    const auto add = [&](const std::string& name, size_t parent, const glm::mat4& at) {
        EntityData d;
        d.id        = static_cast<EntityId>(all.size() + 1);
        d.parent    = all[parent].id;
        d.name      = name;
        placed.push_back(split(at));
        d.transform = placed[parent].toLocal(placed.back()).asTransform();
        all.push_back(std::move(d));
        return all.size() - 1;
    };
    for (size_t i = 0; i < count; ++i) {
        const ImportedParts::Node& n      = parts.nodes[i];
        const size_t               parent = n.parent < 0 ? 0 : entity[static_cast<size_t>(n.parent)];
        entity[i]                         = parent;
        if (!used[i]) continue;
        const bool nothing = std::abs(glm::determinant(glm::mat3(world[i]))) < 1e-18f;  // scaled to zero, which hides it
        if (n.mesh < 0 || nothing) {
            // Exporters like to put one thing after another around everything.
            const bool only = n.parent < 0 ? roots == 1 : below[static_cast<size_t>(n.parent)] == 1 && parts.nodes[static_cast<size_t>(n.parent)].mesh < 0;
            if (below[i] > 1 && !nothing && !only) entity[i] = add(n.name, parent, glm::determinant(glm::mat3(world[i])) < 0.0f ? glm::translate(glm::mat4(1.0f), glm::vec3(world[i][3])) : world[i]);
            continue;
        }
        const ImportedParts::Mesh& mesh   = parts.meshes[static_cast<size_t>(n.mesh)];
        const glm::vec3            center = mesh.center;
        glm::mat4                  at     = world[i];
        if (glm::determinant(glm::mat3(at)) < 0.0f) at[0] = -at[0];  // the mesh is a mirrored one then
        // Library meshes are around their middle. What turns around something else, such as a door, gets an entity for that point.
        const glm::vec3 size = mesh.model.halfExtents * mesh.model.originalSize;
        const glm::vec3 up   = glm::abs(glm::transpose(glm::mat3(at))[1]);  // of the world, as the mesh sees it
        const int       high = up.x > up.y && up.x > up.z ? 0 : up.y > up.z ? 1 : 2;
        bool            hinge = false, near = true;
        for (int c = 0; c < 3; ++c) {
            near &= std::abs(center[c]) <= size[c] * 1.1f + 1e-4f;
            hinge |= c != high && std::abs(center[c]) > size[c] * 0.3f + 1e-4f;
        }
        size_t top = parent;
        if (hinge && near) top = entity[i] = add(n.name, parent, at);
        const glm::mat4 whole = at * glm::translate(glm::mat4(1.0f), center) * glm::scale(glm::mat4(1.0f), glm::vec3(mesh.model.originalSize));
        const size_t    e     = add(hinge && near ? n.name + " mesh" : n.name, top, whole);
        if (!(hinge && near)) entity[i] = e;
        EntityData& d         = all[e];
        d.get<MeshRenderer>() = MeshRenderer{PrimitiveType::Cube, path + "#" + mesh.name, -1};
        for (int k = 0; k < 8; ++k) {
            const glm::vec3 p = glm::vec3(whole * glm::vec4(mesh.model.halfExtents * glm::vec3(k & 1 ? 1 : -1, k & 2 ? 1 : -1, k & 4 ? 1 : -1), 1.0f));
            lo = glm::min(lo, p), hi = glm::max(hi, p);
        }
    }
    if (all.size() < 2) throw std::runtime_error("the file has nothing to be seen");

    // The top is below the middle. Everything keeps the size that it was made with, unless that makes no sense.
    const float     longest = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z}), scale = longest >= 0.1f && longest <= 5000.0f ? 1.0f : 1.0f / longest;
    const glm::vec3 foot((lo.x + hi.x) * 0.5f, lo.y, (lo.z + hi.z) * 0.5f);
    for (EntityData& d : all) if (d.parent == all[0].id) d.transform.position -= foot;
    all[0].transform.scale = glm::vec3(scale);
    return all;
}

entt::entity add(Scene& scene, const std::string& requested, const glm::vec3& position, std::string& problem) {
    const std::string path = files::normalized(requested);
    try {
        const std::shared_ptr<const ImportedParts> parts = MeshLibrary::loadParts(path);
        std::vector<EntityData>                    all   = entities(*parts, path);
        for (EntityData& d : all) {
            auto& mesh = d.get<MeshRenderer>();
            if (!mesh) continue;
            mesh->modelId = MeshLibrary::load(mesh->modelPath, problem);
            if (mesh->modelId < 0) throw std::runtime_error(problem);
            d.get<Surface>() = defaultSurface(&*mesh);
            RigidBody& body  = d.get<RigidBody>().emplace();
            body.type        = RigidBody::Type::Static;
            body.shape       = RigidBody::Shape::Mesh;
        }
        all[0].transform.position = position;
        problem.clear();
        for (const std::string& note : parts->notes) problem += (problem.empty() ? "" : "; ") + note;
        return scene.insert(std::move(all)).front();
    } catch (const std::exception& e) {
        problem = e.what();
        return entt::null;
    }
}

}  // namespace modelparts
