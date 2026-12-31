#pragma once

// Where characters can walk: the tops of everything that doesn't move, without steep slopes, low places and what is too
// narrow. It is made of square tiles, so that only those have to be made again where something has changed.

#include "scene/Components.h"

#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

class Scene;

class NavMesh {
public:
    NavMesh();
    ~NavMesh();
    NavMesh(const NavMesh&)            = delete;
    NavMesh& operator=(const NavMesh&) = delete;

    // Takes over what has changed since the last time, on all cores. Returns whether anything did. Cheap if not.
    // `most`: so many tiles at once, and the others with build(), so that a game doesn't stop when a lot is new; except for the first time.
    // Those that are nearest to one of the places come first.
    bool update(const Scene& scene, size_t most = SIZE_MAX, std::span<const glm::vec3> first = {});
    bool build(size_t most, std::span<const glm::vec3> first = {});
    bool pending() const;  // whether there is more to build

    struct Path {
        std::vector<glm::vec3> points;            // on the ground; the first is near the start. Empty if there is no ground near it
        bool                   complete = false;  // whether it leads to the end, and not only as near to it as possible
    };
    Path                     path(const glm::vec3& from, const glm::vec3& to) const;
    std::optional<glm::vec3> nearest(const glm::vec3& point, float distance = 4.0f) const;  // walkable place
    // One that can be reached from there; `random` are numbers from 0 to 1.
    std::optional<glm::vec3> randomPlace(const glm::vec3& around, float radius, const std::function<float()>& random) const;
    // Whether one can walk straight there.
    bool                     clear(const glm::vec3& from, const glm::vec3& to) const;

    // To draw it: three corners for each triangle.
    std::vector<glm::vec3> triangles(const glm::vec3& around, float distance) const;

    struct Info {
        int  tiles = 0, triangles = 0;
        bool cut   = false;  // the scene is larger than what is covered
    };
    Info info() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
