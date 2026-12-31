#include "navigation/NavMesh.h"

#include "core/Jobs.h"
#include "physics/PhysicsWorld.h"
#include "physics/Shapes.h"
#include "render/MeshLibrary.h"
#include "scene/Scene.h"
#include "terrain/Plants.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <Recast.h>

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace {

constexpr int   kTileCells = 64;
constexpr int   kMaxSide   = 128;      // tiles
constexpr float kOrigin    = -65536.0f;  // so that all tiles have positive numbers
constexpr float kMargin    = 20.0f;    // of floor around everything
constexpr int   kMaxPolys  = 1024;     // on a path
constexpr float kReach     = 0.05f;

struct Bounds {
    glm::vec3 min{1e30f}, max{-1e30f};
    void add(const glm::vec3& p) { min = glm::min(min, p), max = glm::max(max, p); }
    bool overlaps(const Bounds& b) const { return glm::all(glm::lessThanEqual(min, b.max)) && glm::all(glm::greaterThanEqual(max, b.min)); }
    bool operator==(const Bounds&) const = default;
};

glm::vec3 inWorld(const WorldTransform& t, const glm::vec3& p) { return t.position + t.rotation * (t.scale * p); }

struct Solid {
    WorldTransform world;
    int            model = -1;
    PrimitiveType  shape = PrimitiveType::Cube;
    bool           mesh  = false;  // or a box
    TerrainPtr                                    ground;
    std::shared_ptr<const std::vector<plants::Trunk>> trunks;  // on it
    uint64_t                                      trunkKey = 0;
    std::optional<shapes::Key>                    key;  // of a body with a shape of its own
    std::shared_ptr<const std::vector<glm::vec3>> own;  // its triangles, relative to the entity but as large as in the world
    Bounds         bounds;
    bool operator==(const Solid& o) const {
        return world.position == o.world.position && world.rotation == o.world.rotation && world.scale == o.world.scale && model == o.model && shape == o.shape && mesh == o.mesh && key == o.key && (ground ? ground->form : 0) == (o.ground ? o.ground->form : 0) && trunkKey == o.trunkKey;
    }
};

struct Config {
    NavigationSettings settings;
    float              cell = 0.16f, cellHeight = 0.08f;
    float              tile() const { return cell * kTileCells; }
};

struct Data {
    unsigned char* bytes = nullptr;
    int            size  = 0;
};

const MeshData* meshOf(const Solid& s) {
    if (!s.mesh) return nullptr;
    MeshRenderer m;
    m.shape   = s.shape;
    m.modelId = s.model;
    return &m.mesh();
}

template <typename T, void (*Free)(T*)>
struct Freed {
    T* p;
    ~Freed() { Free(p); }
};

// One tile as Detour wants it; empty if nobody can stand there.
Data buildTile(const Config& c, int tx, int tz, const std::vector<const Solid*>& solids, bool floor) {
    rcContext context(false);
    rcConfig  cfg{};
    cfg.cs                     = c.cell;
    cfg.ch                     = c.cellHeight;
    cfg.walkableSlopeAngle     = c.settings.slope;
    cfg.walkableHeight         = static_cast<int>(std::ceil(c.settings.height / cfg.ch));
    cfg.walkableClimb          = static_cast<int>(std::floor(c.settings.climb / cfg.ch + 1e-3f));
    cfg.walkableRadius         = static_cast<int>(std::ceil(c.settings.radius / cfg.cs - 1e-3f));
    cfg.maxEdgeLen             = static_cast<int>(12.0f / cfg.cs);
    cfg.maxSimplificationError = 1.3f;
    cfg.minRegionArea          = 64;
    cfg.mergeRegionArea        = 400;
    cfg.maxVertsPerPoly        = 6;
    cfg.tileSize               = kTileCells;
    cfg.borderSize             = cfg.walkableRadius + 3;
    cfg.width = cfg.height     = cfg.tileSize + cfg.borderSize * 2;
    cfg.detailSampleDist       = cfg.cs * 6.0f;
    cfg.detailSampleMaxError   = cfg.ch;

    const float     border = static_cast<float>(cfg.borderSize) * cfg.cs;
    const glm::vec3 corner(kOrigin + static_cast<float>(tx) * c.tile(), 0.0f, kOrigin + static_cast<float>(tz) * c.tile());
    Bounds          area;
    area.min = {corner.x - border, -1e30f, corner.z - border};
    area.max = {corner.x + c.tile() + border, 1e30f, corner.z + c.tile() + border};

    // Triangles that are in the tile.
    std::vector<float>         points;
    std::vector<int>           indices;
    Bounds                     used;
    auto triangle = [&](const glm::vec3& p, const glm::vec3& q, const glm::vec3& r) {
        Bounds b;
        b.add(p), b.add(q), b.add(r);
        if (!b.overlaps(area)) return;
        used.add(b.min), used.add(b.max);
        for (const glm::vec3& v : {p, q, r}) {
            indices.push_back(static_cast<int>(points.size() / 3));
            points.insert(points.end(), {v.x, v.y, v.z});
        }
    };
    if (floor) {
        const glm::vec3 a(area.min.x, 0, area.min.z), b(area.max.x, 0, area.min.z), d(area.min.x, 0, area.max.z), e(area.max.x, 0, area.max.z);
        triangle(a, d, b);
        triangle(b, d, e);
    }
    std::vector<glm::vec3> moved;
    for (const Solid* s : solids) {
        if (!s->bounds.overlaps(area)) continue;
        if (s->ground) {
            // Only what is above or below the tile. If it is tilted, that can be anything.
            const TerrainData& g    = *s->ground;
            glm::vec2          low(0.0f), high(static_cast<float>(g.side() - 1));
            if (std::abs((s->world.rotation * glm::vec3(0, 1, 0)).y) > 0.99999f) {
                Bounds under;
                for (int i = 0; i < 4; ++i) {
                    const glm::vec3 p = glm::conjugate(s->world.rotation) * (glm::vec3(i & 1 ? area.min.x : area.max.x, s->world.position.y, i & 2 ? area.min.z : area.max.z) - s->world.position) / s->world.scale;
                    under.add(p);
                }
                low  = glm::max(low, glm::floor(g.toSamples({under.min.x, under.min.z})));
                high = glm::min(high, glm::ceil(g.toSamples({under.max.x, under.max.z})));
            }
            const auto at = [&](int x, int z) {
                const glm::vec2 p = g.toPlace(glm::vec2(x, z));
                return inWorld(s->world, {p.x, g.height(x, z), p.y});
            };
            for (int z = static_cast<int>(low.y); z < static_cast<int>(high.y); ++z) for (int x = static_cast<int>(low.x); x < static_cast<int>(high.x); ++x) {
                const glm::vec3 a = at(x, z), b = at(x + 1, z + 1);
                triangle(a, at(x, z + 1), b);
                triangle(a, b, at(x + 1, z));
            }
            if (s->trunks) for (const plants::Trunk& t : *s->trunks) {  // as boxes
                const glm::vec3 middle = inWorld(s->world, t.at);
                const float     r      = t.radius * std::max(std::abs(s->world.scale.x), std::abs(s->world.scale.z));
                if (middle.x + r < area.min.x || middle.x - r > area.max.x || middle.z + r < area.min.z || middle.z - r > area.max.z) continue;
                glm::vec3 box[8];
                for (int i = 0; i < 8; ++i) box[i] = inWorld(s->world, t.at + glm::vec3(i & 1 ? t.radius : -t.radius, i & 2 ? t.height : -0.2f, i & 4 ? t.radius : -t.radius) * glm::vec3(0.9f, 1.0f, 0.9f));
                static constexpr int kSides[12][3] = {{0, 2, 1}, {1, 2, 3}, {4, 5, 6}, {5, 7, 6}, {0, 1, 4}, {1, 5, 4}, {2, 6, 3}, {3, 6, 7}, {0, 4, 2}, {2, 4, 6}, {1, 3, 5}, {3, 7, 5}};
                for (const auto& f : kSides) triangle(box[f[0]], box[f[1]], box[f[2]]);
            }
            continue;
        }
        const bool mirrored = s->world.scale.x * s->world.scale.y * s->world.scale.z < 0.0f;
        if (s->own) {
            const auto at = [&](size_t i) { return s->world.position + s->world.rotation * (*s->own)[i]; };
            for (size_t i = 0; i + 2 < s->own->size(); i += 3) triangle(at(i), at(i + 1), at(i + 2));
        } else if (const MeshData* mesh = meshOf(*s)) {
            moved.resize(mesh->vertices.size());
            for (size_t i = 0; i < moved.size(); ++i) moved[i] = inWorld(s->world, mesh->vertices[i].position);
            for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
                const glm::vec3 &p = moved[mesh->indices[i]], &q = moved[mesh->indices[i + 1]], &r = moved[mesh->indices[i + 2]];
                if (mirrored) triangle(p, r, q);
                else triangle(p, q, r);
            }
        } else {
            glm::vec3 v[8];
            for (int i = 0; i < 8; ++i) v[i] = s->world.position + s->world.rotation * (glm::abs(s->world.scale) * glm::vec3(i & 1 ? 0.5f : -0.5f, i & 2 ? 0.5f : -0.5f, i & 4 ? 0.5f : -0.5f));
            static constexpr int kFaces[6][4] = {{2, 6, 7, 3}, {0, 1, 5, 4}, {0, 4, 6, 2}, {1, 3, 7, 5}, {0, 2, 3, 1}, {4, 5, 7, 6}};
            for (const auto& f : kFaces) triangle(v[f[0]], v[f[1]], v[f[2]]), triangle(v[f[0]], v[f[2]], v[f[3]]);
        }
    }
    if (indices.empty()) return {};
    cfg.bmin[0] = area.min.x, cfg.bmin[1] = used.min.y - 1.0f, cfg.bmin[2] = area.min.z;
    cfg.bmax[0] = area.max.x, cfg.bmax[1] = used.max.y + 1.0f, cfg.bmax[2] = area.max.z;

    const Freed<rcHeightfield, rcFreeHeightField>               field{rcAllocHeightfield()};
    const Freed<rcCompactHeightfield, rcFreeCompactHeightfield> compact{rcAllocCompactHeightfield()};
    const Freed<rcContourSet, rcFreeContourSet>                 contours{rcAllocContourSet()};
    const Freed<rcPolyMesh, rcFreePolyMesh>                     mesh{rcAllocPolyMesh()};
    const Freed<rcPolyMeshDetail, rcFreePolyMeshDetail>         detail{rcAllocPolyMeshDetail()};
    const int                  count = static_cast<int>(indices.size() / 3), vertices = static_cast<int>(points.size() / 3);
    std::vector<unsigned char> areas(static_cast<size_t>(count), 0);
    rcMarkWalkableTriangles(&context, cfg.walkableSlopeAngle, points.data(), vertices, indices.data(), count, areas.data());
    if (!rcCreateHeightfield(&context, *field.p, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cfg.cs, cfg.ch) ||
        !rcRasterizeTriangles(&context, points.data(), vertices, indices.data(), areas.data(), count, *field.p, cfg.walkableClimb)) return {};
    rcFilterLowHangingWalkableObstacles(&context, cfg.walkableClimb, *field.p);
    rcFilterLedgeSpans(&context, cfg.walkableHeight, cfg.walkableClimb, *field.p);
    rcFilterWalkableLowHeightSpans(&context, cfg.walkableHeight, *field.p);
    if (!rcBuildCompactHeightfield(&context, cfg.walkableHeight, cfg.walkableClimb, *field.p, *compact.p) || !rcErodeWalkableArea(&context, cfg.walkableRadius, *compact.p) ||
        !rcBuildLayerRegions(&context, *compact.p, cfg.borderSize, cfg.minRegionArea) ||
        !rcBuildContours(&context, *compact.p, cfg.maxSimplificationError, cfg.maxEdgeLen, *contours.p) || contours.p->nconts == 0 ||
        !rcBuildPolyMesh(&context, *contours.p, cfg.maxVertsPerPoly, *mesh.p) || mesh.p->npolys == 0 ||
        !rcBuildPolyMeshDetail(&context, *mesh.p, *compact.p, cfg.detailSampleDist, cfg.detailSampleMaxError, *detail.p)) return {};
    for (int i = 0; i < mesh.p->npolys; ++i) mesh.p->flags[i] = mesh.p->areas[i] == RC_WALKABLE_AREA ? 1 : 0;

    dtNavMeshCreateParams p{};
    p.verts            = mesh.p->verts;
    p.vertCount        = mesh.p->nverts;
    p.polys            = mesh.p->polys;
    p.polyAreas        = mesh.p->areas;
    p.polyFlags        = mesh.p->flags;
    p.polyCount        = mesh.p->npolys;
    p.nvp              = mesh.p->nvp;
    p.detailMeshes     = detail.p->meshes;
    p.detailVerts      = detail.p->verts;
    p.detailVertsCount = detail.p->nverts;
    p.detailTris       = detail.p->tris;
    p.detailTriCount   = detail.p->ntris;
    p.walkableHeight   = c.settings.height;
    p.walkableRadius   = c.settings.radius;
    p.walkableClimb    = c.settings.climb;
    p.tileX            = tx;
    p.tileY            = tz;
    std::memcpy(p.bmin, mesh.p->bmin, sizeof(p.bmin));
    std::memcpy(p.bmax, mesh.p->bmax, sizeof(p.bmax));
    p.cs          = cfg.cs;
    p.ch          = cfg.ch;
    p.buildBvTree = true;
    Data data;
    if (!dtCreateNavMeshData(&p, &data.bytes, &data.size)) return {};
    return data;
}

}  // namespace

struct NavMesh::Impl {
    Config                               config;
    bool                                 floor = false, made = false, cut = false;
    std::unordered_map<EntityId, Solid>  solids;
    glm::ivec2                           first{0}, last{-1};  // tiles that are covered
    dtNavMesh*                           mesh  = nullptr;
    dtNavMeshQuery*                      query = nullptr;
    dtQueryFilter                        filter;
    std::vector<glm::ivec2>              pending;  // tiles to be made again

    ~Impl() {
        dtFreeNavMeshQuery(query);
        dtFreeNavMesh(mesh);
    }
    glm::ivec2 tileOf(const glm::vec3& p) const {
        return {static_cast<int>(std::floor((p.x - kOrigin) / config.tile())), static_cast<int>(std::floor((p.z - kOrigin) / config.tile()))};
    }
    dtPolyRef polyAt(const glm::vec3& p, float distance, glm::vec3& on) const {
        // Close by first, so that it is not the floor above.
        for (const float reach : {std::min(0.6f, distance), distance}) {
            const float extents[3] = {reach, std::max(reach, 2.0f), reach};
            dtPolyRef   ref        = 0;
            if (query && dtStatusSucceed(query->findNearestPoly(&p.x, extents, &filter, &ref, &on.x)) && ref) return ref;
        }
        return 0;
    }
};

NavMesh::NavMesh() : impl_(std::make_unique<Impl>()) {}
NavMesh::~NavMesh() = default;

bool NavMesh::pending() const { return !impl_->pending.empty(); }

bool NavMesh::update(const Scene& scene, size_t most, std::span<const glm::vec3> near) {
    Impl& w = *impl_;
    std::unordered_map<EntityId, Solid> now;
    Bounds                              all, floorArea;
    for (const auto [e, body] : scene.registry().view<const RigidBody>().each()) {
        if (body.type != RigidBody::Type::Static || moverOf(scene, e) != entt::null) continue;
        Solid s;
        s.world = scene.world(e);
        if (const MeshRenderer* mesh = scene.find<MeshRenderer>(e)) s.mesh = true, s.model = mesh->modelId, s.shape = mesh->shape;
        const Terrain* land = scene.find<Terrain>(e);
        if (body.shape != RigidBody::Shape::Mesh) {
            const MeshRenderer* mesh = scene.find<MeshRenderer>(e);
            s.key                    = shapes::keyOf(mesh, &body, s.world.scale, shapes::Use::Surface);
            if (const auto old = w.solids.find(scene.id(e)); old != w.solids.end() && old->second.key == s.key) s.own = old->second.own;
            else {
                shapes::startJolt();
                s.own = std::make_shared<const std::vector<glm::vec3>>(shapes::trianglesOf(*shapes::make(mesh, &body, s.world.scale, shapes::Use::Surface)));
            }
            for (const glm::vec3& p : *s.own) s.bounds.add(s.world.position + s.world.rotation * p);
            all.add(s.bounds.min), all.add(s.bounds.max);
            now.emplace(scene.id(e), s);
            continue;
        }
        if (land) {
            s.ground          = land->ground;
            s.trunkKey        = plants::trunkKey(*land);
            if (s.trunkKey) {
                const auto same = w.solids.find(scene.id(e));
                if (same != w.solids.end() && same->second.trunkKey == s.trunkKey && same->second.ground && same->second.ground->form == s.ground->form) s.trunks = same->second.trunks;
                else s.trunks = std::make_shared<const std::vector<plants::Trunk>>(plants::trunks(*land));
            }
            const float size  = s.ground->size() * 0.5f;
            for (int i = 0; i < 8; ++i) s.bounds.add(inWorld(s.world, {i & 1 ? size : -size, i & 2 ? s.ground->low() : s.ground->high(), i & 4 ? size : -size}));
            all.add(s.bounds.min), all.add(s.bounds.max);
            now.emplace(scene.id(e), s);
            continue;
        }
        const glm::vec3 half = s.mesh && s.model >= 0 ? MeshLibrary::get(s.model).halfExtents : glm::vec3(0.5f);
        for (int i = 0; i < 8; ++i) s.bounds.add(inWorld(s.world, half * glm::vec3(i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1)));
        all.add(s.bounds.min), all.add(s.bounds.max);
        now.emplace(scene.id(e), s);
    }
    const bool floor = scene.floor();
    if (floor) {
        for (const entt::entity e : scene.entities()) {
            if (scene.parent(e) != entt::null) continue;
            const glm::vec3 p = scene.world(e).position;
            if (std::abs(p.x) < 5000.0f && std::abs(p.z) < 5000.0f) all.add(p - glm::vec3(kMargin)), all.add(p + glm::vec3(kMargin));
        }
        if (all.min.x > all.max.x) all.add(glm::vec3(-kMargin)), all.add(glm::vec3(kMargin));
    }

    std::vector<Bounds>              changed;
    const bool                       restart = !w.made || !(w.config.settings == scene.environment.navigation) || w.floor != floor;
    if (restart) {
        dtFreeNavMeshQuery(std::exchange(w.query, nullptr));
        dtFreeNavMesh(std::exchange(w.mesh, nullptr));
        w.config.settings   = scene.environment.navigation;
        w.config.cell       = std::clamp(w.config.settings.radius / 2.5f, 0.05f, 0.5f);
        w.config.cellHeight = std::clamp(w.config.settings.climb / 4.0f, 0.02f, w.config.cell * 0.5f);
        // The highest step is a whole number of cells: otherwise it would be rounded down, and steps just below it could not be climbed.
        if (const float parts = std::ceil(w.config.settings.climb / w.config.cellHeight - 1e-3f); parts >= 1.0f) w.config.cellHeight = w.config.settings.climb / parts;
        w.floor             = floor;
        w.first = glm::ivec2(0), w.last = glm::ivec2(-1);
        dtNavMeshParams params{};
        params.orig[0] = params.orig[2] = kOrigin;
        params.tileWidth = params.tileHeight = w.config.tile();
        params.maxTiles = kMaxSide * kMaxSide;
        params.maxPolys = 1 << 14;
        w.mesh          = dtAllocNavMesh();
        w.query         = dtAllocNavMeshQuery();
        if (dtStatusFailed(w.mesh->init(&params)) || dtStatusFailed(w.query->init(w.mesh, 8192))) return false;
        w.made = true;
    }
    for (const auto& [id, s] : now) {
        const auto old = w.solids.find(id);
        if (old != w.solids.end() && old->second == s) continue;
        if (old != w.solids.end() && s.ground && old->second.ground && old->second.trunkKey == s.trunkKey && old->second.ground->tiles == s.ground->tiles && old->second.ground->spacing == s.ground->spacing &&
            old->second.world.position == s.world.position && old->second.world.rotation == s.world.rotation && old->second.world.scale == s.world.scale) {
            // Only those parts of the ground that have another shape now.
            const TerrainData &before = *old->second.ground, &after = *s.ground;
            for (size_t i = 0; i < after.heights.size(); ++i) {
                if (before.heights[i] == after.heights[i]) continue;
                const glm::vec2 from = after.toPlace(glm::vec2(static_cast<int>(i) % after.tiles, static_cast<int>(i) / after.tiles) * float(TerrainData::kTile) - 1.0f), to = from + (TerrainData::kTile + 1.0f) * after.spacing;
                const float     low = std::min(before.heights[i]->low, after.heights[i]->low), high = std::max(before.heights[i]->high, after.heights[i]->high);
                Bounds          b;
                for (int k = 0; k < 8; ++k) b.add(inWorld(s.world, {k & 1 ? from.x : to.x, k & 2 ? low : high, k & 4 ? from.y : to.y}));
                changed.push_back(b);
            }
            continue;
        }
        changed.push_back(s.bounds);
        if (old != w.solids.end()) changed.push_back(old->second.bounds);
    }
    for (const auto& [id, s] : w.solids) if (!now.count(id)) changed.push_back(s.bounds);

    // Not more than so many tiles, around the middle.
    glm::ivec2 first(0), last(-1);
    if (all.min.x <= all.max.x) {
        first = w.tileOf(all.min), last = w.tileOf(all.max);
        // Covered floor stays, or it would be made and thrown away while somebody walks at the edge.
        if (!restart && w.last.x >= w.first.x && floor) first = glm::min(first, w.first), last = glm::max(last, w.last);
        w.cut = false;
        for (int k = 0; k < 2; ++k) {
            if (last[k] - first[k] < kMaxSide) continue;
            const int middle = (first[k] + last[k]) / 2;
            first[k] = middle - kMaxSide / 2, last[k] = first[k] + kMaxSide - 1;
            w.cut    = true;
        }
    }
    const float                    border = (std::ceil(w.config.settings.radius / w.config.cell) + 3.0f) * w.config.cell;
    std::vector<glm::ivec2>        tiles = restart ? std::vector<glm::ivec2>() : std::move(w.pending);
    std::unordered_set<int64_t>    wanted;
    for (const glm::ivec2& t : tiles) wanted.insert(int64_t(t.x) << 32 | uint32_t(t.y));
    auto want = [&](int x, int z) { if (wanted.insert(int64_t(x) << 32 | uint32_t(z)).second) tiles.push_back({x, z}); };
    for (int z = first.y; z <= last.y; ++z) for (int x = first.x; x <= last.x; ++x) {
        const bool before = x >= w.first.x && x <= w.last.x && z >= w.first.y && z <= w.last.y;
        if (restart || !before) want(x, z);
    }
    for (int z = w.first.y; z <= w.last.y; ++z) for (int x = w.first.x; x <= w.last.x; ++x) {  // no longer covered
        if (x < first.x || x > last.x || z < first.y || z > last.y) want(x, z);
    }
    for (const Bounds& b : changed) {
        const glm::ivec2 low = glm::max(w.tileOf(b.min - glm::vec3(border)), first), high = glm::min(w.tileOf(b.max + glm::vec3(border)), last);
        for (int z = low.y; z <= high.y; ++z) for (int x = low.x; x <= high.x; ++x) want(x, z);
    }
    w.solids = std::move(now);
    w.first = first, w.last = last;
    w.pending = std::move(tiles);
    return build(restart ? SIZE_MAX : most, near);
}

bool NavMesh::build(size_t most, std::span<const glm::vec3> near) {
    Impl& w = *impl_;
    if (w.pending.empty()) return false;
    std::vector<glm::ivec2> tiles = std::move(w.pending);
    w.pending.clear();
    if (tiles.size() > most) {
        const auto away = [&](const glm::ivec2& t) {
            float least = 1e30f;
            for (const glm::vec3& p : near) least = std::min(least, glm::distance(glm::vec2(w.tileOf(p)), glm::vec2(t)));
            return least;
        };
        std::vector<std::pair<float, glm::ivec2>> order;
        order.reserve(tiles.size());
        for (const glm::ivec2& t : tiles) order.emplace_back(away(t), t);
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (size_t i = 0; i < order.size(); ++i) tiles[i] = order[i].second;
        w.pending.assign(tiles.begin() + static_cast<ptrdiff_t>(most), tiles.end());
        tiles.resize(most);
    }
    const glm::ivec2            first = w.first, last = w.last;
    const bool                  floor  = w.floor;
    const float                 border = (std::ceil(w.config.settings.radius / w.config.cell) + 3.0f) * w.config.cell;
    std::unordered_set<int64_t> wanted;
    for (const glm::ivec2& t : tiles) wanted.insert(int64_t(t.x) << 32 | uint32_t(t.y));

    // What is in each one: only those need to be looked at.
    std::unordered_map<int64_t, std::vector<const Solid*>> inside;
    for (const auto& [id, s] : w.solids) {
        const glm::ivec2 low = glm::max(w.tileOf(s.bounds.min - glm::vec3(border)), first), high = glm::min(w.tileOf(s.bounds.max + glm::vec3(border)), last);
        for (int z = low.y; z <= high.y; ++z) for (int x = low.x; x <= high.x; ++x) {
            const int64_t key = int64_t(x) << 32 | uint32_t(z);
            if (wanted.count(key)) inside[key].push_back(&s);
        }
    }
    std::vector<Data> made(tiles.size());
    jobs::parallelFor(tiles.size(), 1, [&](size_t begin, size_t end) {
        static const std::vector<const Solid*> kNone;
        for (size_t i = begin; i < end; ++i) {
            const glm::ivec2 t = tiles[i];
            if (t.x < first.x || t.x > last.x || t.y < first.y || t.y > last.y) continue;
            const auto it = inside.find(int64_t(t.x) << 32 | uint32_t(t.y));
            if (it != inside.end() || floor) made[i] = buildTile(w.config, t.x, t.y, it == inside.end() ? kNone : it->second, floor);
        }
    });
    for (size_t i = 0; i < tiles.size(); ++i) {
        if (const dtTileRef old = w.mesh->getTileRefAt(tiles[i].x, tiles[i].y, 0)) w.mesh->removeTile(old, nullptr, nullptr);
        if (made[i].bytes && dtStatusFailed(w.mesh->addTile(made[i].bytes, made[i].size, DT_TILE_FREE_DATA, 0, nullptr))) dtFree(made[i].bytes);
    }
    return true;
}

NavMesh::Path NavMesh::path(const glm::vec3& from, const glm::vec3& to) const {
    const Impl& w = *impl_;
    Path        result;
    glm::vec3   a, b;
    const dtPolyRef start = w.polyAt(from, 2.0f, a), end = w.polyAt(to, 4.0f, b);
    if (!start) return result;
    result.points.push_back(a);
    if (!end) return result;
    dtPolyRef polys[kMaxPolys];
    int       count = 0;
    w.query->findPath(start, end, &a.x, &b.x, &w.filter, polys, &count, kMaxPolys);
    if (count == 0) return result;
    result.complete = polys[count - 1] == end;
    if (!result.complete) {
        const glm::vec3 wish = b;
        w.query->closestPointOnPoly(polys[count - 1], &wish.x, &b.x, nullptr);
    }
    glm::vec3     points[512];
    unsigned char flags[512];
    dtPolyRef     on[512];
    int           corners = 0;
    w.query->findStraightPath(&a.x, &b.x, polys, count, &points[0].x, flags, on, &corners, 512);
    result.points.clear();
    for (int i = 0; i < corners; ++i) {
        // Where tiles meet, there can be corners on a straight line.
        while (result.points.size() >= 2) {
            const glm::vec2 p(result.points[result.points.size() - 2].x, result.points[result.points.size() - 2].z), q(result.points.back().x, result.points.back().z), r(points[i].x, points[i].z);
            const float     length = glm::distance(p, r);
            if (std::abs((q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x)) > 0.01f * length || glm::dot(q - p, r - q) < 0.0f) break;
            if (std::abs(result.points.back().y - glm::mix(result.points[result.points.size() - 2].y, points[i].y, glm::distance(p, q) / std::max(length, 1e-4f))) > 0.1f) break;
            result.points.pop_back();
        }
        result.points.push_back(points[i]);
    }
    // A goal beside the ground, such as in a wall, is not reached.
    if (result.complete && (glm::distance(glm::vec2(b.x, b.z), glm::vec2(to.x, to.z)) > w.config.settings.radius * 1.5f + 0.1f)) result.complete = false;
    return result;
}

std::optional<glm::vec3> NavMesh::nearest(const glm::vec3& point, float distance) const {
    glm::vec3 on;
    if (!impl_->polyAt(point, distance, on)) return std::nullopt;
    return on;
}

namespace {
thread_local const std::function<float()>* randomNumbers = nullptr;
float nextRandom() { return std::clamp((*randomNumbers)(), 0.0f, 0.9999f); }
}  // namespace

std::optional<glm::vec3> NavMesh::randomPlace(const glm::vec3& around, float radius, const std::function<float()>& random) const {
    const Impl&     w = *impl_;
    glm::vec3       on, found;
    const dtPolyRef start = w.polyAt(around, 4.0f, on);
    dtPolyRef       poly  = 0;
    if (!start) return std::nullopt;
    randomNumbers = &random;
    // Detour chooses a polygon that is within the radius, so the place itself can be further away.
    for (int i = 0; i < 8; ++i) {
        if (dtStatusFailed(w.query->findRandomPointAroundCircle(start, &on.x, radius, &w.filter, nextRandom, &poly, &found.x))) return std::nullopt;
        if (glm::distance(glm::vec2(on.x, on.z), glm::vec2(found.x, found.z)) <= radius) return found;
    }
    const glm::vec3 wish = on + (found - on) * (radius / glm::distance(on, found));
    dtPolyRef       visited[64];
    int             count = 0;
    if (dtStatusFailed(w.query->moveAlongSurface(start, &on.x, &wish.x, &w.filter, &found.x, visited, &count, 64))) return on;
    if (count > 0) w.query->getPolyHeight(visited[count - 1], &found.x, &found.y);
    return found;
}

bool NavMesh::clear(const glm::vec3& from, const glm::vec3& to) const {
    const Impl&     w = *impl_;
    glm::vec3       on;
    const dtPolyRef start = w.polyAt(from, 1.0f, on);
    float           t = 0.0f;
    glm::vec3       normal;
    dtPolyRef       polys[64];
    int             count = 0;
    return start && dtStatusSucceed(w.query->raycast(start, &on.x, &to.x, &w.filter, &t, &normal.x, polys, &count, 64)) && t > 1.0f;
}

std::vector<glm::vec3> NavMesh::triangles(const glm::vec3& around, float distance) const {
    std::vector<glm::vec3> list;
    const dtNavMesh*       mesh = impl_->mesh;
    if (!mesh) return list;
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* t = mesh->getTile(i);
        if (!t->header) continue;
        const glm::vec3 low = glm::make_vec3(t->header->bmin), high = glm::make_vec3(t->header->bmax);
        if (glm::distance(glm::clamp(around, low, high), around) > distance) continue;
        for (int p = 0; p < t->header->polyCount; ++p) {
            const dtPolyDetail& d = t->detailMeshes[p];
            const dtPoly&       poly = t->polys[p];
            for (unsigned k = 0; k < d.triCount; ++k) {
                const unsigned char* tri = &t->detailTris[(d.triBase + k) * 4];
                for (int v = 0; v < 3; ++v) {
                    const float* at = tri[v] < poly.vertCount ? &t->verts[poly.verts[tri[v]] * 3] : &t->detailVerts[(d.vertBase + tri[v] - poly.vertCount) * 3];
                    list.push_back({at[0], at[1] + kReach, at[2]});
                }
            }
        }
    }
    return list;
}

NavMesh::Info NavMesh::info() const {
    Info             info;
    const dtNavMesh* mesh = impl_->mesh;
    info.cut              = impl_->cut;
    if (!mesh) return info;
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* t = mesh->getTile(i);
        if (!t->header) continue;
        ++info.tiles;
        info.triangles += t->header->detailTriCount;
    }
    return info;
}
