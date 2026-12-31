#include "navigation/Navigators.h"

#include "core/Jobs.h"
#include "core/Profile.h"
#include "scene/Scene.h"
#include "scene/SceneJson.h"

#include <DetourObstacleAvoidance.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace {

constexpr float kRebuild  = 0.25f;  // seconds between two changes of the ground, at least
constexpr float kFreshPath = 1.0f;  // seconds after which one looks whether the path is still right
constexpr float kNoPath    = 1e6f;  // instead of its age: another one is needed
constexpr float kSight    = 4.0f;   // metres in which others are avoided
constexpr int   kOthers   = 8;

int64_t cellOf(const glm::vec3& p, int dx = 0, int dz = 0) {
    return int64_t(static_cast<int>(std::floor(p.x / kSight)) + dx) << 32 | static_cast<uint32_t>(static_cast<int>(std::floor(p.z / kSight)) + dz);
}

float flat(const glm::vec3& a, const glm::vec3& b) { return glm::distance(glm::vec2(a.x, a.z), glm::vec2(b.x, b.z)); }

}  // namespace

Navigators::Navigators()  = default;
Navigators::~Navigators() = default;

const NavMesh& Navigators::ground(const Scene& scene) {
    if (std::exchange(changed_, false)) {
        mesh_.update(scene);
        sinceUpdate_ = 0.0f;
    } else mesh_.build(SIZE_MAX);
    return mesh_;
}

void Navigators::renew(const Scene& scene, std::span<const glm::vec3> near) {
    // One for each core, which is about as long as one of them takes.
    const auto most = static_cast<size_t>(jobs::threads());
    if (changed_) {
        changed_     = false;
        sinceUpdate_ = 0.0f;
        renewed_ |= mesh_.update(scene, most, near);
    } else renewed_ |= mesh_.build(most, near);
}

bool Navigators::find(State& s, const glm::vec3& feet) {
    NavMesh::Path path = mesh_.path(feet, s.goal);
    s.age              = 0.0f;
    s.complete         = path.complete;
    s.path             = std::move(path.points);
    s.next             = 1;
    return s.complete;
}

bool Navigators::goTo(const Scene& scene, const PhysicsWorld& physics, entt::entity e, const glm::vec3& goal) {
    const glm::vec3 places[] = {physics.feet(scene, e), goal};
    if (changed_) renew(scene, places);  // if a lot is new, the way is looked for again when all of it is there
    State& s = states_[scene.id(e)];
    s.goal   = goal;
    s.moving = true;
    s.stuck  = 0.0f;
    s.tries  = 0;
    return find(s, physics.feet(scene, e));
}

void Navigators::stop(EntityId id) {
    if (const auto it = states_.find(id); it != states_.end()) it->second.moving = false, it->second.path.clear();
}

SceneJson::json Navigators::save() const {
    SceneJson::json list = SceneJson::json::array();
    for (const auto& [id, s] : states_) {
        if (!s.moving && !s.waits) continue;
        list.push_back({{"id", id}, {"goal", SceneJson::toJson(s.goal)}, {"moving", s.moving}, {"waits", s.waits}, {"reached", s.reached}});
    }
    return list;
}

void Navigators::restore(const Scene& scene, const PhysicsWorld& physics, const SceneJson::json& saved) {
    if (saved.empty()) return;
    ground(scene);
    for (const auto& j : saved) {
        const auto         id = j.at("id").get<EntityId>();
        const entt::entity e  = scene.findById(id);
        if (e == entt::null || !scene.has<Navigator>(e)) continue;
        State s;
        SceneJson::read(j, "goal", s.goal);
        s.moving  = j.at("moving").get<bool>();
        s.waits   = j.at("waits").get<bool>();
        s.reached = j.at("reached").get<bool>();
        if (s.moving) find(s, physics.feet(scene, e));
        states_[id] = std::move(s);
    }
}

std::optional<glm::vec3> Navigators::goal(EntityId id) const {
    const auto it = states_.find(id);
    return it != states_.end() && it->second.moving ? std::optional(it->second.goal) : std::nullopt;
}

std::vector<glm::vec3> Navigators::way(EntityId id) const {
    const auto it = states_.find(id);
    if (it == states_.end() || !it->second.moving) return {};
    const State& s = it->second;
    return {s.path.begin() + static_cast<std::ptrdiff_t>(std::min(s.next, s.path.size())), s.path.end()};
}

glm::vec3 Navigators::avoid(const Scene& scene, const std::vector<Walker>& walkers, const Cells& cells, const Walker& w, const glm::vec3& wished, entt::entity except) const {
    const float                             radius = scene.environment.navigation.radius;
    const bool                              stands = wished == glm::vec3(0.0f);
    std::vector<std::pair<float, uint32_t>> others;
    for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) {
        const auto cell = cells.find(cellOf(w.feet, dx, dz));
        if (cell == cells.end()) continue;
        for (const uint32_t i : cell->second) {
            const Walker& o = walkers[i];
            // Whoever is followed is not in the way of the one who walks there, but may want to walk past the one who has arrived.
            if (o.entity == w.entity || (o.entity == except && !stands) || std::abs(o.feet.y - w.feet.y) > scene.environment.navigation.height) continue;
            const float d = flat(o.feet, w.feet);
            if (d > (stands ? radius * 2.0f + 0.4f : kSight)) continue;
            if (stands) {  // only for those who come closer, or want to
                const auto      state = states_.find(scene.id(o.entity));
                const glm::vec3 to    = state != states_.end() && state->second.moving ? state->second.intent : o.velocity;
                const glm::vec2 heading(to.x, to.z);
                if (glm::length(heading) < 0.3f || glm::dot(heading, glm::vec2(w.feet.x - o.feet.x, w.feet.z - o.feet.z)) < 0.7f * d * glm::length(heading)) continue;
            }
            others.push_back({d, i});
        }
    }
    if (others.empty()) return wished;
    const size_t count = std::min<size_t>(others.size(), kOthers);
    std::partial_sort(others.begin(), others.begin() + static_cast<std::ptrdiff_t>(count), others.end());
    if (stands) {  // aside, to where there is room
        const Walker&   o     = walkers[others[0].second];
        const auto      state = states_.find(scene.id(o.entity));
        const glm::vec3 comes = state != states_.end() && state->second.moving ? state->second.intent : o.velocity;
        const glm::vec3 ahead = glm::normalize(glm::vec3(comes.x, 0.0f, comes.z)), side(ahead.z, 0.0f, -ahead.x), away(w.feet.x - o.feet.x, 0.0f, w.feet.z - o.feet.z);
        const glm::vec3 first = glm::dot(side, away) >= 0.0f ? side : -side;
        for (const glm::vec3& way : {first, glm::normalize(first + ahead), -first, ahead}) if (mesh_.clear(w.feet, w.feet + way * (radius * 2.0f))) return way * std::min(w.navigator->speed, 2.5f);
        return ahead * std::min(w.navigator->speed, 2.5f);
    }
    thread_local const auto query = [] {
        std::unique_ptr<dtObstacleAvoidanceQuery, void (*)(dtObstacleAvoidanceQuery*)> q(dtAllocObstacleAvoidanceQuery(), dtFreeObstacleAvoidanceQuery);
        q->init(kOthers, 0);
        return q;
    }();
    query->reset();
    for (size_t i = 0; i < count; ++i) {
        const Walker&   o     = walkers[others[i].second];
        const auto      state = states_.find(scene.id(o.entity));
        const glm::vec3 v(o.velocity.x, 0.0f, o.velocity.z), wish = state != states_.end() ? state->second.wished : v;
        query->addCircle(&o.feet.x, radius, &v.x, &wish.x);
    }
    // The values that Detour's own crowds use.
    const dtObstacleAvoidanceParams params{0.4f, 2.0f, 0.75f, 0.75f, 2.5f, 2.5f, 33, 7, 2, 3};
    const glm::vec3                 v(w.velocity.x, 0.0f, w.velocity.z);
    glm::vec3                       better(0.0f);
    query->sampleVelocityAdaptive(&w.feet.x, radius, w.navigator->speed, &v.x, &wished.x, &better.x, &params);
    if (glm::length(better) <= 0.05f) return glm::vec3(0.0f);
    return mesh_.clear(w.feet, w.feet + better * 0.3f) ? better : wished;  // not against a wall
}

void Navigators::update(const Scene& scene, const PhysicsWorld& physics, float dt, CharacterMoves& moves, std::vector<Arrival>& arrived) {
    PROFILE("Navigation");
    const auto view = scene.registry().view<const Navigator>();
    if (view.empty()) {
        states_.clear();
        return;
    }
    sinceUpdate_ += dt;
    if ((changed_ && sinceUpdate_ >= kRebuild) || mesh_.pending()) {
        std::vector<glm::vec3> places;
        for (const auto [e, n] : view.each()) places.push_back(physics.feet(scene, e));
        const bool later = changed_ && sinceUpdate_ < kRebuild;
        if (later) renewed_ |= mesh_.build(static_cast<size_t>(jobs::threads()), places);
        else renew(scene, places);
    }
    if (!mesh_.pending() && std::exchange(renewed_, false)) for (auto& [id, s] : states_) s.age = kNoPath;
    std::erase_if(states_, [&](const auto& s) {
        const entt::entity e = scene.findById(s.first);
        return e == entt::null || !scene.has<Navigator>(e);
    });

    // Everybody who walks, to keep apart.
    std::vector<Walker> walkers;
    for (const auto [e, n] : view.each()) walkers.push_back({e, &n, physics.feet(scene, e), physics.velocity(scene, e)});
    for (const entt::entity e : scene.registry().view<const PlayerController>()) if (!scene.has<Navigator>(e)) walkers.push_back({e, nullptr, physics.feet(scene, e), physics.velocity(scene, e)});
    std::sort(walkers.begin(), walkers.end(), [&](const Walker& a, const Walker& b) { return scene.id(a.entity) < scene.id(b.entity); });  // always the same
    Cells cells;
    for (uint32_t i = 0; i < walkers.size(); ++i) cells[cellOf(walkers[i].feet)].push_back(i);

    // First where everybody wants to go. Then how they get past each other, on all cores: nobody sees what the others decide in this step.
    struct Decision {
        const Walker*  walker;
        glm::vec3      wished;
        entt::entity   except;
        CharacterMove* move;
        State*         state;  // null for those who stand
    };
    std::vector<Decision> decisions;
    const float           radius   = scene.environment.navigation.radius;
    int                   searches = 0;
    for (const Walker& w : walkers) {
        if (!w.navigator || scene.has<RemoteEntity>(w.entity)) continue;
        const Navigator& n  = *w.navigator;
        const EntityId   id = scene.id(w.entity);
        CharacterMove&   move = moves[w.entity];
        move.speed        = n.speed;
        move.acceleration = n.acceleration;
        move.turnSpeed    = n.turnSpeed;
        move.move         = glm::vec3(0.0f);

        // Following somebody means to have a new goal whenever that one moves.
        const entt::entity target = n.target ? scene.findById(n.target) : entt::entity{entt::null};
        if (target != entt::null) {
            State&          s  = states_[id];
            const glm::vec3 at = physics.feet(scene, target);
            const float     distance = flat(w.feet, at);
            if (s.waits && !s.reached) {  // it cannot get there; perhaps later
                s.age += dt;
                if (flat(s.goal, at) > 0.5f) s.waits = false;
                else if (s.age > 2.0f && find(s, w.feet)) s.waits = false;
            }
            const bool begin = s.waits ? s.reached && distance > n.stopDistance * 1.3f + 0.2f : !s.moving;
            if (begin) s.moving = true, s.waits = false, s.path.clear(), s.age = 1e9f, s.tries = 0;
            if (s.waits && !s.reached) continue;
            if (s.moving && flat(s.goal, at) > std::clamp(distance * 0.1f, 0.2f, 2.0f) && s.age > 0.15f) s.age = kNoPath;
            s.goal = at;
        }
        const auto it = states_.find(id);
        if (it == states_.end() || !it->second.moving) {
            // Those who stand make way.
            if (n.avoid && n.speed > 1e-3f) decisions.push_back({&w, glm::vec3(0.0f), target, &move, nullptr});
            continue;
        }
        State& s = it->second;
        s.age += dt;
        // Nothing has changed, and it was not pushed to where the next corner is out of sight. Ways that lead only near the goal may go on at their end.
        if (s.age >= kFreshPath && s.age < kNoPath && s.next + (s.complete ? 0 : 1) < s.path.size() && mesh_.clear(w.feet, s.path[s.next])) {
            s.age = 0.0f;
            while (s.next + 1 < s.path.size() && mesh_.clear(w.feet, s.path[s.next + 1])) ++s.next;  // somebody may stand at a corner that is not needed any more
        }
        // Not all at once.
        if (s.age >= kFreshPath && searches < 32) {
            ++searches;
            if (changed_ && sinceUpdate_ > 1e6f) ground(scene);
            find(s, w.feet);
        }
        const auto finish = [&](bool reached) {
            s.moving  = false;
            s.waits   = true;
            s.reached = reached;
            s.age     = 0.0f;
            s.path.clear();
            arrived.push_back({id, reached});
        };
        if (s.path.size() < 2) {
            const bool there = flat(w.feet, s.goal) <= n.stopDistance + 0.1f;
            if (there) finish(true);
            else if (target == entt::null) finish(false);
            continue;
        }

        // The next corner that is not reached yet.
        while (s.next + 1 < s.path.size()) {
            const glm::vec2 corner(s.path[s.next].x, s.path[s.next].z), before(s.path[s.next - 1].x, s.path[s.next - 1].z), here(w.feet.x, w.feet.z);
            const bool      passed = glm::dot(here - corner, corner - before) > 0.0f && glm::distance(here, corner) < radius * 2.0f;
            if (glm::distance(here, corner) > radius * 0.5f && !passed) break;
            ++s.next;
        }
        const glm::vec3 corner = s.path[s.next];
        const bool      last   = s.next + 1 == s.path.size();
        const float     left   = flat(w.feet, corner);
        const float     stopAt = s.complete || target != entt::null ? n.stopDistance : 0.05f;
        if (last && left <= std::max(stopAt, 0.05f) && std::abs(w.feet.y - corner.y) < 1.5f) {
            finish(s.complete);
            continue;
        }
        glm::vec3 direction(corner.x - w.feet.x, 0.0f, corner.z - w.feet.z);
        direction /= std::max(glm::length(direction), 1e-4f);
        float speed = n.speed;
        if (last) speed = std::min(speed, std::sqrt(2.0f * std::max(n.acceleration, 0.1f) * 0.5f * std::max(left - stopAt, 0.0f)) + 0.2f);  // brakes in time
        if (target != entt::null) {  // not behind somebody who walks on
            const glm::vec3 v = physics.velocity(scene, target);
            speed             = std::min(n.speed, speed + glm::length(glm::vec2(v.x, v.z)));
        }
        s.intent = direction * speed;
        decisions.push_back({&w, s.intent, target, &move, &s});

        // Held up by something that is not on the map.
        s.stuck = glm::length(glm::vec2(w.velocity.x, w.velocity.z)) < 0.15f * n.speed ? s.stuck + dt : 0.0f;
        if (s.stuck > 1.0f) {
            s.stuck = 0.0f;
            s.age   = kNoPath;
            if (++s.tries >= 4 && target == entt::null) finish(false);
        }
    }
    jobs::parallelFor(decisions.size(), 8, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) if (Decision& d = decisions[i]; d.walker->navigator->avoid) d.wished = avoid(scene, walkers, cells, *d.walker, d.wished, d.except);
    });
    for (const Decision& d : decisions) {
        if (d.state) d.state->wished = d.wished;
        d.move->move = d.walker->navigator->speed > 1e-3f ? d.wished / d.walker->navigator->speed : glm::vec3(0.0f);
    }
}
