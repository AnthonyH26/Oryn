#include "runtime/SharedWorld.h"

#include "assets/JsonText.h"
#include "assets/Files.h"
#include "audio/SoundLibrary.h"
#include "core/Profile.h"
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
constexpr float    kNear      = 60.0f;  // metres from a player's character: up to there they get each movement with every tick, up to kMiddle with every second, and beyond with every fourth
constexpr float    kMiddle    = 150.0f;
constexpr float    kJump      = 5.0f;   // metres from one place to the next: it was put there
constexpr int      kSettle    = 4;
constexpr size_t   kFastBytes = 1100;   // fits into one packet, so that not too much is lost at once
constexpr size_t   kBatch     = 60000;
constexpr size_t   kReserve   = 2;      // steps of a player that the server keeps waiting, so that they don't run out when some come late
constexpr size_t   kWaiting   = 60;     // at most
constexpr size_t   kRepeated  = 5;      // so many steps are sent each time, as some messages get lost
constexpr int      kAbsent    = 15;     // steps without any, after which a character stops walking
constexpr size_t   kActions   = 64;
constexpr size_t   kPast      = 180;
constexpr uint32_t kOriginal  = 0x80000000u, kLocal = 0x40000000u, kPlace = 0x3FFFFFFFu;  // kinds of references

enum class Kind : uint8_t { Things, Motion, Answer };
enum class Thing : uint8_t { World, Created, Complete, Changed, Removed, Moved, Played, Values, Called, Sound, Silent, Burst, File, FileStops, Ground, Look };
enum class Up : uint8_t { Commands, Call };  // from the players

// So exactly it is sent, and used here as well.
int16_t whole(float v) { return static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); }
float   part(int16_t v) { return static_cast<float>(v) / 32767.0f; }
float   rounded(float v) { return part(whole(v)); }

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

Writer& operator<<(Writer& w, const CharacterState& s) {
    return w << s.velocity << s.grounded << s.crouching << s.airTime << s.jumpLeft << s.step << s.lowered << s.crouchHeight;
}
bool read(Reader& r, CharacterState& s) {
    s.velocity  = readVector(r);
    s.grounded  = r.read<bool>();
    s.crouching = r.read<bool>();
    for (float* f : {&s.airTime, &s.jumpLeft, &s.step, &s.lowered, &s.crouchHeight}) *f = r.read<float>();
    const auto within = [](float v, float low, float high) { return v >= low && v <= high; };
    return r.ok() && finite(s.velocity) && within(s.airTime, 0.0f, 1e10f) && within(s.jumpLeft, 0.0f, 100.0f) && within(s.step, -100.0f, 100.0f) && within(s.lowered, 0.0f, 1e4f) &&
           within(s.crouchHeight, 0.01f, 1.0f);
}
Writer& exact(Writer& w, const glm::quat& q) { return w << q.w << q.x << q.y << q.z; }
bool    readExact(Reader& r, glm::quat& q) {
    for (float* f : {&q.w, &q.x, &q.y, &q.z}) *f = r.read<float>();
    const float length = glm::length(q);
    if (!r.ok() || !(length > 0.9f && length < 1.1f)) return false;
    q /= length;
    return true;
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

nlohmann::ordered_json lookOf(const Environment& env) {
    nlohmann::ordered_json all = SceneJson::toJson(env, {}), out = nlohmann::ordered_json::object();
    for (const char* name : SceneJson::lookOf()) out[name] = std::move(all[name]);
    return out;
}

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
    pilots_.clear();
    told_.clear();
    shaped_.clear();
    sounds_.clear();
    ownersMarked_ = 0;
    if (following()) sleepAll();
}

void SharedWorld::sleepAll() {
    Scene& scene = runtime_.scene_;
    for (const entt::entity e : scene.registry().view<NetworkObject>()) for (const entt::entity x : scene.subtree(e)) scene.registry().emplace_or_replace<RemoteEntity>(x);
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
    pilots_.clear();
    told_.clear();
    sounds_.clear();
    sent_.clear();
    unsent_       = 0;
    me_           = runtime_.session_.me();
    ownersMarked_ = 0;
    if (!following()) return;
    std::vector<entt::entity> all;
    for (const entt::entity e : runtime_.scene_.entities()) if (shared(e)) all.push_back(e);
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
    abandon([this](uint32_t player) { return player != me_; });
    scene.registry().clear<PlayersEntity>();
    ours_.clear();
    numbers_.clear();
    joiners_.clear();
    later_.clear();
    pilots_.clear();
    told_.clear();
    sounds_.clear();
    waiting_ = false;
    fresh_   = true;
    owns_    = false;
}

// ---------------------------------------------------------------------------
// Who owns what
// ---------------------------------------------------------------------------

const NetworkObject* SharedWorld::rules(entt::entity e) const {
    const Scene& scene = runtime_.scene_;
    for (; e != entt::null; e = scene.parent(e)) if (const NetworkObject* n = scene.find<NetworkObject>(e)) return n;
    return nullptr;
}
bool SharedWorld::shared(entt::entity e) const { return rules(e) != nullptr; }

uint32_t SharedWorld::owner(entt::entity e) const {
    const Scene& scene = runtime_.scene_;
    for (; e != entt::null; e = scene.parent(e)) if (const NetworkObject* n = scene.find<NetworkObject>(e); n && n->owner) return n->owner;
    return 0;
}

bool SharedWorld::mine(entt::entity e) const {
    using State = network::Session::State;
    const State state = runtime_.session_.state();
    if (state != State::Hosting && state != State::Joined) return true;
    const uint32_t player = owner(e);
    return player ? player == me_ : state == State::Hosting || !shared(e);
}

const Input* SharedWorld::input(entt::entity e) const {
    static const Input none;
    if (mine(e)) return nullptr;
    const auto it = pilots_.find(owner(e));
    return it == pilots_.end() ? &none : &it->second.input;
}

// Those of players who are not there any more.
void SharedWorld::abandon(const std::function<bool(uint32_t)>& gone) {
    Scene&                scene = runtime_.scene_;
    std::vector<EntityId> all;
    for (const auto& [e, n] : scene.registry().view<NetworkObject>().each()) if (n.owner && gone(n.owner)) all.push_back(scene.id(e));
    std::sort(all.begin(), all.end());
    for (const EntityId id : all) {
        const entt::entity e = scene.findById(id);
        if (e == entt::null) continue;
        if (NetworkObject* n = scene.find<NetworkObject>(e); n->stays) n->owner = 0;
        else runtime_.destroy(e);
    }
}

// Only does something if it has changed.
void SharedWorld::markOwners() {
    Scene&   scene = runtime_.scene_;
    auto&    registry = scene.registry();
    uint64_t now   = 0;
    for (const auto& [e, n] : registry.view<NetworkObject>().each()) if (n.owner) now += (uint64_t(scene.id(e)) << 32 | n.owner) * 0x9E3779B97F4A7C15ull;
    if (now) now = (now ^ scene.structure()) | 1;
    if (now == ownersMarked_) return;
    ownersMarked_ = now;
    owns_         = false;
    registry.clear<PlayersEntity>();
    if (!now) return;
    for (const entt::entity e : scene.entities()) {  // parents first
        const NetworkObject* n      = scene.find<NetworkObject>(e);
        const entt::entity   parent = scene.parent(e);
        const PlayersEntity* above  = parent == entt::null ? nullptr : scene.find<PlayersEntity>(parent);
        if (n && n->owner) registry.emplace<PlayersEntity>(e, n->owner == me_);
        else if (above) registry.emplace<PlayersEntity>(e, PlayersEntity(*above));
        owns_ |= n && n->owner && n->owner == me_;
    }
}

// ---------------------------------------------------------------------------
// What players do
// ---------------------------------------------------------------------------

void SharedWorld::drive(const PlayerInput& player, const Input& input) {
    if (!following()) return;
    Command& c = coming_;
    c.move.move   = {rounded(player.move.x), 0.0f, rounded(player.move.z)};
    c.move.sprint = player.sprint;
    c.move.crouch = player.crouch;
    c.move.walk   = player.walk;
    c.move.jump |= player.jump;
    c.aim              = glm::vec3(rounded(input.aim().x), rounded(input.aim().y), rounded(input.aim().z));
    const auto& all    = runtime_.scene_.environment.input.actions;
    const size_t count = std::min(all.size(), kActions);
    c.actions.resize(count);
    heldNow_.resize(count);
    // A key that is pressed and let go between two steps still counts.
    for (size_t i = 0; i < count; ++i) {
        Action&         a = c.actions[i];
        const glm::vec2 v = input.value(all[i].name);
        heldNow_[i]       = input.held(all[i].name);
        a.held            = (a.held && !stepped_) || heldNow_[i];
        a.value           = {rounded(v.x), rounded(v.y)};
        a.motion += input.motion(all[i].name);
    }
    stepped_ = false;
}

void SharedWorld::beginStep() {
    if (following()) {
        command_        = coming_;
        command_.number = ++number_;
        sent_.push_back(command_);
        ++unsent_;
        while (sent_.size() > kRepeated + 3) sent_.pop_front();
        coming_.move.jump = false;
        for (size_t i = 0; i < coming_.actions.size(); ++i) coming_.actions[i].motion = glm::vec2(0.0f), coming_.actions[i].held = heldNow_[i];
        stepped_ = true;
        return;
    }
    for (auto& [player, p] : pilots_) {
        p.now.clear();
        p.allowed    = std::min(p.allowed + 1.02f, 30.0f);  // clocks are not equally fast
        const auto use = [&](const Command& c) {
            p.allowed -= 1.0f;
            p.now.push_back(c.move);
            if (std::exchange(p.fresh, false)) for (Action& a : p.sum.actions) a.motion = glm::vec2(0.0f), a.held = false;
            p.sum.actions.resize(c.actions.size());
            for (size_t i = 0; i < c.actions.size(); ++i) {
                p.sum.actions[i].value = c.actions[i].value;
                p.sum.actions[i].motion += c.actions[i].motion;
                p.sum.actions[i].held |= c.actions[i].held;
            }
            p.sum.aim = c.aim;
        };
        if (p.waiting.empty()) p.filling = true;
        else if (p.waiting.size() >= kReserve) p.filling = false;
        if (!p.filling) {
            p.missing = 0;
            for (size_t n = p.waiting.size() > kReserve + 4 ? 2 : 1; n > 0 && !p.waiting.empty() && p.allowed >= 1.0f; --n) {
                p.done = p.waiting.front().number;
                use(p.waiting.front());
                p.waiting.pop_front();
            }
        } else if (++p.missing > kAbsent && p.allowed >= 1.0f) {  // it still falls, and is carried along
            Command nothing;
            nothing.aim = p.sum.aim;
            nothing.actions.resize(p.sum.actions.size());
            use(nothing);
        }
    }
}

void SharedWorld::commit() {
    const auto& all = runtime_.scene_.environment.input.actions;
    for (auto& [player, p] : pilots_) {
        const bool none = std::exchange(p.fresh, true);  // no step since the last time
        for (size_t i = 0; i < std::min(all.size(), p.sum.actions.size()); ++i) {
            const Action& a = p.sum.actions[i];
            p.input.set(all[i].name, a.value, none ? glm::vec2(0.0f) : a.motion, a.held);
        }
        p.input.lookAlong(p.sum.aim);
    }
}

const CharacterDrivers* SharedWorld::drivers() {
    const auto state = runtime_.session_.state();
    if (state != network::Session::State::Hosting && state != network::Session::State::Joined) return nullptr;
    if (!drivers_.begin) {
        drivers_.begin  = [this] { beginStep(); };
        drivers_.inputs = [this](entt::entity e, std::vector<PlayerInput>& inputs) {
            if (following()) {
                if (!runtime_.scene_.has<RemoteEntity>(e)) return false;
                inputs.push_back(command_.move);
                return true;
            }
            const uint32_t player = owner(e);
            if (!player || player == me_) return false;
            if (const auto it = pilots_.find(player); it != pilots_.end()) inputs = it->second.now;
            return true;
        };
        drivers_.done = [this](entt::entity e, const CharacterStep& step) {
            if (!following()) return;
            const auto number = numbers_.find(runtime_.scene_.id(e));
            const auto it     = number == numbers_.end() ? theirs_.end() : theirs_.find(number->second);
            if (it == theirs_.end()) return;
            it->second.past.push_back({command_.number, step, *runtime_.physics_->character(runtime_.scene_, e)});
            if (it->second.past.size() > kPast) it->second.past.pop_front();
        };
    }
    return &drivers_;
}

void SharedWorld::driven() {
    if (!unsent_ || !following()) return;
    const size_t count = std::min(std::max(unsent_, kRepeated), sent_.size());
    unsent_            = 0;
    if (!owns_ || waiting_ || !known_) return;
    Writer w;
    w << Up::Commands << epoch_ << sent_[sent_.size() - count].number << static_cast<uint8_t>(count);
    for (size_t k = sent_.size() - count; k < sent_.size(); ++k) {
        const Command& c = sent_[k];
        w << static_cast<uint8_t>(int(c.move.jump) | c.move.sprint << 1 | c.move.crouch << 2 | c.move.walk << 3) << whole(c.move.move.x) << whole(c.move.move.z);
        w << whole(c.aim.x) << whole(c.aim.y) << whole(c.aim.z) << static_cast<uint8_t>(c.actions.size());
        for (const Action& a : c.actions) {
            const bool value = a.value != glm::vec2(0.0f), motion = a.motion != glm::vec2(0.0f);
            w << static_cast<uint8_t>(int(a.held) | value << 1 | motion << 2);
            if (value) w << whole(a.value.x) << whole(a.value.y);
            if (motion) w << a.motion.x << a.motion.y;
        }
    }
    runtime_.session_.sendState(0, true, w.bytes());
}

void SharedWorld::readCommands(uint32_t player, Reader& r) {
    const auto epoch = r.read<uint32_t>(), first = r.read<uint32_t>();
    const auto count = r.read<uint8_t>();
    std::vector<Command> all;
    bool                 good = first > 0 && first < 0xFFFFFF00u && count <= kRepeated + 3;
    for (uint32_t k = 0; good && k < count; ++k) {
        Command& c = all.emplace_back();
        c.number   = first + k;
        const auto flags = r.read<uint8_t>();
        c.move.jump = flags & 1, c.move.sprint = flags & 2, c.move.crouch = flags & 4, c.move.walk = flags & 8;
        c.move.move.x = part(r.read<int16_t>());
        c.move.move.z = part(r.read<int16_t>());
        for (int i = 0; i < 3; ++i) c.aim[i] = part(r.read<int16_t>());
        if (glm::length(c.move.move) > 1.0001f) c.move.move = glm::normalize(c.move.move);
        const auto actions = r.read<uint8_t>();
        good               = r.ok() && actions <= kActions;
        for (int i = 0; good && i < actions; ++i) {
            Action&    a = c.actions.emplace_back();
            const auto f = r.read<uint8_t>();
            a.held       = f & 1;
            if (f & 2) for (int x = 0; x < 2; ++x) a.value[x] = part(r.read<int16_t>());
            if (f & 4) for (int x = 0; x < 2; ++x) a.motion[x] = r.read<float>();
            good = r.ok() && std::isfinite(a.motion.x) && std::isfinite(a.motion.y);
            a.motion = glm::clamp(a.motion, -1e5f, 1e5f);
        }
    }
    if (!good || !r.finished()) return runtime_.session_.remove(player, true);
    const auto it = pilots_.find(player);
    if (epoch != epoch_ || it == pilots_.end()) return;  // of another scene
    Pilot& p = it->second;
    for (Command& c : all) {
        if (c.number <= (p.waiting.empty() ? p.done : p.waiting.back().number)) continue;
        p.waiting.push_back(std::move(c));
        if (p.waiting.size() > kWaiting) p.waiting.pop_front();
    }
}

uint32_t SharedWorld::reference(EntityId id) const {
    if (!id) return 0;
    if (const auto it = numbers_.find(id); it != numbers_.end()) return it->second;
    if (const auto it = originalOf_.find(id); it != originalOf_.end()) return kOriginal | it->second;
    return 0;
}

EntityId SharedWorld::resolve(uint32_t reference) const {
    const uint32_t place = reference & kPlace;
    if (reference & kLocal) return place;
    if (reference & kOriginal) return place >= 1 && place <= originalIds_.size() ? originalIds_[place - 1] : 0;
    if (!following()) {
        const auto it = ours_.find(place);
        return it == ours_.end() ? 0 : it->second.id;
    }
    const auto it = theirs_.find(place);
    return it == theirs_.end() ? 0 : it->second.id;
}

// Without the transform and the parent.
SharedWorld::json SharedWorld::describe(EntityData data) const {
    forEachReference(data, [&](EntityId& id) { id = reference(id); });
    json j = SceneJson::toJson(data, runtime_.root());
    for (const char* key : {"parent", "position", "rotation", "scale"}) j.erase(key);
    if (const auto m = j.find("material"); m != j.end()) {
        if (!m->contains("file")) {
            (*m)["file"] = "";
            if (!m->contains("tiling")) (*m)["tiling"] = 1.0f;
        }
        if (!m->contains("imported")) (*m)["imported"] = false;
    }
    if (const auto ui = j.find("ui"); ui != j.end() && ui->value("image", "x").empty()) ui->erase("image");
    if (const auto p = j.find("particles"); p != j.end() && p->value("texture", "x").empty()) p->erase("texture");
    return j;
}

SharedWorld::json SharedWorld::difference(const EntityData& before, const EntityData& now) const {
    // Only what differs has to be written down. Whether a material says that it is imported depends on the model.
    EntityData old, fresh;
    old.name = before.name, fresh.name = now.name;
    const bool look = before.get<MeshRenderer>() != now.get<MeshRenderer>() || before.get<Surface>() != now.get<Surface>();
    Components::forEach([&]<typename C>() {
        const bool related = look && (std::is_same_v<C, MeshRenderer> || std::is_same_v<C, Surface>);
        if (related || !(before.get<C>() == now.get<C>())) old.get<C>() = before.get<C>(), fresh.get<C>() = now.get<C>();
    });
    json a = describe(std::move(old)), b = describe(std::move(fresh)), out = json::object();
    for (auto& [key, value] : b.items()) if (const auto it = a.find(key); it == a.end() || *it != value) out[key] = value;
    for (auto& [key, value] : a.items()) if (!b.contains(key)) out[key] = nullptr;
    if (before.parent != now.parent) out["parent"] = reference(now.parent);
    return out;
}

// ---------------------------------------------------------------------------
// The server
// ---------------------------------------------------------------------------

void SharedWorld::joined(uint32_t player) {
    if (!runtime_.session_.server()) return;
    joiners_.push_back(player);
    pilots_[player];
}
void SharedWorld::left(uint32_t player) { pilots_.erase(player); }

void SharedWorld::sounds(EntityId e, float volume, uint32_t except) {
    if (guests()) told_.push_back({0, [=, this] { if (const uint32_t n = reference(e)) batch_ << Thing::Sound << n << volume << except; }});
}
void SharedWorld::silent(EntityId e, float fade) {
    if (guests()) told_.push_back({0, [=, this] { if (const uint32_t n = reference(e)) batch_ << Thing::Silent << n << fade; }});
}
void SharedWorld::burst(EntityId e, int count) {
    if (guests()) told_.push_back({0, [=, this] { if (const uint32_t n = reference(e)) batch_ << Thing::Burst << n << static_cast<int32_t>(count); }});
}
void SharedWorld::ground(EntityId e, json change, const std::string& folder) {
    if (following()) return;
    if (const auto it = change.find("file"); it != change.end()) {
        std::string file = files::toUtf8(files::toPath(files::normalized(files::toUtf8(files::toPath(folder) / files::toPath(it->get<std::string>())))).lexically_relative(runtime_.root()));
        std::replace(file.begin(), file.end(), '\\', '/');
        if (!safeFile(file)) return trouble("The others don't get heights from a file that does not belong to the game");
        *it = file;
    }
    shaped_.push_back({e, change.dump()});
    if (guests()) told_.push_back({0, [this, i = static_cast<uint32_t>(shaped_.size() - 1)] { writeShaped(i); }});
}
void SharedWorld::writeShaped(uint32_t index) {
    batch_ << Thing::Ground << index << reference(shaped_[index].entity) << shaped_[index].change;  // 0: it is gone, or not there for the others
}
void SharedWorld::sound(uint32_t id, const AudioSource& s, const std::optional<glm::vec3>& position) {
    if (!guests()) return;
    std::string file = files::toUtf8(std::filesystem::absolute(files::toPath(s.path)).lexically_normal().lexically_relative(runtime_.root()));
    std::replace(file.begin(), file.end(), '\\', '/');
    if (!safeFile(file)) return trouble("The others cannot hear " + s.path + ", which does not belong to the game");
    if (id) everywhere_.insert(id);
    told_.push_back({0, [=, this] {
        batch_ << Thing::File << id << file << s.group << s.volume << s.pitch << s.loop << s.fullDistance << s.range << position.has_value() << position.value_or(glm::vec3(0.0f));
    }});
}
void SharedWorld::soundStops(uint32_t id, float fade) {
    if (everywhere_.erase(id) && guests()) told_.push_back({0, [=, this] { batch_ << Thing::FileStops << id << fade; }});
}

bool SharedWorld::call(uint32_t to, EntityId e, size_t script, const std::string& function, json arguments) {
    translate(arguments, [this](uint32_t x) { return reference(x); });
    const std::string text = arguments.dump(-1, ' ', false, json::error_handler_t::replace);
    if (text.size() > network::kMessageBytes || script > 255) return false;
    const auto write = [=](Writer& w, uint32_t n) { w << n << static_cast<uint8_t>(script) << function << text; };
    if (following()) {
        const uint32_t n = reference(e);
        if (!n || waiting_ || !known_) return false;
        Writer w;
        w << Up::Call << epoch_;
        write(w, n);
        return runtime_.session_.sendState(0, false, w.bytes());
    }
    if (guests()) told_.push_back({to, [=, this] {
        if (const uint32_t n = reference(e)) {
            batch_ << Thing::Called;
            write(batch_, n);
        }
    }});
    return true;
}

void SharedWorld::call(EntityId e, Reader& r, uint32_t from) {
    const auto        script   = r.read<uint8_t>();
    const std::string function = r.text(200), text = r.text(network::kMessageBytes);
    if (!r.ok() || !e || !runtime_.scripts_ || !SceneJson::harmless(text)) return;
    json arguments = jsontext::parse<json>(text);
    translate(arguments, [this](uint32_t x) { return x & kLocal ? 0 : resolve(x); });
    runtime_.scripts_->called(e, script, function, arguments, from);
}

void SharedWorld::writeTold() {
    for (const Told& t : std::exchange(told_, {})) {
        if (t.to != to_) flush();
        to_ = t.to;
        t.write();
        if (batch_.bytes().size() > kBatch) flush();
    }
    flush();
    to_ = 0;
}

// To each owner, where the character was after the last step that has arrived here.
void SharedWorld::writeAnswers() {
    const Scene& scene = runtime_.scene_;
    for (const auto& [number, o] : ours_) {
        const entt::entity   e = scene.findById(o.id);
        const NetworkObject* n = e == entt::null ? nullptr : scene.find<NetworkObject>(e);
        const auto           p = n && n->owner && n->movement ? pilots_.find(n->owner) : pilots_.end();
        if (p == pilots_.end() || !p->second.done) continue;
        const auto at = runtime_.physics_->character(scene, e);
        if (!at) continue;
        const uint32_t ground = at->ground == entt::null ? 0 : reference(scene.id(at->ground));
        Writer         w;
        w << Kind::Answer << epoch_ << clock_ << number << p->second.done << at->position;
        exact(w, at->rotation) << at->state << ground;
        if (ground) w << glm::conjugate(at->groundRotation) * (at->position - at->groundPosition);
        runtime_.session_.sendState(n->owner, true, w.bytes());
    }
}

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
    const NetworkObject* found = e == entt::null ? nullptr : rules(e);
    if (!found) return;
    const NetworkObject& n        = *found;
    const EntityData     data     = scene.data(e);
    const auto           original = originalOf_.find(o.id);
    const uint32_t       place    = original == originalOf_.end() ? 0 : original->second;
    json                 about;
    if (place) about = difference(originals_[place - 1], data);
    else {
        const uint32_t  parent = reference(data.parent);
        const Transform at     = parent ? data.transform : WorldTransform(scene.world(e)).asTransform();
        about                  = describe(data);
        about["parent"]        = parent;
        about["position"]      = SceneJson::toJson(at.position);
        about["rotation"]      = SceneJson::toJson(at.rotation);
        about["scale"]         = SceneJson::toJson(at.scale);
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
    batch_ << Thing::Played << number << static_cast<uint8_t>(std::min<size_t>(layer, 255)) << static_cast<int32_t>(p.state) << p.clip << p.phase << p.fade << p.why;
}

void SharedWorld::writeMotion(Writer& w, uint32_t number, const Motion& m, int pace) {
    const auto count = static_cast<uint8_t>(std::min<size_t>(m.parameters.size(), 255));
    const bool scaled = m.scale != glm::vec3(1.0f);
    w << number << count << static_cast<uint8_t>((scaled ? 1 : 0) | pace << 1) << m.position << m.rotation;
    if (scaled) w << m.scale;
    for (size_t i = 0; i < count; ++i) w << m.parameters[i];
}

void SharedWorld::remember(Ours& o, entt::entity e) {
    const Scene&         scene = runtime_.scene_;
    const NetworkObject& n     = *rules(e);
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
        for (auto& [player, p] : pilots_) p = {};
        told_.clear();
        const Scene& scene = runtime_.scene_;
        for (const entt::entity e : scene.entities()) if (shared(e)) add(e);
        for (auto& [number, o] : ours_) remember(o, scene.findById(o.id));
        look_   = lookOf(scene.environment);
        lookAt_ = clock_;
        joiners_.push_back(0);  // everybody
    }
    for (const uint32_t player : std::exchange(joiners_, {})) {
        to_ = player;
        writeWorld();
        flush();  // on its own, as they may have to load it before they go on
        for (const auto& [number, o] : ours_) writeCreated(number);
        for (uint32_t i = 0; i < shaped_.size(); ++i) {
            writeShaped(i);
            if (batch_.bytes().size() > kBatch) flush();
        }
        batch_ << Thing::Look << lookOf(runtime_.scene_.environment).dump() << Thing::Complete;
        flush();
        to_ = 0;
    }
}

void SharedWorld::send(float deltaSeconds) {
    PROFILE("Sharing");
    if (!runtime_.session_.server()) return;
    const auto& players = runtime_.session_.players();
    abandon([&](uint32_t player) { return std::none_of(players.begin(), players.end(), [&](const network::Player& p) { return p.id == player; }); });
    if (fresh_) return;
    clock_ += deltaSeconds;
    if ((until_ -= deltaSeconds) > 1e-4f) return;
    until_ = std::max(until_ + kTick, 0.0f);

    const Scene& scene = runtime_.scene_;
    // The time of day goes on by itself for everybody, so only a jump is told.
    {
        const Environment& env = scene.environment;
        json now = lookOf(env), changes = json::object();
        const double onward = env.dayNight && env.dayLength > 0.0f ? (clock_ - lookAt_) * 24.0 / (static_cast<double>(env.dayLength) * 60.0) : 0.0;
        const double jump   = std::abs(std::remainder(static_cast<double>(env.time) - look_.value("time", 0.0) - onward, 24.0));
        for (const auto& [name, value] : now.items()) if (name != "time" && value != look_[name]) changes[name] = value;
        if (jump > 0.05 || !changes.empty()) {
            changes["time"] = env.time;
            batch_ << Thing::Look << changes.dump();
            look_   = std::move(now);
            lookAt_ = clock_;
        }
    }
    for (auto& [number, o] : ours_) o.there = false;
    std::unordered_set<entt::entity> added;
    for (const entt::entity top : scene.registry().view<NetworkObject>()) {
        for (const entt::entity e : scene.subtree(top)) {
            const auto it = numbers_.find(scene.id(e));
            if (it == numbers_.end()) added.insert(e);
            else ours_.at(it->second).there = true;
        }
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

    // Everybody gets the movements of what is near them more often. Those without a character may look from anywhere.
    struct Viewer {
        uint32_t               player;
        std::vector<glm::vec3> at;
        Writer                 fast;
    };
    std::vector<Viewer> viewers;
    for (const network::Player& p : players) if (p.id != runtime_.session_.me()) viewers.push_back({p.id, {}, {}});
    for (const auto& [number, o] : ours_) {
        const entt::entity e = scene.findById(o.id);
        if (const NetworkObject& n = *rules(e); n.owner && scene.has<PlayerController>(e)) for (Viewer& v : viewers) if (v.player == n.owner) v.at.push_back(scene.world(e).position);
    }
    ++ticks_;
    const auto sendFast = [&](Viewer& v) {
        if (v.fast.bytes().empty()) return;
        Writer w;
        w << Kind::Motion << epoch_ << clock_;
        w.append(v.fast.bytes());
        runtime_.session_.sendState(v.player, true, w.bytes());
        v.fast.clear();
    };
    for (auto& [number, o] : ours_) {
        const entt::entity   e = scene.findById(o.id);
        const NetworkObject& n = *rules(e);
        // The transform goes its own way.
        o.data.transform = scene.transform(e);
        if (!scene.matches(e, o.data)) {
            EntityData now = scene.data(e);
            const json j   = difference(o.data, now);
            o.data         = std::move(now);
            if (j.contains("network")) o.settle = kSettle;  // whoever has moved it until now may have it somewhere else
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
                    const glm::vec3 at = scene.world(e).position;
                    for (Viewer& v : viewers) {
                        float away = v.at.empty() ? 0.0f : 1e30f;
                        for (const glm::vec3& p : v.at) away = std::min(away, glm::distance(p, at));
                        const int pace = away <= kNear ? 1 : away <= kMiddle ? 2 : 4;
                        if ((ticks_ + number) % static_cast<uint32_t>(pace)) continue;  // not all of them with the same tick
                        writeMotion(v.fast, number, o.motion, pace);
                        if (v.fast.bytes().size() > kFastBytes) sendFast(v);
                    }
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
    for (Viewer& v : viewers) sendFast(v);
    flush();
    writeTold();
    writeAnswers();
}

// ---------------------------------------------------------------------------
// The others
// ---------------------------------------------------------------------------

void SharedWorld::received(uint32_t from, std::string state) {
    if (from && runtime_.session_.server()) {
        Reader     r(state.data(), state.size());
        const auto up = r.read<uint8_t>();
        if (r.ok() && up == static_cast<uint8_t>(Up::Commands)) return readCommands(from, r);
        if (!r.ok() || up != static_cast<uint8_t>(Up::Call)) return runtime_.session_.remove(from, true);
        const auto epoch = r.read<uint32_t>(), what = r.read<uint32_t>();
        if (r.ok() && epoch == epoch_) call(resolve(what & ~kLocal), r, from);
        return;
    }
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
    if (!r.ok() || !std::isfinite(time) || kind > static_cast<uint8_t>(Kind::Answer)) return giveUp("The connection was ended, because of a message that makes no sense");
    if (kind != static_cast<uint8_t>(Kind::Things) && (epoch != epoch_ || !known_)) return;  // of another scene
    if (kind == static_cast<uint8_t>(Kind::Answer)) return readAnswer(r);
    // The clock of the server, without the jitter of the network.
    const double error = time - clock_;
    if (!synced_ || std::abs(error) > 0.5) clock_ = time, synced_ = true;
    else clock_ += error * 0.1;
    if (kind == static_cast<uint8_t>(Kind::Motion)) {
        while (r.ok() && !r.finished()) readMotion(r, time, true);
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
                if (r.ok() && e != entt::null && SceneJson::harmless(text)) change(e, jsontext::parse<json>(text));
                break;
            }
            case Thing::Called: {
                const auto what = r.read<uint32_t>();
                call(resolve(what & ~kLocal), r, 0);
                break;
            }
            case Thing::Sound: case Thing::Silent: case Thing::Burst: {
                const auto         number = r.read<uint32_t>();
                const entt::entity e      = runtime_.scene_.findById(resolve(number & ~kLocal));
                const float        amount = static_cast<Thing>(thing) == Thing::Burst ? static_cast<float>(r.read<int32_t>()) : r.read<float>();
                const uint32_t     except = static_cast<Thing>(thing) == Thing::Sound ? r.read<uint32_t>() : 0;
                if (!r.ok() || e == entt::null || !std::isfinite(amount) || (except && except == me_)) break;
                if (static_cast<Thing>(thing) == Thing::Burst) runtime_.particles_.burst(runtime_.scene_, e, static_cast<int>(std::clamp(amount, 0.0f, 10000.0f)));
                else if (static_cast<Thing>(thing) == Thing::Silent) runtime_.audio_->stop(runtime_.scene_.id(e), std::clamp(amount, 0.0f, 60.0f));
                else runtime_.audio_->play(runtime_.scene_, e, std::clamp(amount, 0.0f, 10.0f));
                break;
            }
            case Thing::Ground: {
                const auto         index  = r.read<uint32_t>();
                const auto         number = r.read<uint32_t>();
                const std::string  text   = r.text(network::kStateBytes);
                const entt::entity e      = runtime_.scene_.findById(resolve(number));
                if (!r.ok() || index < shapedHere_) break;  // one that came while joining, and again with all of them
                shapedHere_ = index + 1;
                if (e == entt::null || !runtime_.scene_.has<Terrain>(e) || !SceneJson::harmless(text)) break;
                const json change = jsontext::parse<json>(text);
                if (change.contains("file") && (!change["file"].is_string() || !safeFile(change["file"].get<std::string>()))) break;
                try {
                    runtime_.game().entity(runtime_.scene_.id(e)).shapeGround(text, files::toUtf8(runtime_.root()));
                } catch (const std::exception& x) {
                    trouble(std::string("The ground could not be changed like at the server: ") + x.what());
                }
                break;
            }
            case Thing::Look: {
                const std::string text = r.text(network::kStateBytes);
                if (!r.ok() || !SceneJson::harmless(text)) break;
                const json all = jsontext::parse<json>(text);
                json       known = json::object();
                if (all.is_object()) for (const char* name : SceneJson::lookOf()) if (all.contains(name)) known[name] = all[name];
                std::string warning;
                try {
                    SceneJson::read(known, runtime_.scene_.environment, {}, warning);
                } catch (const std::exception& x) {
                    trouble(std::string("The environment could not be changed like at the server: ") + x.what());
                }
                break;
            }
            case Thing::File: readSound(r); break;
            case Thing::FileStops: {
                const auto  id   = r.read<uint32_t>();
                const float fade = r.read<float>();
                const auto  it   = sounds_.find(id);
                if (!r.ok() || it == sounds_.end() || !std::isfinite(fade)) break;
                runtime_.audio_->stopSound(it->second, std::clamp(fade, 0.0f, 60.0f));
                sounds_.erase(it);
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
                p.why   = static_cast<animation::Played::Why>(std::min<uint8_t>(r.read<uint8_t>(), 2));
                const entt::entity e = runtime_.scene_.findById(resolve(number & kPlace));
                if (r.ok() && e != entt::null && std::isfinite(p.phase) && std::isfinite(p.fade)) animation::follow(runtime_.scene_, e, layer, p);
                break;
            }
            case Thing::Values: {
                const auto        number = r.read<uint32_t>();
                const std::string text   = r.text(network::kStateBytes);
                const EntityId    id     = resolve(number & kPlace);
                if (!r.ok() || !id || !runtime_.scripts_ || !SceneJson::harmless(text)) break;
                json values = jsontext::parse<json>(text);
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
    shapedHere_            = 0;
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

bool SharedWorld::safeFile(const std::string& relative) const {
    const std::filesystem::path root = runtime_.root(), p = files::toPath(relative);
    const auto                  inside = files::toPath(files::normalized(files::toUtf8(root / p))).lexically_relative(root);
    return !relative.empty() && !p.is_absolute() && !p.has_root_path() && !inside.empty() && *inside.begin() != "..";
}

void SharedWorld::readSound(Reader& r) {
    const auto  id = r.read<uint32_t>();
    AudioSource s;
    const std::string file = r.text(2000);
    s.group        = r.text(200);
    s.volume       = r.read<float>();
    s.pitch        = r.read<float>();
    s.loop         = r.read<bool>();
    s.fullDistance = r.read<float>();
    s.range        = r.read<float>();
    const bool      placed   = r.read<bool>();
    const glm::vec3 position = readVector(r);
    for (const float f : {s.volume, s.pitch, s.fullDistance, s.range}) if (!std::isfinite(f)) return;
    if (!r.ok() || !finite(position) || !safeFile(file)) return;
    s.volume       = std::clamp(s.volume, 0.0f, 10.0f);
    s.pitch        = std::clamp(s.pitch, 0.05f, 20.0f);
    s.fullDistance = std::clamp(s.fullDistance, 0.0f, 1e6f);
    s.range        = std::clamp(s.range, 0.0f, 1e6f);
    s.path         = files::normalized(files::toUtf8(runtime_.root() / files::toPath(file)));
    std::error_code ec;
    if (!std::filesystem::exists(files::toPath(s.path), ec)) return;
    if (sounds_.size() > 1000) sounds_.clear();
    if (const uint32_t here = runtime_.audio_->play(s, placed ? std::optional(position) : std::nullopt); here && id) sounds_[id] = here;
}

void SharedWorld::checkFiles(json entity) const {
    json scene = {{"entities", json::array({std::move(entity)})}};
    SceneJson::forEachFile(scene, [&](SceneJson::FileUse, json& path, json&) {
        if (!safeFile(path.get<std::string>())) throw std::runtime_error("it wants a file that does not belong to the game");
    });
}

void SharedWorld::follow(entt::entity e, bool remote) {
    Scene&               scene    = runtime_.scene_;
    auto&                registry = scene.registry();
    const NetworkObject* n        = scene.find<NetworkObject>(e);
    const entt::entity   parent   = scene.parent(e);
    // The character of this player; not if something else moves it.
    const bool mine = remote && n && n->owner && n->owner == me_ && n->movement && scene.has<PlayerController>(e) && !scene.has<Navigator>(e) && (parent == entt::null || moverOf(scene, parent) == entt::null);
    const RemoteEntity* before = scene.find<RemoteEntity>(e);
    if (bool(before) == remote && (!before || before->mine == mine)) return;
    const bool same = bool(before) == remote;
    if (remote) registry.emplace_or_replace<RemoteEntity>(e, mine);
    else registry.remove<RemoteEntity>(e);
    if (const auto it = numbers_.find(scene.id(e)); it != numbers_.end()) if (const auto t = theirs_.find(it->second); t != theirs_.end()) {
        t->second.samples.clear();
        t->second.past.clear();
        t->second.moving = false;
    }
    runtime_.physics_->refresh(scene, e);
    if (!same && runtime_.scripts_) runtime_.scripts_->remoteChanged(scene.id(e));
}

entt::entity SharedWorld::make(EntityData d, EntityId parent) {
    Scene&         scene     = runtime_.scene_;
    const EntityId selection = scene.selectedId();
    d.id     = 0;
    d.parent = 0;
    const entt::entity e = scene.add(std::move(d));
    if (const entt::entity p = parent ? scene.findById(parent) : entt::entity{entt::null}; p != entt::null) {
        const BoneAttachment* bone = scene.find<BoneAttachment>(e);
        const auto            kept = bone ? std::optional(*bone) : std::nullopt;
        scene.setParent(e, p, entt::null, false);
        if (kept) scene.registry().emplace_or_replace<BoneAttachment>(e, *kept);
    }
    scene.selected = selection ? scene.findById(selection) : entt::entity{entt::null};
    return e;
}

// One of the scene's own that has been removed here before the connection.
entt::entity SharedWorld::makeAgain(size_t original) {
    // What is beneath it comes on its own.
    EntityData     d      = originals_[original];
    const EntityId parent = d.parent ? originalIds_[originalOf_.at(d.parent) - 1] : 0;
    forEachReference(d, [&](EntityId& id) {
        const auto it = originalOf_.find(id);
        id            = it == originalOf_.end() ? 0 : originalIds_[it->second - 1];
    });
    const entt::entity e    = make(std::move(d), parent);
    originalIds_[original]  = runtime_.scene_.id(e);
    return e;
}

void SharedWorld::readCreated(Reader& r) {
    const auto        number = r.read<uint32_t>();
    const auto        place  = r.read<uint32_t>();
    const std::string text   = r.text(network::kStateBytes);
    if (!r.ok() || !number || number > kPlace || theirs_.contains(number) || !SceneJson::harmless(text)) return;
    Scene& scene = runtime_.scene_;
    json   about = jsontext::parse<json>(text);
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
        theirs_[number]   = {id};
        numbers_[id]      = number;
        if (about.is_object() && !about.empty()) change(e, about);
        else follow(e, true);
        return;
    }
    if (!about.is_object()) return;
    std::string warning;
    try {
        checkFiles(about);
        EntityData d;
        const auto above = about.value("parent", 0u);
        about.erase("parent");
        SceneJson::read(about, d, runtime_.root(), warning);
        forEachReference(d, [&](EntityId& x) { x = x & kLocal ? 0 : resolve(x); });
        const entt::entity e  = make(std::move(d), above & kLocal ? 0 : resolve(above));
        const EntityId     id = scene.id(e);
        scene.registry().emplace<RemoteEntity>(e);
        theirs_[number] = {id, true};
        numbers_[id]    = number;
        follow(e, true);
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
        scene.setData(e, d);
        follow(e, true);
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

void SharedWorld::readMotion(Reader& r, double time, bool more) {
    const auto         number = r.read<uint32_t>();
    const auto         count  = r.read<uint8_t>();
    const auto         how    = r.read<uint8_t>();
    const bool         scaled = how & 1;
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
    const bool mine = !scene.remote(e);
    if (!parameters.empty()) animation::setParameters(scene, e, parameters, !mine);
    if (const glm::vec3 size = glm::max(scale, glm::vec3(kMinChildScale)); scene.transform(e).scale != size) {
        scene.transform(e).scale = size;
        runtime_.physics_->refresh(scene, e);
        runtime_.navigators_->sceneChanged();
    }
    if (mine) return;
    if (more) t.pace = std::clamp(how >> 1, 1, 4);
    const Sample now{time, position, rotation};
    if (t.samples.empty()) place(e, now, false);
    else if (time - t.samples.back().time > kGap * t.pace) {
        Sample still = t.samples.back();
        still.time   = time - static_cast<double>(kTick) * t.pace;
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
    if (!smooth && glm::distance(now.position, at.position) < 1e-4f && std::abs(glm::dot(WorldTransform(now).rotation, at.rotation)) > 0.9999995f) return;
    now                   = WorldTransform(at.position, at.rotation, scale).asTransform();
    now.scale             = scale;  // no drift
    runtime_.physics_->moved(scene, e, smooth);
    if (moverOf(scene, e) == entt::null) runtime_.navigators_->sceneChanged();
}

void SharedWorld::readAnswer(Reader& r) {
    const auto     number = r.read<uint32_t>(), done = r.read<uint32_t>();
    CharacterPlace at;
    at.position       = readVector(r);
    const bool  good  = readExact(r, at.rotation) && read(r, at.state);
    const auto  below = r.read<uint32_t>();
    const glm::vec3 on = below ? readVector(r) : glm::vec3(0.0f);
    const auto  it    = theirs_.find(number);
    if (!good || !r.finished() || !finite(at.position) || !finite(on) || it == theirs_.end()) return;
    Scene&             scene = runtime_.scene_;
    const entt::entity e     = scene.findById(it->second.id);
    auto&              past  = it->second.past;
    if (e == entt::null || scene.remote(e)) return;
    while (!past.empty() && past.front().number < done) past.pop_front();
    if (past.empty() || past.front().number != done) return;
    CharacterPlace& then = past.front().after;
    // What moves is somewhere else here, as it is shown late. The character has to be in the same place on it.
    if (const entt::entity ground = below ? scene.findById(resolve(below & ~kLocal)) : entt::entity{entt::null}; ground != entt::null && ground == then.ground) {
        at.position       = then.groundPosition + then.groundRotation * on;
        at.ground         = ground;
        at.groundPosition = then.groundPosition;
        at.groundRotation = then.groundRotation;
    }
    if (glm::distance(at.position, then.position) < 0.01f && glm::distance(at.state.velocity, then.state.velocity) < 0.1f && at.state.crouching == then.state.crouching &&
        std::abs(glm::dot(at.rotation, then.rotation)) > 0.9999f) return;
    std::vector<CharacterStep> again;
    for (size_t i = 1; i < past.size(); ++i) again.push_back(past[i].step);
    const auto places = runtime_.physics_->correct(scene, e, at, again);
    then              = at;
    for (size_t i = 0; i < places.size(); ++i) {
        CharacterPlace& after = past[i + 1].after;
        const CharacterPlace was = std::exchange(after, places[i]);
        // What it stands on was not where it is now.
        if (was.ground == after.ground) after.groundPosition = was.groundPosition, after.groundRotation = was.groundRotation;
    }
    ++corrections_;
}

void SharedWorld::receive(float deltaSeconds) {
    if (runtime_.session_.server()) commit();
    if (runtime_.session_.server() || following()) markOwners();
    if (!following()) return;
    while (!waiting_ && !later_.empty() && following()) {
        const std::string state = std::move(later_.front());
        later_.erase(later_.begin());
        handle(state);
    }
    if (!following() || waiting_) return;
    clock_ += deltaSeconds;
    for (auto& [number, t] : theirs_) {
        if (!t.moving) continue;
        const entt::entity e = runtime_.scene_.findById(t.id);
        if (e == entt::null) {
            t.moving = false;
            continue;
        }
        // What comes less often has to be shown a little later, or it would stand between two samples. Its time never jumps because of that.
        const float  wanted = kTick * static_cast<float>(t.pace - 1);
        t.delay             = t.delay < wanted ? std::min(t.delay + 0.5f * deltaSeconds, wanted) : std::max(t.delay - 0.25f * deltaSeconds, wanted);
        const double shown  = clock_ - kDelay - t.delay;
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
