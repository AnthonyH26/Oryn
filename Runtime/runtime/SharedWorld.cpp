#include "runtime/SharedWorld.h"

#include "assets/Files.h"
#include "runtime/Runtime.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <unordered_set>
#include <utility>

namespace {

using network::Reader;
using network::Writer;

constexpr float    kTick      = 1.0f / 20.0f;
constexpr double   kDelay     = 0.1;    // by which the others see things later
constexpr double   kGap       = 0.17;   // after a longer one between two places, something had been at rest
constexpr float    kJump      = 5.0f;   // metres from one place to the next: it was put there
constexpr int      kSettle    = 4;
constexpr size_t   kFastBytes = 1100;   // fits into one packet, so that not too much is lost at once
constexpr size_t   kBatch     = 60000;
constexpr uint32_t kOriginal  = 0x80000000u, kLocal = 0x40000000u, kPlace = 0x3FFFFFFFu;  // kinds of references

enum class Kind : uint8_t { Things, Motion };
enum class Thing : uint8_t { World, Created, Complete, Changed, Removed, Moved, Played, Values };

bool finite(const glm::vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && glm::length(v) < 1e9f; }

Writer& operator<<(Writer& w, const glm::vec3& v) { return w << v.x << v.y << v.z; }
glm::vec3 readVector(Reader& r) {
    glm::vec3 v;
    for (int i = 0; i < 3; ++i) v[i] = r.read<float>();
    return v;
}
Writer& operator<<(Writer& w, const glm::quat& q) {
    for (const float c : {q.w, q.x, q.y, q.z}) w << static_cast<int16_t>(std::lround(std::clamp(c, -1.0f, 1.0f) * 32767.0f));
    return w;
}
glm::quat readRotation(Reader& r) {
    float c[4];
    for (float& x : c) x = static_cast<float>(r.read<int16_t>()) / 32767.0f;
    const glm::quat q(c[0], c[1], c[2], c[3]);
    const float     length = glm::length(q);
    return length > 0.5f ? q / length : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

// What a script has shared can contain entities.
void translate(nlohmann::ordered_json& j, const std::function<uint32_t(uint32_t)>& f) {
    if (j.is_object()) {
        if (const auto it = j.find("$entity"); it != j.end() && it->is_number_unsigned()) *it = f(it->get<uint32_t>());
        else for (auto& [key, x] : j.items()) translate(x, f);
    } else if (j.is_array()) for (auto& x : j) translate(x, f);
}

// Whose other values stay if some are left out, as a server may not have the pictures.
bool merges(const std::string& component) { return component == "material" || component == "ui" || component == "particles"; }

}  // namespace

bool SharedWorld::following() const { return runtime_.session_.state() == network::Session::State::Joined; }
size_t SharedWorld::guests() const {
    const auto& s = runtime_.session_;
    return s.server() ? s.players().size() - (s.dedicated() ? 0 : 1) : 0;
}

void SharedWorld::trouble(const std::string& what) {
    oryn::Event e;
    e.type = oryn::Event::Type::Error;
    e.text = what;
    runtime_.emit(std::move(e));
}
void SharedWorld::giveUp(const std::string& why) { runtime_.session_.leave(why); }

// ---------------------------------------------------------------------------
// The scene
// ---------------------------------------------------------------------------

void SharedWorld::sceneStarted(bool fromFile) {
    Scene& scene = runtime_.scene_;
    originals_.clear();
    originalIds_.clear();
    originalOf_.clear();
    numbers_.clear();
    theirs_.clear();
    ours_.clear();
    hash_  = 0;
    fresh_ = true;
    if (fromFile) {
        const auto mix = [&](const void* data, size_t size) {
            for (size_t i = 0; i < size; ++i) hash_ = (hash_ ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ull;
        };
        hash_ = 14695981039346656037ull;
        originals_.reserve(scene.entities().size());
        for (const entt::entity e : scene.entities()) {
            originals_.push_back(scene.data(e));
            const EntityData& d = originals_.back();
            originalIds_.push_back(d.id);
            originalOf_.emplace(d.id, static_cast<uint32_t>(originals_.size()));
            const uint32_t parent = d.parent ? originalOf_.at(d.parent) : 0;
            const bool     shared = d.get<NetworkObject>().has_value();
            mix(d.name.data(), d.name.size() + 1);
            mix(&parent, sizeof(parent));
            mix(&shared, sizeof(shared));
        }
        if (!hash_) hash_ = 1;
    }
    waiting_ = false;
    if (following()) for (const entt::entity e : scene.registry().view<NetworkObject>()) scene.registry().emplace_or_replace<RemoteEntity>(e);
}

void SharedWorld::sceneMissing() {
    if (waiting_) giveUp("The scene of the server cannot be loaded");
}

void SharedWorld::connected() {
    fresh_   = true;
    epoch_   = 0;
    clock_   = 0.0;
    known_   = false;
    synced_  = false;
    waiting_ = false;
    later_.clear();
    joiners_.clear();
    ours_.clear();
    theirs_.clear();
    numbers_.clear();
    if (!following()) return;
    std::vector<entt::entity> all;
    for (const entt::entity e : runtime_.scene_.registry().view<NetworkObject>()) all.push_back(e);
    for (const entt::entity e : all) follow(e, true);
}

// What was in the scene belongs to this game again, and what came from the server goes.
void SharedWorld::disconnected() {
    Scene& scene = runtime_.scene_;
    for (const auto& [number, t] : std::exchange(theirs_, {})) {
        const entt::entity e = t.made ? scene.findById(t.id) : entt::entity{entt::null};
        if (e != entt::null) runtime_.destroy(e);
    }
    std::vector<entt::entity> all;
    for (const entt::entity e : scene.registry().view<RemoteEntity>()) all.push_back(e);
    for (const entt::entity e : all) follow(e, false);
    ours_.clear();
    numbers_.clear();
    joiners_.clear();
    later_.clear();
    waiting_ = false;
    fresh_   = true;
}

uint32_t SharedWorld::reference(EntityId id) const {
    if (const auto it = numbers_.find(id); it != numbers_.end()) return it->second;
    if (const auto it = originalOf_.find(id); it != originalOf_.end()) return kOriginal | it->second;
    return 0;
}

EntityId SharedWorld::resolve(uint32_t reference) const {
    const uint32_t place = reference & kPlace;
    if (reference & kLocal) return place;
    if (reference & kOriginal) return place >= 1 && place <= originalIds_.size() ? originalIds_[place - 1] : 0;
    const auto it = theirs_.find(place);
    return it == theirs_.end() ? 0 : it->second.id;
}

// Without the transform and the parent.
SharedWorld::json SharedWorld::describe(EntityData data) const {
    forEachReference(data, [&](EntityId& id) { id = reference(id); });
    json j = SceneJson::toJson(data, runtime_.root());
    for (const char* key : {"parent", "position", "rotation", "scale"}) j.erase(key);
    if (const auto m = j.find("material"); m != j.end()) {
        if (!m->contains("tiling")) (*m)["tiling"] = 1.0f;
        if (!m->contains("imported")) (*m)["imported"] = false;
    }
    if (const auto ui = j.find("ui"); ui != j.end() && ui->value("image", "x").empty()) ui->erase("image");
    if (const auto p = j.find("particles"); p != j.end() && p->value("texture", "x").empty()) p->erase("texture");
    return j;
}

SharedWorld::json SharedWorld::difference(const EntityData& before, const EntityData& now) const {
    json a = describe(before), b = describe(now), out = json::object();
    for (auto& [key, value] : b.items()) if (const auto it = a.find(key); it == a.end() || *it != value) out[key] = value;
    for (auto& [key, value] : a.items()) if (!b.contains(key)) out[key] = nullptr;
    if (before.parent != now.parent) out["parent"] = reference(now.parent);
    return out;
}

// ---------------------------------------------------------------------------
// The server
// ---------------------------------------------------------------------------

void SharedWorld::joined(uint32_t player) { joiners_.push_back(player); }

SharedWorld::Motion SharedWorld::motionOf(entt::entity e, const NetworkObject& n) const {
    const Scene&         scene  = runtime_.scene_;
    const entt::entity   parent = scene.parent(e);
    Motion               m;
    // The others may not know the parent.
    const WorldTransform at = parent == entt::null || reference(scene.id(parent)) ? WorldTransform(scene.transform(e)) : scene.world(e);
    m.position              = at.position;
    m.rotation              = at.rotation;
    m.scale                 = at.scale;
    if (n.animation) m.parameters = animation::parameters(scene, e);
    return m;
}

SharedWorld::json SharedWorld::valuesOf(EntityId id) const {
    json values = runtime_.scripts_ ? runtime_.scripts_->shared(id) : json();
    translate(values, [this](uint32_t x) { return reference(x); });
    return values;
}

void SharedWorld::add(entt::entity e) {
    const EntityId id     = runtime_.scene_.id(e);
    const uint32_t number = next_++;
    numbers_[id]          = number;
    ours_[number].id      = id;
}

void SharedWorld::writeWorld() {
    std::string path;
    if (!runtime_.sceneFile_.empty()) {
        path = files::toUtf8(files::toPath(runtime_.sceneFile_).lexically_relative(runtime_.root()));
        std::replace(path.begin(), path.end(), '\\', '/');
    }
    batch_ << Thing::World << hash_ << path;
}

// Everything about one, as it is now.
void SharedWorld::writeCreated(uint32_t number) {
    const Ours&        o     = ours_.at(number);
    const Scene&       scene = runtime_.scene_;
    const entt::entity e     = scene.findById(o.id);
    if (e == entt::null || !scene.has<NetworkObject>(e)) return;
    const NetworkObject& n        = *scene.find<NetworkObject>(e);
    const EntityData     data     = scene.data(e);
    const auto           original = originalOf_.find(o.id);
    const uint32_t       place    = original == originalOf_.end() ? 0 : original->second;
    json                 about;
    if (place) about = difference(originals_[place - 1], data);
    else {
        // With what is beneath it, unless that is shared itself.
        about = json::array();
        std::unordered_map<EntityId, size_t> places;
        for (const entt::entity x : scene.subtree(e)) {
            const entt::entity parent = scene.parent(x);
            if (x != e && (scene.has<NetworkObject>(x) || !places.contains(scene.id(parent)))) continue;
            const EntityData d    = scene.data(x);
            json             item = describe(d);
            if (x == e) item["parent"] = reference(d.parent);
            else {
                item["parent"]   = places.at(d.parent);
                item["position"] = SceneJson::toJson(d.transform.position);
                item["rotation"] = SceneJson::toJson(d.transform.rotation);
                item["scale"]    = SceneJson::toJson(d.transform.scale);
            }
            about.push_back(std::move(item));
            places[d.id] = about.size();
        }
    }
    const std::string text = about.dump(-1, ' ', false, json::error_handler_t::replace);
    if (text.size() > network::kStateBytes - 20000) {
        trouble("\"" + data.name + "\" is too large to be shared with the other players");
        return;
    }
    const Motion motion = motionOf(e, n);
    const json   values = valuesOf(o.id);
    if (batch_.bytes().size() + text.size() > kBatch) flush();
    batch_ << Thing::Created << number << place << text;
    batch_ << Thing::Moved;
    writeMotion(batch_, number, motion);
    if (n.animation) {
        const auto played = animation::played(scene, e);
        for (size_t l = 0; l < played.size(); ++l) writePlayed(number, l, played[l]);
    }
    if (!values.is_null()) batch_ << Thing::Values << number << values.dump(-1, ' ', false, json::error_handler_t::replace);
}

void SharedWorld::writePlayed(uint32_t number, size_t layer, const animation::Played& p) {
    batch_ << Thing::Played << number << static_cast<uint8_t>(std::min<size_t>(layer, 255)) << static_cast<int32_t>(p.state) << p.clip << p.phase << p.fade;
}

void SharedWorld::writeMotion(Writer& w, uint32_t number, const Motion& m) {
    const auto count = static_cast<uint8_t>(std::min<size_t>(m.parameters.size(), 255));
    const bool scaled = m.scale != glm::vec3(1.0f);
    w << number << count << scaled << m.position << m.rotation;
    if (scaled) w << m.scale;
    for (size_t i = 0; i < count; ++i) w << m.parameters[i];
}

void SharedWorld::remember(Ours& o, entt::entity e) {
    const Scene&         scene = runtime_.scene_;
    const NetworkObject& n     = *scene.find<NetworkObject>(e);
    o.data   = scene.data(e);
    o.motion = motionOf(e, n);
    o.values = valuesOf(o.id);
    o.settle = 0;
    o.played.clear();
    for (const auto& p : animation::played(scene, e)) o.played.push_back(p.count);
}

void SharedWorld::flush() {
    if (batch_.bytes().empty()) return;
    Writer w;
    w << Kind::Things << epoch_ << clock_;
    w.append(batch_.bytes());
    if (!runtime_.session_.sendState(to_, false, w.bytes())) trouble("Too much has changed at once to be shared with the other players");
    batch_.clear();
}

void SharedWorld::welcome() {
    if (!runtime_.session_.server()) return;
    if (guests() == 0) {
        joiners_.clear();
        ours_.clear();
        numbers_.clear();
        fresh_ = true;
        return;
    }
    if (fresh_) {
        fresh_ = false;
        joiners_.clear();
        ours_.clear();
        numbers_.clear();
        next_ = 1;
        ++epoch_;
        const Scene& scene = runtime_.scene_;
        for (const entt::entity e : scene.entities()) if (scene.has<NetworkObject>(e)) add(e);
        for (auto& [number, o] : ours_) remember(o, scene.findById(o.id));
        joiners_.push_back(0);  // everybody
    }
    for (const uint32_t player : std::exchange(joiners_, {})) {
        to_ = player;
        writeWorld();
        flush();  // on its own, as they may have to load it before they go on
        for (const auto& [number, o] : ours_) writeCreated(number);
        batch_ << Thing::Complete;
        flush();
        to_ = 0;
    }
}

void SharedWorld::send(float deltaSeconds) {
    if (!runtime_.session_.server() || fresh_) return;
    clock_ += deltaSeconds;
    if ((until_ -= deltaSeconds) > 1e-4f) return;
    until_ = std::max(until_ + kTick, 0.0f);

    const Scene& scene = runtime_.scene_;
    for (auto& [number, o] : ours_) o.there = false;
    std::unordered_set<entt::entity> added;
    for (const entt::entity e : scene.registry().view<NetworkObject>()) {
        const auto it = numbers_.find(scene.id(e));
        if (it == numbers_.end()) added.insert(e);
        else ours_.at(it->second).there = true;
    }
    for (auto it = ours_.begin(); it != ours_.end();) {
        if (it->second.there) {
            ++it;
            continue;
        }
        const bool stays = scene.findById(it->second.id) != entt::null;  // only its component is gone
        batch_ << Thing::Removed << it->first << stays;
        numbers_.erase(it->second.id);
        it = ours_.erase(it);
    }
    if (!added.empty()) {
        const uint32_t first = next_;
        for (const entt::entity e : scene.entities()) if (added.contains(e)) add(e);  // parents first; all have numbers before the first is described
        for (auto it = ours_.lower_bound(first); it != ours_.end(); ++it) {
            remember(it->second, scene.findById(it->second.id));
            writeCreated(it->first);
        }
    }

    Writer     fast;
    const auto sendFast = [&] {
        if (fast.bytes().empty()) return;
        Writer w;
        w << Kind::Motion << epoch_ << clock_;
        w.append(fast.bytes());
        runtime_.session_.sendState(0, true, w.bytes());
        fast.clear();
    };
    for (auto& [number, o] : ours_) {
        const entt::entity   e = scene.findById(o.id);
        const NetworkObject& n = *scene.find<NetworkObject>(e);
        // The transform goes its own way.
        o.data.transform = scene.transform(e);
        if (!scene.matches(e, o.data)) {
            EntityData now = scene.data(e);
            const json j   = difference(o.data, now);
            o.data         = std::move(now);
            if (!j.empty()) batch_ << Thing::Changed << number << j.dump(-1, ' ', false, json::error_handler_t::replace);
        }
        if (n.movement || n.animation) {
            Motion now = motionOf(e, n);
            if (!n.movement) now.position = o.motion.position, now.rotation = o.motion.rotation, now.scale = o.motion.scale;
            const bool same = glm::distance(now.position, o.motion.position) < 1e-4f && std::abs(glm::dot(now.rotation, o.motion.rotation)) > 0.9999995f && now.scale == o.motion.scale &&
                              std::equal(now.parameters.begin(), now.parameters.end(), o.motion.parameters.begin(), o.motion.parameters.end(), [](float a, float b) { return std::abs(a - b) < 1e-3f; });
            if (!same) o.motion = std::move(now), o.settle = kSettle;
            if (o.settle > 0) {
                if (--o.settle == 0) {  // the last word must not get lost
                    batch_ << Thing::Moved;
                    writeMotion(batch_, number, o.motion);
                } else {
                    writeMotion(fast, number, o.motion);
                    if (fast.bytes().size() > kFastBytes) sendFast();
                }
            }
        }
        if (n.animation && scene.has<Animator>(e)) {
            const auto played = animation::played(scene, e);
            o.played.resize(played.size());
            for (size_t l = 0; l < played.size(); ++l) {
                if (std::exchange(o.played[l], played[l].count) != played[l].count) writePlayed(number, l, played[l]);
            }
        }
        if (scene.has<Scripts>(e)) {
            json now = valuesOf(o.id), changes = json::object();
            for (const auto& [script, values] : now.items()) {
                for (const auto& [name, value] : values.items()) {
                    const bool known = o.values.is_object() && o.values.contains(script) && o.values[script].contains(name) && o.values[script][name] == value;
                    if (!known) changes[script][name] = value;
                }
            }
            if (!changes.empty()) batch_ << Thing::Values << number << changes.dump(-1, ' ', false, json::error_handler_t::replace);
            o.values = std::move(now);
        }
        if (batch_.bytes().size() > kBatch) flush();
    }
    sendFast();
    flush();
}

// ---------------------------------------------------------------------------
// The others
// ---------------------------------------------------------------------------

void SharedWorld::received(std::string state) {
    if (!following()) return;
    if (waiting_) {
        if (!state.empty() && state[0] == static_cast<char>(Kind::Things)) later_.push_back(std::move(state));
        return;
    }
    handle(state);
}

void SharedWorld::handle(const std::string& state) {
    Reader     r(state.data(), state.size());
    const auto kind  = r.read<uint8_t>();
    const auto epoch = r.read<uint32_t>();
    const auto time  = r.read<double>();
    if (!r.ok() || !std::isfinite(time) || kind > static_cast<uint8_t>(Kind::Motion)) return giveUp("The connection was ended, because of a message that makes no sense");
    if (kind == static_cast<uint8_t>(Kind::Motion) && (epoch != epoch_ || !known_)) return;  // of another scene
    // The clock of the server, without the jitter of the network.
    const double error = time - clock_;
    if (!synced_ || std::abs(error) > 0.5) clock_ = time, synced_ = true;
    else clock_ += error * 0.1;
    if (kind == static_cast<uint8_t>(Kind::Motion)) {
        while (r.ok() && !r.finished()) readMotion(r, time);
    }
    while (r.ok() && !r.finished()) {
        const auto thing = r.read<uint8_t>();
        switch (static_cast<Thing>(thing)) {
            case Thing::World:
                epoch_ = epoch;
                readWorld(r);
                break;
            case Thing::Created: readCreated(r); break;
            case Thing::Complete: {
                // What the server does not have any more.
                const Scene&          scene = runtime_.scene_;
                std::vector<EntityId> gone;
                for (const entt::entity e : scene.registry().view<RemoteEntity>()) if (!numbers_.contains(scene.id(e))) gone.push_back(scene.id(e));
                for (const EntityId id : gone) if (const entt::entity e = scene.findById(id); e != entt::null) runtime_.destroy(e);
                break;
            }
            case Thing::Removed: {
                const auto         number = r.read<uint32_t>();
                const bool         stays  = r.read<bool>();
                const auto         it     = theirs_.find(number);
                if (!r.ok() || it == theirs_.end()) break;
                const EntityId     id = it->second.id;
                const entt::entity e  = runtime_.scene_.findById(id);
                theirs_.erase(it);
                numbers_.erase(id);
                if (e == entt::null) break;
                if (stays) follow(e, false);
                else runtime_.destroy(e);
                break;
            }
            case Thing::Moved: readMotion(r, time); break;
            case Thing::Changed: {
                const auto         number = r.read<uint32_t>();
                const std::string  text   = r.text(network::kStateBytes);
                const entt::entity e      = runtime_.scene_.findById(resolve(number & kPlace));
                if (r.ok() && e != entt::null && SceneJson::harmless(text)) change(e, json::parse(text));
                break;
            }
            case Thing::Played: {
                const auto        number = r.read<uint32_t>();
                const auto        layer  = r.read<uint8_t>();
                animation::Played p;
                p.state = r.read<int32_t>();
                p.clip  = r.text(1000);
                p.phase = r.read<float>();
                p.fade  = r.read<float>();
                const entt::entity e = runtime_.scene_.findById(resolve(number & kPlace));
                if (r.ok() && e != entt::null && std::isfinite(p.phase) && std::isfinite(p.fade)) animation::follow(runtime_.scene_, e, layer, p);
                break;
            }
            case Thing::Values: {
                const auto        number = r.read<uint32_t>();
                const std::string text   = r.text(network::kStateBytes);
                const EntityId    id     = resolve(number & kPlace);
                if (!r.ok() || !id || !runtime_.scripts_ || !SceneJson::harmless(text)) break;
                json values = json::parse(text);
                translate(values, [this](uint32_t x) { return x & kLocal ? 0 : resolve(x); });
                runtime_.scripts_->share(id, values);
                break;
            }
            default: return giveUp("The connection was ended, because of a message that makes no sense");
        }
        if (!following() || waiting_) return;
    }
    if (!r.ok()) giveUp("The connection was ended, because of a message that makes no sense");
}

void SharedWorld::readWorld(Reader& r) {
    serverHash_            = r.read<uint64_t>();
    const std::string path = r.text(2000);
    if (!r.ok()) return;
    theirs_.clear();
    numbers_.clear();
    synced_          = false;
    const bool again = std::exchange(known_, true);  // the scene has changed since
    if (path.empty()) return;  // it has never been saved, such as in a test
    std::error_code             ec;
    const std::filesystem::path root = runtime_.root(), relative = files::toPath(path);
    const std::string           file = files::normalized(files::toUtf8(root / relative));
    const auto                  inside = files::toPath(file).lexically_relative(root);
    if (relative.is_absolute() || relative.has_root_path() || inside.empty() || *inside.begin() == ".." || files::extension(file) != ".scene" || !std::filesystem::exists(files::toPath(file), ec)) {
        return giveUp("The scene of the server is not in this game");
    }
    if (!again && file == runtime_.sceneFile_ && hash_ && (serverHash_ == 0 || serverHash_ == hash_)) return;
    runtime_.nextScene_ = file;
    waiting_            = true;
}

void SharedWorld::checkFiles(json entity) const {
    json scene = {{"entities", json::array({std::move(entity)})}};
    const std::filesystem::path root = runtime_.root();
    SceneJson::forEachFile(scene, [&](SceneJson::FileUse, json& path, json&) {
        const std::filesystem::path p = files::toPath(path.get<std::string>());
        const auto inside = files::toPath(files::normalized(files::toUtf8(root / p))).lexically_relative(root);
        if (p.is_absolute() || p.has_root_path() || inside.empty() || *inside.begin() == "..") throw std::runtime_error("it wants a file that does not belong to the game");
    });
}

void SharedWorld::follow(entt::entity e, bool remote) {
    auto& registry = runtime_.scene_.registry();
    if (registry.all_of<RemoteEntity>(e) == remote) return;
    if (remote) registry.emplace<RemoteEntity>(e);
    else registry.remove<RemoteEntity>(e);
    runtime_.physics_->refresh(runtime_.scene_, e);
    if (runtime_.scripts_) runtime_.scripts_->remoteChanged(runtime_.scene_.id(e));
}

entt::entity SharedWorld::make(std::vector<EntityData> branch, EntityId parent) {
    Scene&                 scene     = runtime_.scene_;
    const EntityId         selection = scene.selectedId();
    std::vector<EntityId>  ids;
    for (EntityData& d : branch) {
        const EntityId above = ids.empty() ? parent : d.parent >= 1 && d.parent <= ids.size() ? ids[d.parent - 1] : ids[0];
        d.id     = 0;
        d.parent = 0;
        const entt::entity e = scene.add(std::move(d));
        ids.push_back(scene.id(e));
        if (const entt::entity p = above ? scene.findById(above) : entt::entity{entt::null}; p != entt::null) {
            const BoneAttachment* bone = scene.find<BoneAttachment>(e);
            const auto            kept = bone ? std::optional(*bone) : std::nullopt;
            scene.setParent(e, p, entt::null, false);
            if (kept) scene.registry().emplace_or_replace<BoneAttachment>(e, *kept);
        }
    }
    scene.selected = selection ? scene.findById(selection) : entt::entity{entt::null};
    return scene.findById(ids.front());
}

// One of the scene's own that has been removed here before the connection.
entt::entity SharedWorld::makeAgain(size_t original) {
    std::vector<EntityData>              branch;
    std::vector<size_t>                  from;
    std::unordered_map<uint32_t, size_t> places;
    for (size_t i = original; i < originals_.size(); ++i) {
        const EntityData& d      = originals_[i];
        const uint32_t    parent = d.parent ? originalOf_.at(d.parent) : 0;
        if (i > original && (!places.contains(parent) || d.get<NetworkObject>())) continue;
        branch.push_back(d);
        forEachReference(branch.back(), [&](EntityId& id) {
            const auto it = originalOf_.find(id);
            id            = it == originalOf_.end() ? 0 : originalIds_[it->second - 1];
        });
        branch.back().parent                 = i > original ? static_cast<EntityId>(places.at(parent)) : 0;
        places[static_cast<uint32_t>(i + 1)] = branch.size();
        from.push_back(i);
    }
    const EntityData&  d = originals_[original];
    const entt::entity e = make(std::move(branch), d.parent ? originalIds_[originalOf_.at(d.parent) - 1] : 0);
    const auto         made = runtime_.scene_.subtree(e);
    for (size_t i = 0; i < from.size() && i < made.size(); ++i) originalIds_[from[i]] = runtime_.scene_.id(made[i]);
    return e;
}

void SharedWorld::readCreated(Reader& r) {
    const auto        number = r.read<uint32_t>();
    const auto        place  = r.read<uint32_t>();
    const std::string text   = r.text(network::kStateBytes);
    if (!r.ok() || !number || number > kPlace || theirs_.contains(number) || !SceneJson::harmless(text)) return;
    Scene& scene = runtime_.scene_;
    json   about = json::parse(text);
    if (place) {
        if (serverHash_ != hash_ || !hash_ || place > originals_.size()) return giveUp("The scene here is not the same as that of the server");
        entt::entity e    = scene.findById(originalIds_[place - 1]);
        const bool   gone = e == entt::null;
        if (gone) {
            e = makeAgain(place - 1);
            scene.registry().emplace<RemoteEntity>(e);
            runtime_.added(e);
        } else follow(e, true);
        const EntityId id = scene.id(e);
        theirs_[number]   = {id, false, {}, false};
        numbers_[id]      = number;
        if (about.is_object() && !about.empty()) change(e, about);
        return;
    }
    if (!about.is_array() || about.empty()) return;
    std::string warning;
    try {
        std::vector<EntityData> branch;
        EntityId                parent = 0;
        for (json& item : about) {
            checkFiles(item);
            EntityData d;
            const auto above = item.value("parent", 0u);
            item.erase("parent");
            if (branch.empty()) parent = above & kLocal ? 0 : resolve(above);
            SceneJson::read(item, d, runtime_.root(), warning);
            forEachReference(d, [&](EntityId& x) { x = x & kLocal ? 0 : resolve(x); });
            d.parent = branch.empty() ? 0 : above;
            branch.push_back(std::move(d));
        }
        branch.front().get<NetworkObject>().emplace(branch.front().get<NetworkObject>().value_or(NetworkObject{}));
        const entt::entity e  = make(std::move(branch), parent);
        const EntityId     id = scene.id(e);
        scene.registry().emplace<RemoteEntity>(e);
        theirs_[number] = {id, true, {}, false};
        numbers_[id]    = number;
        runtime_.added(e);
    } catch (const std::exception& error) {
        trouble(std::string("Something that the server shares cannot be shown: ") + error.what());
    }
    if (!warning.empty()) runtime_.game_.log(warning);
}

void SharedWorld::change(entt::entity e, const json& j) {
    if (!j.is_object()) return;
    Scene&         scene = runtime_.scene_;
    const EntityId id    = scene.id(e);
    try {
        checkFiles(j);
        if (const auto it = j.find("parent"); it != j.end()) {
            const auto         above  = it->get<uint32_t>();
            const EntityId     to     = above & kLocal ? 0 : resolve(above);
            const entt::entity parent = to ? scene.findById(to) : entt::entity{entt::null};
            if (!scene.isWithin(parent, e) && parent != scene.parent(e)) {
                const entt::entity carrier = runtime_.physics_->remove(scene, e);
                scene.setParent(e, parent, entt::null, false);
                if (carrier != entt::null) runtime_.physics_->refresh(scene, carrier);
                runtime_.physics_->refresh(scene, e);
                theirs_.at(numbers_.at(id)).samples.clear();
            }
        }
        // References that are here already are told apart from those of the server.
        EntityData  d = scene.data(e);
        const auto  parent = d.parent;
        std::string warning;
        forEachReference(d, [&](EntityId& x) { x |= kLocal; });
        json fresh = j, cleared = json::object();
        for (const char* key : {"parent", "position", "rotation", "scale"}) fresh.erase(key);
        for (const auto& [key, value] : fresh.items()) if (value.is_object() && !merges(key)) cleared[key] = nullptr;  // what is left out has its usual value
        SceneJson::read(cleared, d, runtime_.root(), warning);
        SceneJson::read(fresh, d, runtime_.root(), warning);
        forEachReference(d, [&](EntityId& x) { x = resolve(x); });
        d.parent = parent;
        if (!d.get<NetworkObject>()) d.get<NetworkObject>().emplace();
        scene.setData(e, d);
        const auto any = [&](std::initializer_list<const char*> keys) { return std::any_of(keys.begin(), keys.end(), [&](const char* k) { return j.contains(k); }); };
        if (any({"mesh", "rigidBody", "player", "navigator"})) {
            runtime_.physics_->refresh(scene, e);
            runtime_.navigators_->sceneChanged();
        }
        if (any({"joint"})) runtime_.physics_->jointChanged(scene, e);
        if (any({"scripts"}) && runtime_.scripts_) runtime_.scripts_->changed(id);
        if (!warning.empty()) runtime_.game_.log(warning);
    } catch (const std::exception& error) {
        trouble("A change of \"" + scene.name(e) + "\" on the server cannot be shown: " + error.what());
    }
}

void SharedWorld::readMotion(Reader& r, double time) {
    const auto         number = r.read<uint32_t>();
    const auto         count  = r.read<uint8_t>();
    const bool         scaled = r.read<bool>();
    const glm::vec3    position = readVector(r);
    const glm::quat    rotation = readRotation(r);
    const glm::vec3    scale    = scaled ? readVector(r) : glm::vec3(1.0f);
    std::vector<float> parameters(count);
    for (float& p : parameters) p = r.read<float>();
    const auto it = theirs_.find(number);
    if (!r.ok() || it == theirs_.end() || !finite(position) || !finite(scale) || !std::all_of(parameters.begin(), parameters.end(), [](float p) { return std::isfinite(p); })) return;
    Scene&             scene = runtime_.scene_;
    Theirs&            t     = it->second;
    const entt::entity e     = scene.findById(t.id);
    if (e == entt::null) return;
    if (!t.samples.empty() && time <= t.samples.back().time) return;  // overtaken by a later one
    if (!parameters.empty()) animation::setParameters(scene, e, parameters);
    if (const glm::vec3 size = glm::max(scale, glm::vec3(kMinChildScale)); scene.transform(e).scale != size) {
        scene.transform(e).scale = size;
        runtime_.physics_->refresh(scene, e);
        runtime_.navigators_->sceneChanged();
    }
    const Sample now{time, position, rotation};
    if (t.samples.empty()) place(e, now, false);
    else if (time - t.samples.back().time > kGap) {
        Sample still = t.samples.back();
        still.time   = time - static_cast<double>(kTick);
        t.samples.push_back(still);
    }
    t.samples.push_back(now);
    while (t.samples.size() > 32) t.samples.pop_front();
    t.moving = true;
}

void SharedWorld::place(entt::entity e, const Sample& at, bool smooth) {
    Scene&          scene = runtime_.scene_;
    Transform&      now   = scene.transform(e);
    const glm::vec3 scale = now.scale;
    now                   = WorldTransform(at.position, at.rotation, scale).asTransform();
    now.scale             = scale;  // no drift
    runtime_.physics_->moved(scene, e, smooth);
    if (moverOf(scene, e) == entt::null) runtime_.navigators_->sceneChanged();
}

void SharedWorld::receive(float deltaSeconds) {
    if (!following()) return;
    while (!waiting_ && !later_.empty() && following()) {
        const std::string state = std::move(later_.front());
        later_.erase(later_.begin());
        handle(state);
    }
    if (!following() || waiting_) return;
    clock_ += deltaSeconds;
    const double shown = clock_ - kDelay;
    for (auto& [number, t] : theirs_) {
        if (!t.moving) continue;
        const entt::entity e = runtime_.scene_.findById(t.id);
        if (e == entt::null) {
            t.moving = false;
            continue;
        }
        while (t.samples.size() > 1 && t.samples[1].time <= shown) t.samples.pop_front();
        Sample at = t.samples.front();
        bool   smooth = true;
        if (t.samples.size() == 1) t.moving = shown < at.time;  // it has arrived
        else if (shown > at.time) {
            const Sample& next = t.samples[1];
            const auto    part = static_cast<float>((shown - at.time) / (next.time - at.time));
            if (glm::distance(at.position, next.position) < kJump) {
                at.position = glm::mix(at.position, next.position, part);
                at.rotation = glm::slerp(at.rotation, next.rotation, part);
            }
        }
        if (glm::distance(at.position, runtime_.scene_.transform(e).position) > kJump) smooth = false;
        place(e, at, smooth);
    }
}
