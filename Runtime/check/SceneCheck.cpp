#include "check/SceneCheck.h"

#include "terrain/Plants.h"

#include "animation/Animation.h"
#include "assets/Files.h"
#include "navigation/NavMesh.h"
#include "physics/PhysicsWorld.h"
#include "physics/Placement.h"
#include "render/MeshLibrary.h"
#include "scene/Materials.h"
#include "scene/Decals.h"
#include "scene/SceneJson.h"
#include "ui/GameUi.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

namespace check {
namespace {

constexpr size_t kMostOfAKind = 50;

std::string metres(float v) {
    char text[32];
    if (v < 1.0f) std::snprintf(text, sizeof(text), "%.0f cm", static_cast<double>(std::max(v * 100.0f, 1.0f)));
    else std::snprintf(text, sizeof(text), "%.1f m", static_cast<double>(v));
    return text;
}

class Check {
public:
    explicit Check(const Scene& s) : scene_(s) {}

    std::vector<Finding> found;

    void files() {
        const auto missing = [&](entt::entity e, const std::string& path, const char* what) {
            std::error_code ec;
            const bool      there = std::filesystem::exists(::files::toPath(path), ec);
            add(Level::Error, "missing file", e, (e == entt::null ? std::string("The environment") : name(e)) + (there ? " uses a " : " needs a ") + what + (there ? " that cannot be read: " : " that is not there: ") + ::files::fileName(path));
        };
        for (const entt::entity e : scene_.entities()) {
            if (const auto* m = scene_.find<MeshRenderer>(e); m && !m->modelPath.empty() && m->modelId < 0) missing(e, m->modelPath, "model");
            if (const auto* s = scene_.find<Surface>(e)) {
                for (const auto* t : s->maps()) if (!t->path.empty() && t->id < 0) missing(e, t->path, "texture");
                if (!s->file.empty() && !materials::find(s->file)) missing(e, s->file, "material");
            }
            if (const auto* s = scene_.find<AudioSource>(e)) {
                if (!s->path.empty() && s->soundId < 0) missing(e, s->path, "sound");
                if (s->path.empty()) add(Level::Warning, "nothing to play", e, name(e) + " has a sound without a file");
            }
            if (const auto* t = scene_.find<Terrain>(e)) {
                if (plants::trunks(*t).size() >= plants::kMostTrunks) add(Level::Warning, "plants", e, name(e) + " has more than 100,000 solid plants: one can walk through the others. Less amount, or trunk 0 for some of them, helps");
                for (const TerrainPlant& p : t->plants) {
                    if (p.kind == TerrainPlant::Kind::Model && p.modelId < 0) missing(e, p.modelPath, "model");
                    if (!p.layer.empty() && std::none_of(t->layers.begin(), t->layers.end(), [&](const TerrainLayer& l) { return l.name == p.layer; })) {
                        add(Level::Warning, "plants", e, name(e) + " has the plant \"" + p.name + "\" for the material \"" + p.layer + "\", which it doesn't have, so there are none");
                    }
                }
                for (const TerrainLayer& l : t->layers) for (const auto* map : {&l.colorMap, &l.normalMap, &l.metallicRoughnessMap}) if (!map->path.empty() && map->id < 0) missing(e, map->path, "texture");
            }
            if (const auto* u = scene_.find<UiElement>(e); u && !u->image.empty() && u->imageId < 0) missing(e, u->image, "picture");
            if (const auto* u = scene_.find<UiElement>(e); u && !u->font.empty() && u->fontId < 0) missing(e, u->font, "font");
            if (const auto* p = scene_.find<ParticleEmitter>(e); p && !p->texture.empty() && p->textureId < 0) missing(e, p->texture, "texture");
        }
        for (const auto [e, s, mesh] : scene_.registry().view<const Surface, const MeshRenderer>().each()) {
            if (!s.mirror || (s.imported && mesh.hasMaterials())) continue;
            glm::vec3 size = mesh.modelId >= 0 ? MeshLibrary::get(mesh.modelId).halfExtents : mesh.shape == PrimitiveType::Plane ? glm::vec3(0.5f, 0.0f, 0.5f) : glm::vec3(0.5f);
            size *= glm::abs(scene_.world(e).scale);
            const float thin = std::min({size.x, size.y, size.z}), wide = std::max({size.x, size.y, size.z}), middle = size.x + size.y + size.z - thin - wide;
            if (thin > middle * 0.5f) add(Level::Hint, "material", e, name(e) + " is a mirror, but not flat: only one side of its box shows the scene");
        }
        const auto drawn = [&](entt::entity e, const std::string& path) {
            if (!::files::ofCamera(path)) return;
            for (const auto [x, c] : scene_.registry().view<const GameCamera>().each()) if (::files::kCamera + c.picture == path) return;
            add(Level::Error, "camera", e, name(e) + " shows the picture \"" + path + "\", but no camera has one with this name");
        };
        for (const entt::entity e : scene_.entities()) {
            std::set<std::string> used;
            if (const auto* s = scene_.find<Surface>(e)) for (const auto* t : s->maps()) used.insert(t->path);
            if (const auto* u = scene_.find<UiElement>(e)) used.insert(u->image);
            if (const auto* p = scene_.find<ParticleEmitter>(e)) used.insert(p->texture);
            for (const std::string& path : used) drawn(e, path);
        }
        if (!scene_.environment.sky.empty() && scene_.environment.skyId < 0) missing(entt::null, scene_.environment.sky, "sky picture");
    }

    // Those that have nothing in their box.
    void decals() {
        for (const auto [e, decal] : scene_.registry().view<const Decal>().each()) {
            const WorldTransform t = scene_.world(e);
            const glm::mat3      turn = glm::mat3_cast(t.rotation);
            glm::vec3            reach(0.0f);
            for (int axis = 0; axis < 3; ++axis) reach += glm::abs(turn[axis] * t.scale[axis] * 0.5f);
            const entt::entity on = ::decals::carrier(scene_, e);
            const auto touches = [&](entt::entity x) {
                if (!decal.moving && (on != entt::null ? x != on : ::decals::moves(scene_, x))) return false;
                const auto box = placement::box(scene_, x, false);
                return box && glm::all(glm::lessThanEqual(box->low, t.position + reach + 0.001f)) && glm::all(glm::greaterThanEqual(box->high, t.position - reach - 0.001f));
            };
            bool any = decal.moving;
            for (const entt::entity x : scene_.registry().view<const MeshRenderer>()) if (any || (any = touches(x))) break;
            for (const entt::entity x : scene_.registry().view<const Terrain>()) if (any || (any = touches(x))) break;
            if (!any) add(Level::Warning, "decal", e, name(e) + " is on nothing: no surface is within its box. Things that move are only covered if it is attached to them, or with \"moving\"");
        }
    }

    void references() {
        for (const entt::entity e : scene_.entities()) {
            EntityData data = scene_.data(e);
            forEachReference(data, [&](EntityId& id) { if (scene_.findById(id) == entt::null) add(Level::Error, "entity is gone", e, name(e) + " refers to an entity that no longer exists"); });
            const auto areaOf = [&](entt::entity x) {
                for (x = scene_.parent(x); x != entt::null && !scene_.has<Area>(x);) x = scene_.parent(x);
                return x;
            };
            forEachReference(data, [&](EntityId& id) {
                const entt::entity to = scene_.findById(id), area = to == entt::null ? to : areaOf(to);
                if (area != entt::null && !scene_.isWithin(e, area)) add(Level::Hint, "area", e, name(e) + " refers to " + name(to) + ", which is only there while somebody is near the area " + name(area));
            });
            const MeshRenderer* mesh = scene_.find<MeshRenderer>(e);
            if (const auto* a = scene_.find<Animator>(e)) {
                if (const std::string problem = animation::problem(*a, animation::rigOf(mesh, a)); !problem.empty()) add(Level::Error, "animation", e, "The animation of " + name(e) + ": " + problem);
            }
            if (const auto* a = scene_.find<BoneAttachment>(e)) {
                const entt::entity parent = scene_.parent(e);
                const Rig*         rig    = parent == entt::null ? nullptr : animation::rigOf(scene_.find<MeshRenderer>(parent));
                if (!rig || rig->findNode(a->bone) < 0) add(Level::Error, "animation", e, name(e) + " is fixed to the bone \"" + a->bone + "\", which its parent does not have");
            }
            if (const auto* j = scene_.find<Joint>(e)) {
                const entt::entity other = j->target ? scene_.findById(j->target) : entt::entity{entt::null};
                const entt::entity a = moverOf(scene_, e), b = other == entt::null ? entt::entity{entt::null} : moverOf(scene_, other);
                if (a == entt::null && b == entt::null) add(Level::Warning, "joint without effect", e, "The joint of " + name(e) + " connects nothing that can move: one of the two needs a dynamic body");
                else if (a == b) add(Level::Warning, "joint without effect", e, "The joint of " + name(e) + " connects two parts of the same body");
            }
        }
    }

    void scripts(const std::function<const scripting::ScriptInfo&(const std::string&)>& describe) {
        for (const entt::entity e : scene_.entities()) {
            const Scripts* s = scene_.find<Scripts>(e);
            if (!s) continue;
            for (const ScriptFile& file : s->files) {
                const std::string           which = ::files::fileName(file.path);
                const scripting::ScriptInfo info  = describe(file.path);
                if (!info.error.empty()) {
                    add(Level::Error, "script", e, "The script " + which + " of " + name(e) + " cannot run: " + info.error);
                    continue;
                }
                for (const auto& [key, value] : file.values) {
                    const auto p = std::ranges::find(info.properties, key, &scripting::Property::name);
                    if (p == info.properties.end()) add(Level::Warning, "script", e, name(e) + " sets \"" + key + "\" of " + which + ", which the script no longer has");
                    else if (p->value.index() == value.index() && !p->fits(value)) add(Level::Error, "script", e, name(e) + " sets \"" + key + "\" of " + which + " to something that the script no longer allows");
                    else if (p->value.index() != value.index()) add(Level::Error, "script", e, name(e) + " sets \"" + key + "\" of " + which + " to another kind of value than the script expects");
                }
                for (const auto& p : info.properties) {
                    const auto* ref = std::get_if<EntityRef>(&p.value);
                    if (ref && !ref->id && !file.values.contains(p.name)) add(Level::Hint, "script", e, "\"" + p.name + "\" of " + which + " is not chosen for " + name(e));
                }
            }
        }
    }

    void light() {
        if (scene_.environment.skyId >= 0) return;
        bool any = false;
        for (const auto [e, l] : scene_.registry().view<const Light>().each()) any |= l.intensity > 0.0f || l.type == Light::Type::Directional;
        if (!any && !scene_.registry().view<const MeshRenderer>().empty()) add(Level::Warning, "no light", entt::null, "The scene is dark: it has neither a light nor a sky picture");
    }

    void bodies(const PhysicsWorld& world) {
        for (const PhysicsWorld::Overlap& o : world.overlaps(scene_, 0.03f)) {
            const bool floor = o.b == entt::null;
            add(Level::Warning, "inside of each other", o.a, name(o.a) + " is " + metres(o.depth) + " inside of " + (floor ? "the floor" : name(o.b)) + ", and will be pushed out when the game starts", floor ? entt::null : o.b);
        }
        for (const entt::entity e : scene_.entities()) {
            const auto b = placement::box(scene_, e, false);
            if (!b || !scene_.has<MeshRenderer>(e)) continue;
            const RigidBody* body = scene_.find<RigidBody>(e);
            if (scene_.floor() && b->high.y < -0.01f && scene_.parent(e) == entt::null) {
                add(Level::Warning, "below the floor", e, name(e) + " is entirely below the floor");
                continue;
            }
            // Something high up is meant to be there; a small gap rather is a mistake.
            if (!body || body->type == RigidBody::Type::Trigger || scene_.parent(e) != entt::null || scene_.has<Joint>(e)) continue;
            if (floating_++ > 2000) continue;
            const auto under = placement::below(scene_, world, e);
            if (under && under->gap > 0.03f && under->gap < 0.5f && !touches(world, e)) {
                add(Level::Hint, "floats", e, name(e) + " floats " + metres(under->gap) + " above " + (under->entity == entt::null ? "the floor" : name(under->entity)), under->entity);
            }
            const bool falls = body->type == RigidBody::Type::Dynamic || scene_.has<PlayerController>(e);
            if (falls && !under && scene_.environment.gravity > 0.0f && !body->lockMove.y) add(Level::Warning, "falls forever", e, "There is nothing below " + name(e) + " that it could land on");
        }
    }

    void cameras(const PhysicsWorld& world) {
        bool any = false;
        for (const auto [e, c] : scene_.registry().view<const GameCamera>().each()) {
            if (!c.picture.empty()) {
                for (const auto [other, o] : scene_.registry().view<const GameCamera>().each()) {
                    if (other < e && o.picture == c.picture) add(Level::Warning, "camera", e, name(e) + " and " + name(other) + " both draw the picture \"" + c.picture + "\"; only one of them is seen", other);
                }
            } else any = true;
            if (c.mode != GameCamera::Mode::Fixed) {
                if (!c.target && scene_.registry().view<const PlayerController>().empty()) add(Level::Warning, "camera", e, "The camera " + name(e) + " should follow the player, but there is none");
                continue;
            }
            if (const auto hit = world.touching(scene_, scene_.world(e).position, std::max(c.nearPlane, 0.05f)); hit && (*hit == entt::null || !scene_.isWithin(e, *hit))) {
                add(Level::Warning, "camera", e, "The camera " + name(e) + " is inside of " + (*hit == entt::null ? "the floor" : name(*hit)), *hit);
            }
        }
        if (!any && !scene_.registry().view<const PlayerController>().empty()) add(Level::Hint, "camera", entt::null, "There is a player, but no camera that follows it");
    }

    void ways() {
        std::vector<std::pair<entt::entity, entt::entity>> wanted;  // who, where to
        for (const auto [e, n] : scene_.registry().view<const Navigator>().each()) if (n.target && scene_.findById(n.target) != entt::null) wanted.emplace_back(e, scene_.findById(n.target));
        const auto players = scene_.registry().view<const PlayerController>();
        for (const auto [e, b] : scene_.registry().view<const RigidBody>().each()) {
            if (b.type == RigidBody::Type::Trigger && !players.empty() && moverOf(scene_, e) == entt::null) wanted.emplace_back(first(), e);
        }
        if (wanted.empty()) return;
        NavMesh ground;
        ground.update(scene_);
        for (const auto& [who, goal] : wanted) {
            const auto area = placement::box(scene_, goal, false);
            glm::vec3  to   = scene_.world(goal).position;
            if (area) to.y = area->low.y;
            const NavMesh::Path path = ground.path(feet(who), to);
            const bool          trigger = !scene_.has<Navigator>(who) || scene_.find<Navigator>(who)->target != scene_.id(goal);
            if (path.points.empty()) add(Level::Warning, "cannot walk", who, "There is no walkable ground under " + name(who));
            // An area that begins high up or behind a wall still counts if one can walk into it.
            else if (!path.complete && !(area && area->distance(path.points.back()) < 0.5f)) {
                add(trigger ? Level::Hint : Level::Warning, "cannot be reached", trigger ? goal : who, trigger ? name(who) + " cannot walk to the area " + name(goal) + "; jumping is not taken into account" : name(who) + " cannot reach " + name(goal), trigger ? who : goal);
            }
        }
    }

    void menus() {
        std::set<std::pair<EntityId, EntityId>> known;
        // As wide as most screens, and the narrowest one that there is.
        for (const glm::vec2 screen : {glm::vec2(1920.0f, 1080.0f), glm::vec2(1440.0f, 1080.0f)}) {
            GameUi ui;
            ui.layout(scene_, screen);
            for (const GameUi::Item& i : ui.items()) {
                const UiElement& el  = *scene_.find<UiElement>(i.entity);
                const glm::vec2  end = i.position + i.size;
                if ((i.position.x < -0.5f || i.position.y < -0.5f || end.x > ui.units().x + 0.5f || end.y > ui.units().y + 0.5f) && known.insert({i.id, 0}).second) {
                    add(Level::Warning, "menu", i.entity, name(i.entity) + " reaches out of the screen" + (screen.x < 1900.0f ? " if that is narrow (4:3)" : ""));
                }
                if (!GameUi::reacts(el) || !i.enabled) continue;
                const GameUi::Item* top = ui.at(i.position + i.size * 0.5f, scene_);
                if (top && !scene_.isWithin(top->entity, i.entity) && known.insert({i.id, top->id}).second) add(Level::Warning, "menu", i.entity, name(i.entity) + " cannot be clicked, as " + name(top->entity) + " covers it", top->entity);
            }
        }
    }

private:
    std::string name(entt::entity e) const { return "\"" + scene_.name(e) + "\""; }

    void add(Level level, const char* kind, entt::entity e, std::string text, entt::entity other = entt::null) {
        const auto same = static_cast<size_t>(std::ranges::count(found, kind, &Finding::kind));
        if (same > kMostOfAKind) return;
        if (same == kMostOfAKind) return found.push_back({level, kind, 0, 0, "There are more of this kind"});
        found.push_back({level, kind, e == entt::null ? 0 : scene_.id(e), other == entt::null ? 0 : scene_.id(other), std::move(text)});
    }

    // Whether something holds it from the side or from above, such as a shelf on a wall.
    bool touches(const PhysicsWorld& world, entt::entity e) const { return world.touched(scene_, e, 0.02f); }

    entt::entity first() const {
        for (const entt::entity e : scene_.entities()) if (scene_.has<PlayerController>(e)) return e;
        return entt::null;
    }
    glm::vec3 feet(entt::entity e) const {
        glm::vec3 p = scene_.world(e).position;
        if (const auto b = placement::box(scene_, e, false)) p.y = b->low.y;
        return p;
    }

    const Scene& scene_;
    int          floating_ = 0;
};
}  // namespace

const char* levelName(Level level) { return level == Level::Error ? "error" : level == Level::Warning ? "warning" : "hint"; }

std::vector<Finding> scene(const Scene& scene, const std::function<const scripting::ScriptInfo&(const std::string&)>& describe) {
    Check              c(scene);
    const PhysicsWorld world(scene);
    c.files();
    c.references();
    c.decals();
    if (describe) c.scripts(describe);
    c.light();
    c.bodies(world);
    c.cameras(world);
    c.ways();
    c.menus();
    std::ranges::stable_sort(c.found, {}, &Finding::level);
    return std::move(c.found);
}

}  // namespace check
