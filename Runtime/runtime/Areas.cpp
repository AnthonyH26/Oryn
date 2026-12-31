#include "runtime/Areas.h"

#include "assets/Files.h"
#include "audio/SoundLibrary.h"
#include "core/Profile.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"
#include "runtime/Runtime.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <mutex>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

constexpr float  kInside = 10.0f;               // metres: this nearest, an area has to be there at once
constexpr size_t kBytesPerFrame = 24u << 20;    // that new files may have, so that copying them to the GPU doesn't show

}  // namespace

// ---------------------------------------------------------------------------
// Reading files
// ---------------------------------------------------------------------------

struct AssetLoader::State {
    struct Done {
        Key                   key;
        std::function<size_t()> finish;  // puts it into its library, and returns its size
    };
    std::mutex                                                mutex;
    std::condition_variable                                   wake;
    std::deque<std::pair<Key, std::function<std::function<size_t()>()>>> todo;
    std::deque<Done>                                          done;
    std::set<Key>                                             under;  // way: asked for, and not collected yet
    std::vector<std::thread>                                  threads;
    bool                                                      stop = false;

    void work() {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        std::unique_lock lock(mutex);
        while (true) {
            wake.wait(lock, [&] { return stop || !todo.empty(); });
            if (stop) return;
            auto [key, read] = std::move(todo.front());
            todo.pop_front();
            lock.unlock();
            std::function<size_t()> finish;
            try {
                finish = read();
            } catch (const std::exception&) {
                // It is reported when the entity needs it.
            }
            lock.lock();
            done.push_back({std::move(key), std::move(finish)});
        }
    }
};

AssetLoader::AssetLoader(int threads) : state_(std::make_unique<State>()) {
    if (threads <= 0) threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 4, 1, 4);
    for (int i = 0; i < threads; ++i) state_->threads.emplace_back([s = state_.get()] { s->work(); });
}

AssetLoader::~AssetLoader() {
    {
        const std::lock_guard lock(state_->mutex);
        state_->stop = true;
    }
    state_->wake.notify_all();
    for (std::thread& t : state_->threads) t.join();
}

std::set<AssetLoader::Key> AssetLoader::request(const assets::Files& files) {
    std::set<Key> missing;
    const auto    ask = [&](Key key, std::function<std::function<size_t()>()> read) {
        missing.insert(key);
        add(std::move(key), std::move(read));
    };
    for (const std::string& p : files.models) if (!MeshLibrary::loaded(p)) ask("m" + p, [p] { return MeshLibrary::read(p); });
    for (const auto& [p, srgb] : files.textures) if (!TextureLibrary::loaded(p, srgb)) ask((srgb ? "c" : "d") + p, [p, srgb] { return TextureLibrary::read(p, srgb); });
    for (const std::string& p : files.sounds) if (!SoundLibrary::loaded(p)) ask("s" + p, [p] { return SoundLibrary::read(p); });
    for (const std::string& p : files.clips) if (!MeshLibrary::clipsLoaded(p)) ask("a" + p, [p] { return MeshLibrary::readClipFile(p); });
    return missing;
}

void AssetLoader::add(Key key, std::function<std::function<size_t()>()> read) {
    {
        const std::lock_guard lock(state_->mutex);
        if (state_->under.insert(key).second) state_->todo.emplace_back(std::move(key), std::move(read));
    }
    state_->wake.notify_one();
}

std::vector<AssetLoader::Key> AssetLoader::collect(size_t mostBytes) {
    std::vector<Key> keys;
    size_t           bytes = 0;
    while (bytes < mostBytes) {
        State::Done d;
        {
            const std::lock_guard lock(state_->mutex);
            if (state_->done.empty()) break;
            d = std::move(state_->done.front());
            state_->done.pop_front();
            state_->under.erase(d.key);
        }
        if (d.finish) bytes += d.finish();
        keys.push_back(std::move(d.key));
    }
    return keys;
}

// ---------------------------------------------------------------------------
// Areas
// ---------------------------------------------------------------------------

Areas::Areas(Runtime& runtime) : runtime_(runtime) {}

const EntityData* Areas::find(EntityId id) const {
    const auto it = away_.find(id);
    return it == away_.end() ? nullptr : &entries_.at(it->second.first).contents[it->second.second];
}

bool Areas::loaded(EntityId area) const {
    const auto it = entries_.find(area);
    return it == entries_.end() || !it->second.away;
}

std::set<EntityId> Areas::there() const {
    std::set<EntityId> ids;
    for (const auto& [id, e] : entries_) if (!e.away) ids.insert(id);
    return ids;
}

std::vector<Areas::Info> Areas::list() const {
    std::vector<Info> all;
    for (const auto& [id, e] : entries_) {
        const entt::entity at = runtime_.scene_.findById(id);
        all.push_back({id, !e.away, e.away && e.requested, e.away ? e.contents.size() : at == entt::null ? 0 : runtime_.scene_.subtree(at).size() - 1});
    }
    return all;
}

SceneState Areas::whole() const {
    SceneState now = runtime_.scene_.state();
    if (away_.empty()) return now;
    SceneState all;
    all.environment = std::move(now.environment);
    all.entities.reserve(now.entities.size() + away_.size());
    const std::function<void(EntityData)> add = [&](EntityData e) {
        const auto it = entries_.find(e.id);
        all.entities.push_back(std::move(e));
        if (it != entries_.end() && it->second.away) for (const EntityData& inside : it->second.contents) add(inside);
    };
    for (EntityData& e : now.entities) add(std::move(e));
    return all;
}

void Areas::measure(entt::entity e, Entry& entry) const {
    const Scene& scene = runtime_.scene_;
    entry.box = {};
    entry.movers.clear();
    entry.always = false;
    for (entt::entity x = scene.parent(e); x != entt::null; x = scene.parent(x)) entry.always |= runtime_.shared_ && scene.has<NetworkObject>(x);
    for (const entt::entity x : scene.subtree(e)) {
        const WorldTransform at = scene.world(x);
        // Models are scaled so that their longest side is 1.
        glm::vec3 half(scene.has<MeshRenderer>(x) || scene.has<RigidBody>(x) ? glm::length(at.scale) * 0.5f : 0.0f);
        if (const Terrain* land = scene.find<Terrain>(x)) half = glm::vec3(land->ground->size() * 0.5f * std::max(at.scale.x, at.scale.z));
        entry.box.min = glm::min(entry.box.min, at.position - half);
        entry.box.max = glm::max(entry.box.max, at.position + half);
        const RigidBody* body = scene.find<RigidBody>(x);
        if ((body && body->type == RigidBody::Type::Dynamic) || scene.has<Navigator>(x)) entry.movers.push_back(scene.id(x));
        entry.always |= scene.has<PlayerController>(x) || (runtime_.shared_ && scene.has<NetworkObject>(x));
    }
}

std::vector<glm::vec3> Areas::viewers(bool starting) const {
    const Scene&           scene = runtime_.scene_;
    std::vector<glm::vec3> at;
    for (const entt::entity e : scene.registry().view<const PlayerController>()) at.push_back(scene.world(e).position);
    if (runtime_.session_.dedicated()) return at;
    if (!starting) at.push_back(runtime_.camera_.position());
    else if (at.empty()) {  // the camera of the game is not chosen yet
        for (const entt::entity e : scene.registry().view<const GameCamera>()) at.push_back(scene.world(e).position);
        if (at.empty()) at.push_back(runtime_.camera_.position());
    }
    return at;
}

void Areas::look() {
    const Scene& scene = runtime_.scene_;
    for (auto it = entries_.begin(); it != entries_.end();) {
        const entt::entity e = scene.findById(it->first);
        if (e == entt::null ? find(it->first) != nullptr : scene.has<Area>(e)) {
            ++it;
            continue;
        }
        if (it->second.away && e != entt::null) {  // it is none any more: everything stays
            bringBack(it->first, it->second);
        }
        const std::vector<EntityData> gone = std::move(it->second.contents);
        for (const EntityData& d : gone) away_.erase(d.id);
        it = entries_.erase(it);
        if (runtime_.scripts_) for (const EntityData& d : gone) if (d.get<Scripts>() && scene.findById(d.id) == entt::null) runtime_.scripts_->changed(d.id);
    }
    for (const entt::entity e : scene.registry().view<const Area>()) {
        const auto [it, isNew] = entries_.try_emplace(scene.id(e));
        if (isNew) measure(e, it->second);
    }
}

void Areas::start(const std::set<EntityId>* there) {
    Scene& scene = runtime_.scene_;
    entries_.clear();
    away_.clear();
    running_ = false;
    loader_.reset();
    look();
    if (entries_.empty()) return;
    const EntityId               selected = scene.selectedId();
    const std::vector<glm::vec3> eyes     = viewers(true);
    // From the outside in: what is in an area that is away doesn't need a place of its own.
    std::vector<EntityId> order;
    for (const entt::entity e : scene.entities()) if (scene.has<Area>(e)) order.push_back(scene.id(e));
    std::vector<EntityId> back;
    for (const EntityId id : order) {
        const entt::entity e = scene.findById(id);
        if (e == entt::null) continue;
        Entry& entry = entries_.at(id);
        const float limit = scene.find<Area>(e)->distance;
        const bool  nearest  = entry.always || (there ? there->count(id) > 0 : std::any_of(eyes.begin(), eyes.end(), [&](const glm::vec3& p) { return entry.box.distance(p) <= limit; }));
        putAway(e, entry);
        if (nearest) bringBack(id, entry);  // its files may not be loaded yet
    }
    scene.selected = selected ? scene.findById(selected) : entt::entity{entt::null};
    running_       = true;
}

void Areas::putAway(entt::entity e, Entry& entry) {
    Scene&         scene = runtime_.scene_;
    const EntityId id    = scene.id(e);
    const auto     all   = scene.subtree(e);
    std::vector<entt::entity> children;
    entry.away      = true;
    entry.requested = false;
    entry.contents.clear();
    entry.contents.reserve(all.size() - 1);
    for (const entt::entity x : all.subspan(1)) {
        away_[scene.id(x)] = {id, entry.contents.size()};
        entry.contents.push_back(scene.data(x));
        if (scene.parent(x) == e) children.push_back(x);
    }
    if (entry.contents.empty()) entry.away = false;
    entry.motions.clear();
    if (running_) {
        for (const entt::entity x : all.subspan(1)) {
            const RigidBody* body = scene.find<RigidBody>(x);
            if (!body || body->type != RigidBody::Type::Dynamic) continue;
            const Motion m{scene.id(x), runtime_.physics_->velocity(scene, x), runtime_.physics_->angularVelocity(scene, x)};
            if (glm::length(m.velocity) > 0.05f || glm::length(m.angular) > 0.05f) entry.motions.push_back(m);
        }
        if (runtime_.scripts_) for (const EntityData& d : entry.contents) if (d.get<Scripts>()) runtime_.scripts_->away(d.id, true);
        for (const entt::entity x : children) if (const entt::entity carrier = runtime_.physics_->remove(scene, x); carrier != entt::null) runtime_.physics_->refresh(scene, carrier);
        runtime_.navigators_->sceneChanged();
    }
    scene.removeChildren(e);
    if (running_ && std::ranges::none_of(entries_, [](const auto& x) { return x.second.requested; })) runtime_.physics_->forgetShapes();
    if (running_ && runtime_.freeUnused) free(assets::wanted(entry.contents));
}

void Areas::bringBack(EntityId id, Entry& entry) {
    Scene&                  scene    = runtime_.scene_;
    const entt::entity      e        = scene.findById(id);
    std::vector<EntityData> contents = std::move(entry.contents);
    std::string             warning;
    assets::resolve(contents, warning);  // at once if they are there
    for (const EntityData& d : contents) away_.erase(d.id);
    entry.contents.clear();
    entry.files     = {};
    entry.pending.clear();
    entry.away      = false;
    entry.requested = false;
    const entt::entity selected = scene.selected;
    scene.addChildren(e, contents);
    scene.selected = selected;
    if (!warning.empty()) runtime_.game_.log(warning);
    if (!running_) return;
    runtime_.physics_->refresh(scene, e);
    for (const Motion& m : std::exchange(entry.motions, {})) {
        const entt::entity x = scene.findById(m.id);
        runtime_.physics_->setVelocity(scene, x, m.velocity);
        runtime_.physics_->setAngularVelocity(scene, x, m.angular);
    }
    runtime_.navigators_->sceneChanged();
    if (!runtime_.scripts_) return;
    // All are there before the first one starts.
    for (const EntityData& d : contents) if (d.get<Scripts>()) runtime_.scripts_->away(d.id, false);
    for (const EntityData& d : contents) if (d.get<Scripts>()) runtime_.scripts_->changed(d.id);
}

void Areas::update() {
    PROFILE("Areas");
    if (entries_.empty() && runtime_.scene_.registry().view<const Area>().empty()) return;
    Scene& scene = runtime_.scene_;
    look();
    if (loader_) {
        for (const AssetLoader::Key& key : loader_->collect(kBytesPerFrame)) {
            for (auto& [id, entry] : entries_) if (entry.pending.erase(key)) entry.settle = 3;
        }
    }
    const std::vector<glm::vec3> eyes = viewers(false);
    bool                         busy = false;  // one change per frame is enough
    std::vector<EntityId>        ids;
    for (const auto& [id, entry] : entries_) ids.push_back(id);
    for (const EntityId id : ids) {
        const auto         it = entries_.find(id);
        const entt::entity e  = it == entries_.end() ? entt::entity{entt::null} : scene.findById(id);
        if (e == entt::null) continue;
        Entry&      entry = it->second;
        const float limit = scene.find<Area>(e)->distance;
        float       nearest  = 1e30f;
        for (const glm::vec3& p : eyes) nearest = std::min(nearest, entry.box.distance(p));
        if (entry.away) {
            if (nearest <= std::min(kInside, limit)) {
                bringBack(id, entry);
                continue;
            }
            if (nearest > limit) {
                if (entry.requested && nearest > limit * 1.1f + 5.0f) {
                    const assets::Files files = std::exchange(entry.files, {});
                    entry.requested = false;
                    entry.pending.clear();
                    if (runtime_.freeUnused) free(files);
                }
                continue;
            }
            if (!entry.requested) {
                if (!loader_) loader_ = std::make_unique<AssetLoader>();
                entry.requested = true;
                entry.shaped    = false;
                entry.files     = assets::wanted(entry.contents);
                entry.pending   = loader_->request(entry.files);
                entry.settle    = entry.pending.empty() ? 0 : 3;
            }
            if (!entry.pending.empty()) continue;
            if (!std::exchange(entry.shaped, true)) makeShapes(e, entry);
            if (!entry.pending.empty() || busy || entry.settle-- > 0) continue;
            busy = true;
            bringBack(id, entry);
        } else if (!entry.always && !busy && nearest > limit * 1.1f + 5.0f) {
            // Not while something of it is still nearest, such as somebody who follows the player.
            const bool out = std::any_of(entry.movers.begin(), entry.movers.end(), [&](EntityId m) {
                const entt::entity x = scene.findById(m);
                if (x == entt::null) return false;
                const glm::vec3 p = scene.world(x).position;
                return std::any_of(eyes.begin(), eyes.end(), [&](const glm::vec3& eye) { return glm::distance(eye, p) <= limit; });
            });
            if (out) continue;
            measure(e, entry);  // scripts may have changed what is in it
            nearest = 1e30f;
            for (const glm::vec3& p : eyes) nearest = std::min(nearest, entry.box.distance(p));
            if (entry.always || nearest <= limit * 1.1f + 5.0f || scene.subtree(e).size() < 2) continue;
            busy = true;
            putAway(e, entry);
        }
    }
}

void Areas::makeShapes(entt::entity e, Entry& entry) {
    struct Place {
        WorldTransform at;
        bool           moving;
    };
    std::unordered_map<EntityId, Place> places{{runtime_.scene_.id(e), {runtime_.scene_.world(e), moverOf(runtime_.scene_, e) != entt::null}}};
    std::set<std::tuple<std::string, float, float, float, bool>> asked;
    std::string warning;
    for (EntityData& d : entry.contents) {
        const Place& parent = places.at(d.parent);
        const auto&  body   = d.get<RigidBody>();
        const Place  here{parent.at * WorldTransform(d.transform), parent.moving || (body && body->type == RigidBody::Type::Dynamic)};
        places.emplace(d.id, here);
        auto& mesh = d.get<MeshRenderer>();
        if (!body || !mesh || mesh->modelPath.empty() || d.get<Navigator>() || !MeshLibrary::loaded(mesh->modelPath)) continue;
        mesh->modelId = MeshLibrary::load(mesh->modelPath, warning);
        const bool moving = here.moving && body->type != RigidBody::Type::Trigger;
        if (!asked.emplace(mesh->modelPath, here.at.scale.x, here.at.scale.y, here.at.scale.z, moving).second) continue;
        auto make = runtime_.physics_->prepare(*mesh, *body, here.at.scale, moving || body->type == RigidBody::Type::Trigger);
        if (!make) continue;
        AssetLoader::Key key = "p" + std::to_string(++shapes_);
        entry.pending.insert(key);
        loader_->add(std::move(key), [this, make]() -> std::function<size_t()> {
            return [this, ready = make()]() -> size_t {
                ready(*runtime_.physics_);
                return 0;
            };
        });
    }
}

// Models and textures that nothing in the scene uses any more, and nothing that is about to come.
void Areas::free(const assets::Files& unused) {
    assets::Files soon;
    for (const auto& [id, entry] : entries_) if (entry.requested) soon.models.insert(entry.files.models.begin(), entry.files.models.end()), soon.textures.insert(entry.files.textures.begin(), entry.files.textures.end());
    std::set<std::string>                  models;
    std::set<std::pair<std::string, bool>> textures;
    std::set_difference(unused.models.begin(), unused.models.end(), soon.models.begin(), soon.models.end(), std::inserter(models, models.end()));
    std::set_difference(unused.textures.begin(), unused.textures.end(), soon.textures.begin(), soon.textures.end(), std::inserter(textures, textures.end()));
    std::set<std::string>                  paths;
    std::set<std::pair<std::string, bool>> maps;
    for (const std::string& p : models) paths.insert(files::normalized(p));
    for (const auto& [p, srgb] : textures) maps.insert({files::normalized(p), srgb});
    releaseAssets(runtime_.scene_, paths, maps);
}
