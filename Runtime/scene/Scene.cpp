#include "scene/Scene.h"

#include "assets/Files.h"
#include "render/MeshLibrary.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace {

const glm::vec3 kPalette[] = {
    {0.91f, 0.36f, 0.32f}, {0.98f, 0.70f, 0.28f}, {0.45f, 0.80f, 0.42f}, {0.30f, 0.68f, 0.90f},
    {0.62f, 0.48f, 0.90f}, {0.95f, 0.52f, 0.74f}, {0.35f, 0.82f, 0.78f}, {0.85f, 0.85f, 0.82f},
};

std::pair<std::string, std::string> sorted(const std::string& a, const std::string& b) { return a < b ? std::pair(a, b) : std::pair(b, a); }

}  // namespace

bool CollisionLayers::collide(const std::string& a, const std::string& b) const { return !std::binary_search(apart.begin(), apart.end(), sorted(a, b)); }

void CollisionLayers::setCollide(const std::string& a, const std::string& b, bool collide) {
    const auto pair = sorted(a, b);
    const auto it   = std::lower_bound(apart.begin(), apart.end(), pair);
    const bool there = it != apart.end() && *it == pair;
    if (collide && there) apart.erase(it);
    if (!collide && !there) apart.insert(it, pair);
}

void CollisionLayers::remove(const std::string& name) {
    if (names.front() == name) return;
    std::erase(names, name);
    std::erase_if(apart, [&](const auto& pair) { return pair.first == name || pair.second == name; });
}

entt::entity Scene::findById(EntityId id) const {
    const auto it = byId_.find(id);
    return it == byId_.end() ? entt::entity{entt::null} : it->second;
}

// Others that come and go only move it a little, so it is looked for around its last place. Several threads may do that at once.
size_t Scene::indexOf(entt::entity e) const {
    const size_t    count = order_.size();
    const Identity* known = registry_.valid(e) ? registry_.try_get<Identity>(e) : nullptr;
    if (!known) return count;
    std::atomic_ref<uint32_t> place(known->place);
    const size_t              from = std::min<size_t>(place.load(std::memory_order_relaxed), count - 1);
    for (size_t away = 0; away < count; ++away) {
        for (const size_t at : {from - away, from + away}) {  // below 0 is more than all
            if (at >= count || order_[at] != e) continue;
            if (away) place.store(static_cast<uint32_t>(at), std::memory_order_relaxed);
            return at;
        }
    }
    return count;
}

bool Scene::hasChildren(entt::entity e) const {
    const size_t next = indexOf(e) + 1;
    return next < order_.size() && depth(order_[next]) > depth(e);
}

// "Cube 1", "Cube 2", ...: for each the lowest number not used yet.
std::vector<std::string> Scene::uniqueNames(const std::vector<std::string>& bases) const {
    struct Numbers {
        std::vector<size_t> used;
        size_t              next = 1, seen = 0;
    };
    std::unordered_map<std::string_view, Numbers> numbers;
    for (const std::string& base : bases) numbers[base];
    for (const entt::entity e : order_) {
        const std::string_view other = name(e);
        const size_t           space = other.rfind(' ');
        if (space == std::string_view::npos || space + 1 == other.size() || other[space + 1] == '0') continue;
        size_t      number = 0;
        const char* end    = other.data() + other.size();
        const auto  result = std::from_chars(other.data() + space + 1, end, number);
        if (result.ec != std::errc() || result.ptr != end) continue;
        const auto it = numbers.find(other.substr(0, space));
        if (it != numbers.end()) it->second.used.push_back(number);
    }
    for (auto& [base, n] : numbers) std::sort(n.used.begin(), n.used.end());
    std::vector<std::string> names;
    for (const std::string& base : bases) {
        Numbers& n = numbers[base];
        for (; n.seen < n.used.size() && n.used[n.seen] <= n.next; ++n.seen) if (n.used[n.seen] == n.next) ++n.next;
        names.push_back(base + " " + std::to_string(n.next++));
    }
    return names;
}

entt::entity Scene::create(EntityData data) {
    const entt::entity e = registry_.create();
    if (data.id == 0) data.id = nextId_;
    nextId_ = std::max(nextId_, data.id + 1);
    Identity& identity = registry_.emplace<Identity>(e, data.id);
    if (data.parent) identity.parent = findById(data.parent);
    if (identity.parent != entt::null) identity.depth = depth(identity.parent) + 1;
    byId_[data.id] = e;
    registry_.emplace<Transform>(e);
    setData(e, data);
    selected = e;
    ++structure_;
    return e;
}

entt::entity Scene::append(EntityData data) {
    const entt::entity e = create(std::move(data));
    registry_.get<Identity>(e).place = static_cast<uint32_t>(order_.size());
    order_.push_back(e);
    return e;
}

std::span<const entt::entity> Scene::subtree(entt::entity e) const {
    const size_t first = indexOf(e);
    if (first == order_.size()) return {};
    size_t    end = first + 1;
    const int top = depth(e);
    while (end < order_.size() && depth(order_[end]) > top) ++end;
    return {order_.data() + first, end - first};
}

bool Scene::isWithin(entt::entity e, entt::entity ancestor) const {
    while (e != entt::null && e != ancestor) e = parent(e);
    return e != entt::null;
}

WorldTransform Scene::world(entt::entity e) const {
    // From the top down: with uneven scales, combining them in another order gives something else.
    std::array<entt::entity, 32> chain;
    size_t                       n = 0;
    for (; e != entt::null && n < chain.size(); e = parent(e)) chain[n++] = e;
    WorldTransform w = e == entt::null ? WorldTransform(transform(chain[--n])) : world(e);
    while (n > 0) {
        const entt::entity x = chain[--n];
        if (const BoneSocket* socket = registry_.try_get<BoneSocket>(x)) w = w * socket->at;
        w = w * transform(x);
    }
    return w;
}

WorldTransform Scene::frame(entt::entity e) const {
    const entt::entity p = parent(e);
    if (p == entt::null) return {};
    const BoneSocket* socket = registry_.try_get<BoneSocket>(e);
    return socket ? world(p) * socket->at : world(p);
}

void Scene::setWorld(entt::entity e, const WorldTransform& world) {
    const entt::entity p = parent(e);
    Transform&         t = transform(e);
    t       = (p == entt::null ? world : frame(e).toLocal(world)).asTransform();
    t.scale = glm::max(t.scale, glm::vec3(p == entt::null ? kMinScale : kMinChildScale));
}

bool Scene::setParent(entt::entity e, entt::entity parent, entt::entity before, bool keepWorld) {
    if (e == entt::null || before == e || isWithin(parent, e)) return false;
    if (before != entt::null && this->parent(before) != parent) return false;
    const WorldTransform was    = world(e);
    const bool           moves  = parent != this->parent(e);
    const auto           all    = subtree(e);
    const auto           begin  = order_.begin();
    const auto           first  = begin + (all.data() - order_.data()), last = first + static_cast<std::ptrdiff_t>(all.size());
    auto                 target = order_.end();
    if (before != entt::null) target = begin + static_cast<std::ptrdiff_t>(indexOf(before));
    else if (parent != entt::null) {
        const auto family = subtree(parent);
        target            = begin + (family.data() - order_.data()) + static_cast<std::ptrdiff_t>(family.size());
    }
    const int deeper = (parent == entt::null ? 0 : depth(parent) + 1) - depth(e);
    for (const entt::entity x : all) registry_.get<Identity>(x).depth += deeper;
    if (target > last) std::rotate(first, last, target);
    else if (target < first) std::rotate(target, first, last);
    registry_.get<Identity>(e).parent = parent;
    if (moves) registry_.remove<BoneAttachment, BoneSocket>(e);
    if (moves && keepWorld) setWorld(e, was);
    ++structure_;
    return true;
}

glm::vec4 Scene::bounds(entt::entity e) const {
    auto sphere = [&](entt::entity x) {
        const WorldTransform w = world(x);
        if (const Terrain* t = find<Terrain>(x)) return t->sphere(w);
        return glm::vec4(w.position, std::max({w.scale.x, w.scale.y, w.scale.z}) * 0.75f);
    };
    const auto all = subtree(e);
    if (all.size() < 2) return sphere(e);
    glm::vec3 low(1e30f), high(-1e30f);
    for (const entt::entity x : all) {
        const glm::vec4 s = sphere(x);
        low  = glm::min(low, glm::vec3(s) - s.w);
        high = glm::max(high, glm::vec3(s) + s.w);
    }
    return glm::vec4((low + high) * 0.5f, glm::length(high - low) * 0.5f);
}

entt::entity Scene::add(PrimitiveType type, const glm::vec3& position) {
    EntityData d;
    d.name               = uniqueName(primitiveName(type));
    d.transform.position = position;
    d.get<MeshRenderer>().emplace().shape = type;
    d.get<Surface>().emplace().color      = kPalette[colorIndex_++ % std::size(kPalette)];
    d.get<RigidBody>().emplace();
    if (type == PrimitiveType::Plane) {
        d.transform.scale        = glm::vec3(4.0f, 1.0f, 4.0f);
        d.get<RigidBody>()->type = RigidBody::Type::Static;
    }
    return append(std::move(d));
}

EntityData sunData() {
    EntityData d;
    d.name               = "Sun";
    d.transform.position = {0.0f, 6.0f, 0.0f};  // makes no difference to the light
    d.transform.rotation = Light::sunRotation(52.0f, 60.0f);
    Light& light         = d.get<Light>().emplace();
    light.type           = Light::Type::Directional;
    light.color          = {1.0f, 0.985f, 0.965f};
    light.intensity      = 1.0f;
    light.size           = 1.0f;
    return d;
}

entt::entity Scene::addSun() {
    EntityData d = sunData();
    if (std::any_of(order_.begin(), order_.end(), [&](entt::entity e) { return name(e) == d.name; })) d.name = uniqueName(d.name);
    return append(std::move(d));
}

entt::entity Scene::sun() const {
    entt::entity found = entt::null;
    for (const auto [e, light] : registry_.view<const Light>().each()) {
        if (light.type == Light::Type::Directional && (found == entt::null || id(e) < id(found))) found = e;
    }
    return found;
}

entt::entity Scene::addLight(const glm::vec3& position, Light::Type type) {
    if (type == Light::Type::Directional && sun() == entt::null) return addSun();
    static const char* const kNames[] = {"Light", "Spot Light", "Directional Light"};
    EntityData               d;
    d.name               = uniqueName(kNames[static_cast<int>(type)]);
    d.transform.position = position;
    Light& light         = d.get<Light>().emplace();
    light.type           = type;
    if (type == Light::Type::Spot) d.transform.rotation = {-90.0f, 0.0f, 0.0f};
    if (type == Light::Type::Directional) {
        d.transform.rotation = {-50.0f, 30.0f, 0.0f};
        light.intensity      = 0.5f;
    }
    return append(std::move(d));
}

entt::entity Scene::addSound(const std::string& path, int soundId, const glm::vec3& position) {
    EntityData  d;
    std::string base     = files::fileName(path);
    base                 = base.substr(0, base.rfind('.'));
    d.name               = uniqueName(base.empty() ? "Sound" : base);
    d.transform.position = position;
    AudioSource& source  = d.get<AudioSource>().emplace();
    source.path          = path;
    source.soundId       = soundId;
    return append(std::move(d));
}

entt::entity Scene::addCamera(GameCamera::Mode mode, const Transform& transform) {
    EntityData d;
    d.name      = uniqueName("Camera");
    d.transform = transform;
    d.get<GameCamera>().emplace().setMode(mode);
    return append(std::move(d));
}

entt::entity Scene::addDecal(const Transform& transform) {
    EntityData d;
    d.name      = uniqueName("Decal");
    d.transform = transform;
    d.get<Decal>().emplace();
    d.get<Surface>().emplace().color = glm::vec3(1.0f);
    return append(std::move(d));
}

entt::entity Scene::addEffect(ParticleEmitter::Effect effect, const glm::vec3& position) {
    static const char* const kNames[] = {"Fire", "Smoke", "Sparks"};
    EntityData d;
    d.name               = uniqueName(kNames[static_cast<int>(effect)]);
    d.transform.position = position;
    d.get<ParticleEmitter>().emplace().setEffect(effect);
    if (effect == ParticleEmitter::Effect::Fire) {
        Light& light    = d.get<Light>().emplace();
        light.color     = {1.0f, 0.62f, 0.30f};
        light.intensity = 4.0f;
        light.range     = 8.0f;
        light.shadows   = false;  // it would shine from within its fuel
    }
    return append(std::move(d));
}

entt::entity Scene::addUi(UiElement::Kind kind, entt::entity parent) {
    static const char* const kNames[] = {"Panel", "Text", "Picture", "Button", "Slider", "Toggle", "Bar", "Field"};
    EntityData d;
    d.name        = uniqueName(kNames[static_cast<int>(kind)]);
    UiElement& ui = d.get<UiElement>().emplace();
    ui.setKind(kind);
    if (kind == UiElement::Kind::Text || kind == UiElement::Kind::Button || kind == UiElement::Kind::Toggle) ui.text = kNames[static_cast<int>(kind)];
    if (kind == UiElement::Kind::Slider || kind == UiElement::Kind::Bar) ui.value = 0.5f;
    if (kind == UiElement::Kind::Panel) ui.size = {480.0f, 0.0f};
    const entt::entity e = append(std::move(d));
    if (parent != entt::null) setParent(e, parent, entt::null, false);
    return e;
}

entt::entity Scene::addPlayer(const glm::vec3& position) {
    EntityData d;
    d.name               = uniqueName("Player");
    d.transform.position = position;
    d.transform.scale    = glm::vec3(0.6f, 1.0f, 0.6f);
    d.get<MeshRenderer>().emplace().shape = PrimitiveType::Cylinder;
    d.get<Surface>().emplace().color      = glm::vec3(0.30f, 0.68f, 0.90f);
    d.get<RigidBody>().emplace();
    d.get<PlayerController>().emplace();
    return append(std::move(d));
}

entt::entity Scene::addModel(int modelId, const glm::vec3& position, const std::string& name) {
    const MeshLibrary::Asset& asset = MeshLibrary::get(modelId);
    EntityData                d;
    d.name                  = uniqueName(name.empty() ? MeshLibrary::toUtf8(MeshLibrary::toPath(asset.path).stem()) : name);
    d.get<MeshRenderer>()   = MeshRenderer{PrimitiveType::Cube, asset.path, modelId};
    d.get<Surface>()        = defaultSurface(&*d.get<MeshRenderer>());
    d.get<RigidBody>().emplace();
    if (!asset.rig.clips.empty()) d.get<Animator>().emplace();
    // Library meshes are normalised to unit size; restore the authored size when it is sensible.
    const float size     = asset.originalSize >= 0.1f && asset.originalSize <= 20.0f ? asset.originalSize : 1.0f;
    d.transform.scale    = glm::vec3(size);
    d.transform.position = position + glm::vec3(0.0f, asset.halfExtents.y * size, 0.0f);
    return append(std::move(d));
}

entt::entity Scene::addBlock(const BuildingBlock& block, const glm::vec3& position) {
    static const char* const kNames[] = {"Stairs", "Ramp", "Arch", "Wall", "Platform"};
    EntityData d;
    d.name               = uniqueName(kNames[static_cast<int>(block.kind)]);
    d.transform.position = position + glm::vec3(0.0f, block.size.y * 0.5f, 0.0f);
    d.get<MeshRenderer>().emplace().setBlock(block);
    Surface& surface         = d.get<Surface>().emplace();
    surface.color            = {0.62f, 0.60f, 0.57f};
    surface.roughness        = 0.85f;
    d.get<RigidBody>().emplace().type = RigidBody::Type::Static;
    return append(std::move(d));
}

bool Scene::floor() const { return environment.groundCollision && registry_.view<const Terrain>().empty(); }

entt::entity Scene::addTerrain(const glm::vec3& position) {
    EntityData d;
    d.name               = uniqueName("Terrain");
    d.transform.position = position;
    d.get<Terrain>().emplace();
    d.get<RigidBody>().emplace().type = RigidBody::Type::Static;
    return append(std::move(d));
}

entt::entity Scene::addEmpty(const glm::vec3& position) {
    EntityData d;
    d.name               = uniqueName("Entity");
    d.transform.position = position;
    return append(std::move(d));
}

template <typename C>
bool Scene::marked(entt::entity e) const {
    if (registry_.storage<C>() == nullptr || registry_.view<const C>().empty()) return false;
    for (; e != entt::null; e = parent(e)) if (has<C>(e)) return true;
    return false;
}

bool Scene::locked(entt::entity e) const { return marked<Locked>(e); }
bool Scene::hidden(entt::entity e) const { return marked<Hidden>(e); }

std::vector<EntityId> Scene::selectedIds() const {
    std::vector<EntityId> ids;
    if (selected == entt::null) return ids;
    ids.push_back(id(selected));
    if (othersOf_ == ids[0]) for (const EntityId other : others_) if (byId_.contains(other)) ids.push_back(other);
    return ids;
}

std::vector<entt::entity> Scene::selection() const {
    std::vector<entt::entity> all;
    for (const EntityId i : selectedIds()) all.push_back(findById(i));
    return all;
}

bool Scene::isSelected(entt::entity e) const {
    if (e == entt::null || selected == entt::null) return false;
    return e == selected || (!others_.empty() && othersOf_ == id(selected) && std::ranges::find(others_, id(e)) != others_.end());
}

std::vector<entt::entity> Scene::selectedTops() const {
    std::vector<entt::entity> all = selection();
    if (all.size() < 2) return all;
    const std::unordered_set<entt::entity> chosen(all.begin(), all.end());
    std::vector<entt::entity>              tops;
    for (size_t i = 0; i < order_.size();) {
        if (!chosen.contains(order_[i])) {
            ++i;
            continue;
        }
        tops.push_back(order_[i]);
        for (const int level = depth(order_[i++]); i < order_.size() && depth(order_[i]) > level;) ++i;
    }
    return tops;
}

void Scene::select(std::span<const entt::entity> all) {
    others_.clear();
    selected  = all.empty() ? entt::entity{entt::null} : all[0];
    othersOf_ = selectedId();
    for (size_t i = 1; i < all.size(); ++i) others_.push_back(id(all[i]));
}

void Scene::selectIds(std::span<const EntityId> ids) {
    std::vector<entt::entity> all;
    for (const EntityId i : ids) if (const entt::entity e = findById(i); e != entt::null) all.push_back(e);
    select(all);
}

void Scene::toggleSelected(entt::entity e) {
    if (e == entt::null) return;
    std::vector<entt::entity> all = selection();
    if (std::erase(all, e) == 0) all.insert(all.begin(), e);  // the latest one is the first
    select(all);
}

void Scene::renew(std::vector<EntityData>& copies, bool all) {
    std::vector<std::string>               names;
    std::unordered_map<EntityId, EntityId> fresh;
    std::unordered_set<std::string_view>   taken;
    if (!all) for (const entt::entity e : order_) taken.insert(name(e));
    std::vector<size_t> renamed;
    for (size_t i = 0; i < copies.size(); ++i) {
        EntityData& copy = copies[i];
        fresh.emplace(copy.id, nextId_);
        copy.id = nextId_++;
        if (!all && taken.insert(copy.name).second) continue;
        renamed.push_back(i);
        // Strip a trailing number so that "Cube 1" becomes "Cube 2", not "Cube 1 1".
        std::string  base = copy.name;
        const size_t last = base.find_last_not_of("0123456789");
        if (last != std::string::npos && last > 0 && last + 1 < base.size() && base[last] == ' ') base.resize(last);
        names.push_back(std::move(base));
    }
    names = uniqueNames(names);
    for (size_t i = 0; i < renamed.size(); ++i) copies[renamed[i]].name = names[i];
    for (EntityData& copy : copies) {
        // References within the copy lead to the copies.
        if (const auto it = fresh.find(copy.parent); it != fresh.end()) copy.parent = it->second;
        forEachReference(copy, [&](EntityId& id) { if (const auto it = fresh.find(id); it != fresh.end()) id = it->second; });
    }
}

entt::entity Scene::duplicate(entt::entity e) {
    if (e == entt::null) return entt::null;
    const auto made = duplicate(std::span<const entt::entity>(&e, 1));
    return made.empty() ? entt::entity{entt::null} : made[0];
}

std::vector<entt::entity> Scene::duplicate(std::span<const entt::entity> tops) {
    struct Branch {
        entt::entity from;
        size_t       size, end;  // behind it in the order
    };
    std::vector<Branch>     branches;
    std::vector<EntityData> copies;
    for (const entt::entity e : tops) {
        const auto all = subtree(e);
        if (all.empty()) continue;
        branches.push_back({e, all.size(), static_cast<size_t>(all.data() - order_.data()) + all.size()});
        for (const entt::entity x : all) copies.emplace_back(data(x)).get<Locked>().reset();
    }
    renew(copies, true);
    std::vector<entt::entity>                         firsts, made;
    std::vector<std::pair<const Branch*, size_t>>     places;  // where the copies of each start in `made`
    size_t                                            next = 0;
    for (const Branch& b : branches) {
        places.emplace_back(&b, made.size());
        firsts.push_back(entt::null);
        for (size_t i = 0; i < b.size; ++i) {
            EntityData& copy = copies[next++];
            if (i == 0) {  // beside the original
                const WorldTransform base = frame(b.from);
                copy.transform.position += glm::conjugate(base.rotation) * glm::vec3(1.0f, 0.0f, 0.0f) / base.scale;
            }
            made.push_back(create(std::move(copy)));
            if (i == 0) firsts.back() = made.back();
        }
    }
    // Each behind its original, all at once. Of those that end at the same place, what is deeper comes first.
    std::stable_sort(places.begin(), places.end(), [&](const auto& a, const auto& b) { return a.first->end != b.first->end ? a.first->end < b.first->end : a.first->size < b.first->size; });
    std::vector<entt::entity> order;
    order.reserve(order_.size() + made.size());
    size_t taken = 0;
    for (const auto& [branch, first] : places) {
        order.insert(order.end(), order_.begin() + static_cast<std::ptrdiff_t>(taken), order_.begin() + static_cast<std::ptrdiff_t>(branch->end));
        taken = branch->end;
        for (size_t i = 0; i < branch->size; ++i) {
            registry_.get<Identity>(made[first + i]).place = static_cast<uint32_t>(order.size());
            order.push_back(made[first + i]);
        }
    }
    order.insert(order.end(), order_.begin() + static_cast<std::ptrdiff_t>(taken), order_.end());
    order_ = std::move(order);
    if (!firsts.empty()) select(firsts);
    return firsts;
}

std::vector<entt::entity> Scene::insert(std::vector<EntityData> entities, entt::entity parent) {
    for (EntityData& d : entities) d.get<Locked>().reset();
    renew(entities, false);
    std::vector<entt::entity> tops;
    for (EntityData& d : entities) {
        const entt::entity e = append(std::move(d));
        if (this->parent(e) == entt::null) tops.push_back(e);
    }
    if (parent != entt::null) for (const entt::entity e : tops) setParent(e, parent);
    select(tops);
    return tops;
}

void Scene::remove(entt::entity e) {
    const auto all = subtree(e);
    if (all.empty()) return;
    const auto first = order_.begin() + (all.data() - order_.data());
    for (const entt::entity x : all) {
        if (selected == x) selected = entt::null;
        byId_.erase(id(x));
        registry_.destroy(x);
    }
    order_.erase(first, first + static_cast<std::ptrdiff_t>(all.size()));
    ++structure_;
}

void Scene::removeChildren(entt::entity e) {
    const auto all = subtree(e);
    if (all.size() < 2) return;
    const auto first = order_.begin() + (all.data() - order_.data()) + 1, last = first + static_cast<std::ptrdiff_t>(all.size() - 1);
    for (auto it = first; it != last; ++it) {
        if (selected == *it) selected = entt::null;
        byId_.erase(id(*it));
        registry_.destroy(*it);
    }
    order_.erase(first, last);
    ++structure_;
}

void Scene::addChildren(entt::entity e, std::span<const EntityData> all) {
    const size_t              end = indexOf(e) + subtree(e).size();
    std::vector<entt::entity> made;
    made.reserve(all.size());
    for (const EntityData& d : all) {
        made.push_back(create(d));
        registry_.get<Identity>(made.back()).place = static_cast<uint32_t>(end + made.size() - 1);
    }
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(end), made.begin(), made.end());
}

void Scene::clear() {
    setState({}, 0);
    colorIndex_ = 0;
}

void Scene::startNew() {
    clear();
    addSun();
    environment.bloom     = 0.3f;  // what a new scene begins with; those from files only have what they say
    environment.occlusion = 1.0f;
    environment.reflections = 1.0f;
    environment.fogLight    = 1.0f;  // as soon as there is fog
    selected              = entt::null;
}

EntityData Scene::data(entt::entity e) const {
    const entt::entity p = parent(e);
    EntityData         d{id(e), p == entt::null ? 0 : id(p), name(e), transform(e), {}};
    Components::forEach([&]<typename C>() {
        if (const C* c = find<C>(e)) d.get<C>() = *c;
    });
    return d;
}

void Scene::setData(entt::entity e, const EntityData& data) {
    name(e)      = data.name;
    transform(e) = data.transform;
    Components::forEach([&]<typename C>() {
        if (const auto& c = data.get<C>()) registry_.emplace_or_replace<C>(e, *c);
        else registry_.remove<C>(e);
    });
}

SceneState Scene::state() const {
    SceneState s;
    s.environment = environment;
    s.entities.reserve(order_.size());
    for (entt::entity e : order_) s.entities.push_back(data(e));
    return s;
}

bool Scene::matches(const SceneState& state) const {
    if (order_.size() != state.entities.size() || !(environment == state.environment)) return false;
    for (size_t i = 0; i < order_.size(); ++i) {
        if (!matches(order_[i], state.entities[i])) return false;
    }
    return true;
}

bool Scene::matches(entt::entity e, const EntityData& d) const {
    const Identity& identity = registry_.get<Identity>(e);
    bool            same     = identity.id == d.id && (identity.parent == entt::null ? 0 : id(identity.parent)) == d.parent && transform(e) == d.transform && identity.name == d.name;
    Components::forEach([&]<typename C>() {
        if (!same) return;
        const C*    live  = find<C>(e);
        const auto& saved = d.get<C>();
        same              = (live != nullptr) == saved.has_value() && (!live || *live == *saved);
    });
    return same;
}

void Scene::load(SceneState state) {
    std::vector<EntityData>&               in = state.entities;
    std::unordered_map<EntityId, EntityId> fresh;
    std::unordered_map<EntityId, size_t>   indexOfId;
    for (size_t i = 0; i < in.size(); ++i) {
        const EntityId id = nextId_++;
        if (in[i].id && fresh.emplace(in[i].id, id).second) indexOfId.emplace(in[i].id, i);
        in[i].id = id;
    }
    std::vector<std::vector<size_t>> children(in.size());
    std::vector<size_t>              roots;
    for (size_t i = 0; i < in.size(); ++i) {
        forEachReference(in[i], [&](EntityId& id) {
            const auto it = fresh.find(id);
            id            = it == fresh.end() ? 0 : it->second;
        });
        const auto it = in[i].parent ? indexOfId.find(in[i].parent) : indexOfId.end();
        if (it == indexOfId.end()) {
            in[i].parent = 0;
            roots.push_back(i);
        } else {
            in[i].parent = in[it->second].id;
            children[it->second].push_back(i);
        }
    }
    // Files may have been edited by hand: put children after their parents, and cut parents that go round in circles.
    SceneState          sorted;
    std::vector<bool>   done(in.size());
    std::vector<size_t> stack;
    sorted.environment = state.environment;
    sorted.entities.reserve(in.size());
    auto add = [&](size_t root) {
        stack.push_back(root);
        while (!stack.empty()) {
            const size_t i = stack.back();
            stack.pop_back();
            if (done[i]) continue;
            done[i] = true;
            sorted.entities.push_back(std::move(in[i]));
            for (size_t k = children[i].size(); k-- > 0;) stack.push_back(children[i][k]);
        }
    };
    for (const size_t i : roots) add(i);
    for (size_t i = 0; i < in.size(); ++i) {
        if (done[i]) continue;
        in[i].parent = 0;
        add(i);
    }
    setState(sorted, 0);
}

void Scene::setState(const SceneState& state, EntityId selection) {
    rebuild(state.environment, state.entities.size(), [&](size_t i) -> const EntityData& { return state.entities[i]; }, selection);
}

void Scene::rebuild(const Environment& env, size_t count, const std::function<const EntityData&(size_t)>& entity, EntityId selection) {
    ++structure_;
    registry_.clear();
    order_.clear();
    byId_.clear();
    order_.reserve(count);
    byId_.reserve(count);
    environment = env;
    for (size_t i = 0; i < count; ++i) append(entity(i));
    selected = selection ? findById(selection) : entt::entity{entt::null};
}
