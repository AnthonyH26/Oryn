#include "runtime/Runtime.h"

#include "audio/SoundLibrary.h"
#include "render/MeshLibrary.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <set>
#include <unordered_set>
#include <utility>

namespace {

std::vector<std::function<void(oryn::Game&)>>& starters() {
    static std::vector<std::function<void(oryn::Game&)>> list;
    return list;
}

std::function<std::unique_ptr<ScriptRunner>(Runtime&)>& scriptMaker() {
    static std::function<std::unique_ptr<ScriptRunner>(Runtime&)> f;
    return f;
}

// New entities get selected, which a running game should not do to the user.
struct KeepSelection {
    Scene&   scene;
    EntityId id = scene.selectedId();
    ~KeepSelection() { scene.selected = id ? scene.findById(id) : entt::entity{entt::null}; }
};

}  // namespace

bool oryn::onGameStart(std::function<void(Game&)> f) {
    starters().push_back(std::move(f));
    return true;
}

const char* oryn::eventTypeName(Event::Type type) {
    static const char* const kNames[] = {"collisionBegin", "collisionEnd", "triggerEnter", "triggerExit", "created", "destroyed", "animation", "soundStart", "soundEnd", "log", "error"};
    return kNames[static_cast<int>(type)];
}

void releaseUnusedAssets(const Scene& scene) {
    std::set<int>         models, textures, sounds;
    std::set<std::string> clips;
    for (const auto [e, mesh] : scene.registry().view<const MeshRenderer>().each()) models.insert(mesh.modelId);
    for (const auto [e, surface] : scene.registry().view<const Surface>().each()) {
        for (const auto* map : {&surface.colorMap, &surface.normalMap, &surface.metallicRoughnessMap}) textures.insert(map->id);
    }
    for (const auto [e, animator] : scene.registry().view<const Animator>().each()) clips.insert(animator.clipFiles.begin(), animator.clipFiles.end());
    MeshLibrary::releaseUnused(models, std::move(textures), clips);
    for (const auto [e, source] : scene.registry().view<const AudioSource>().each()) sounds.insert(source.soundId);
    SoundLibrary::releaseUnused(sounds);
}

Runtime::Runtime(Scene& scene, Camera& camera, AudioOutput* output, const std::string& sceneFile)
    : scene_(scene), camera_(camera), output_(output), game_(*this), sceneFile_(sceneFile.empty() ? "" : files::normalized(sceneFile)) {
    begin();
}

void Runtime::begin() {
    physics_.emplace(scene_);
    audio_.emplace(output_);
    audio_->setSimulated(simulated_);
    animation::start(scene_);
    animate(0.0f);
    director_.start(scene_, camera_);
    for (const auto& f : starters()) f(game_);
    if (scriptMaker()) {
        scripts_ = scriptMaker()(*this);
        scripts_->start();
    }
    deliver();
}

// Between two frames, as game code asked for it. If the file cannot be read, the game goes on as it is.
void Runtime::changeScene() {
    const std::string path = std::exchange(nextScene_, "");
    SceneState        state;
    Camera            camera = camera_;
    std::string       message;
    if (!loadScene(path, state, camera, message)) {
        oryn::Event e;
        e.type = oryn::Event::Type::Error;
        e.text = "The scene " + files::fileName(path) + " could not be loaded: " + message;
        emit(std::move(e));
        return deliver();
    }
    scripts_.reset();  // before what its functions are registered with
    timers_.clear();
    updates_.clear();
    listeners_.clear();
    pending_.clear();
    scene_.load(std::move(state));
    camera_.target   = camera.target;
    camera_.yaw      = camera.yaw;
    camera_.pitch    = camera.pitch;
    camera_.distance = camera.distance;
    camera_.arm      = Camera{}.arm;
    director_        = {};
    sceneFile_       = path;
    ++sceneChanges_;
    if (freeUnused) releaseUnusedAssets(scene_);
    begin();
    if (!message.empty()) game_.log(message);
    updateView();
}

void Runtime::useScripts(std::function<std::unique_ptr<ScriptRunner>(Runtime&)> make) { scriptMaker() = std::move(make); }

Runtime::~Runtime() { camera_.arm = Camera{}.arm; }

void Runtime::updateView(float deltaSeconds) {
    CameraSurroundings around;
    around.clearance = [this](const glm::vec3& from, const glm::vec3& to, float radius) { return physics_->clearance(from, to, radius); };
    around.lowered   = [this](entt::entity e) { return physics_->lowered(scene_, e); };
    director_.update(scene_, deltaSeconds, camera_, around);
}

void Runtime::update(float deltaSeconds, const RawInput& input) {
    input_.update(scene_.environment.input, input);
    advance(deltaSeconds, {});
}

void Runtime::step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove) {
    constexpr float kStep = 1.0f / 60.0f;
    const int       steps = std::max(1, static_cast<int>(seconds / kStep + 0.5f));
    audio_->setSimulated(simulated_ = true);
    for (int i = 0; i < steps; ++i) {
        input_.update(scene_.environment.input, {}, actions);
        advance(kStep, worldMove);
    }
    audio_->setSimulated(simulated_ = false);
    input_.update(scene_.environment.input, {});  // let go
}

void Runtime::advance(float deltaSeconds, const std::optional<glm::vec2>& worldMove) {
    delta_ = deltaSeconds;
    time_ += deltaSeconds;

    // Cameras that the user turns, and the view that circles the player without a camera.
    if (mouseLook() || director_.active() == 0) {
        glm::vec2 look = input_.motion("Look") * 0.4f + input_.value("Look") * deltaSeconds * 400.0f;
        if (const entt::entity e = scene_.findById(director_.active()); director_.active() && e != entt::null) {
            const GameCamera& c = *scene_.find<GameCamera>(e);
            look *= c.sensitivity * glm::vec2(c.invertX ? -1.0f : 1.0f, c.invertY ? -1.0f : 1.0f);
        }
        if (look != glm::vec2(0.0f)) camera_.orbit(look.x, look.y);
    }
    runTimers();
    for (size_t i = 0; i < updates_.size(); ++i) updates_[i]();
    if (scripts_) scripts_->update(deltaSeconds);

    PlayerInput player;
    if (worldMove) player.move = {worldMove->x, 0.0f, worldMove->y};
    else {  // relative to where the camera looks
        const glm::vec2 move    = input_.value("Move");
        const glm::vec3 forward = camera_.flatForward();
        player.move             = forward * move.y + glm::vec3(-forward.z, 0.0f, forward.x) * move.x;
    }
    if (glm::length(player.move) > 1.0f) player.move = glm::normalize(player.move);
    player.jump   = input_.pressed("Jump");
    player.sprint = input_.held("Sprint");
    player.crouch = input_.held("Crouch");
    player.walk   = input_.held("Walk");
    physics_->update(scene_, deltaSeconds, player);

    auto nameOf = [&](EntityId id) {
        const entt::entity e = id ? scene_.findById(id) : entt::entity{entt::null};
        return e == entt::null ? std::string() : scene_.name(e);
    };
    for (const Contact& c : physics_->contacts()) {
        using T = oryn::Event::Type;
        oryn::Event e;
        e.type      = c.trigger ? (c.begins ? T::TriggerEnter : T::TriggerExit) : c.begins ? T::CollisionBegin : T::CollisionEnd;
        e.entity    = c.a;
        e.other     = c.b;
        e.name      = nameOf(c.a);
        e.otherName = nameOf(c.b);
        e.point     = c.point;
        e.normal    = c.normal;
        e.speed     = c.speed;
        emit(std::move(e));
    }
    animate(deltaSeconds);
    deliver();
    updateView(deltaSeconds);
    updateAudio(deltaSeconds);
    if (!nextScene_.empty()) changeScene();
}

void Runtime::updateAudio(float deltaSeconds) {
    audio_->update(scene_, camera_, deltaSeconds, [this](bool started, EntityId entity, const std::string& file) {
        oryn::Event e;
        e.type               = started ? oryn::Event::Type::SoundStart : oryn::Event::Type::SoundEnd;
        e.entity             = entity;
        e.text               = file;
        const entt::entity x = entity ? scene_.findById(entity) : entt::entity{entt::null};
        if (x != entt::null) e.name = scene_.name(x);
        emit(std::move(e));
    });
    deliver();
}

void Runtime::animate(float deltaSeconds) {
    animation::Context context;
    context.velocity = [this](entt::entity e) { return physics_->velocity(scene_, e); };
    context.input    = [this](const std::string& action) { return input_.value(action); };
    context.ground   = [this](const glm::vec3& from, float distance, entt::entity ignored) -> std::optional<float> {
        const auto hit = physics_->raycast(scene_, from, {0.0f, -1.0f, 0.0f}, distance, ignored);
        return hit ? std::optional<float>(hit->point.y) : std::nullopt;
    };
    context.grounded = [this](entt::entity e) { return physics_->grounded(scene_, e); };
    context.crouching = [this](entt::entity e) { return physics_->crouching(scene_, e); };
    context.carried  = [this](entt::entity e) { return physics_->carried(e); };
    context.push     = [this](entt::entity e, const glm::vec3& by, float turn) { physics_->push(e, by, turn); };
    std::vector<animation::Fired> fired;
    std::vector<entt::entity>     moved;
    animation::update(scene_, deltaSeconds, context, fired, &moved);
    // Root motion without a moving body takes along what only stands there: static bodies and triggers.
    if (!moved.empty()) {
        const std::unordered_set<entt::entity> movers(moved.begin(), moved.end());
        std::vector<entt::entity>              dragging;
        for (const entt::entity body : scene_.registry().view<RigidBody>()) {
            for (entt::entity e = body; e != entt::null; e = scene_.parent(e)) if (movers.count(e)) dragging.push_back(e);
        }
        std::sort(dragging.begin(), dragging.end());
        dragging.erase(std::unique(dragging.begin(), dragging.end()), dragging.end());
        for (const entt::entity e : dragging) physics_->moved(scene_, e);
    }
    for (animation::Fired& f : fired) {
        oryn::Event e;
        e.type   = oryn::Event::Type::Animation;
        e.entity = scene_.id(f.entity);
        e.name   = scene_.name(f.entity);
        e.text   = std::move(f.event);
        emit(std::move(e));
    }
}

void Runtime::runTimers() {
    const double kTolerance = 1e-5;  // time is a sum of many small steps
    // Those that are due now, in order; not those that they start.
    std::vector<std::pair<double, oryn::TimerId>> due;
    for (const Timer& t : timers_) if (t.due <= time_ + kTolerance) due.emplace_back(t.due, t.id);
    std::sort(due.begin(), due.end());
    for (const auto& [when, id] : due) {
        const auto it = std::find_if(timers_.begin(), timers_.end(), [&](const Timer& t) { return t.id == id; });
        if (it == timers_.end()) continue;  // cancelled by another one
        const std::function<void()> f = it->f;
        if (it->interval > 0.0f) it->due = std::max(it->due + it->interval, time_ - it->interval);  // don't pile up
        else timers_.erase(it);
        f();
    }
}

void Runtime::emit(oryn::Event event) {
    event.time = static_cast<float>(time_);
    pending_.push_back(std::move(event));
}

void Runtime::deliver() {
    // Listeners may cause further events, but not forever.
    for (int round = 0; round < 8 && !pending_.empty(); ++round) {
        std::vector<oryn::Event> now;
        now.swap(pending_);
        for (const oryn::Event& e : now) {
            using T = oryn::Event::Type;
            if (e.type == T::CollisionBegin && e.speed > 0.4f) {  // not what only trembles; harder hits are louder
                const float volume = std::clamp(e.speed / 6.0f, 0.1f, 1.0f);
                audio_->happened(scene_, e.entity, AudioSource::Start::Collision, "", volume);
                audio_->happened(scene_, e.other, AudioSource::Start::Collision, "", volume);
            }
            if (e.type == T::TriggerEnter) audio_->happened(scene_, e.entity, AudioSource::Start::Enter, "", 1.0f);
            if (e.type == T::Animation) audio_->happened(scene_, e.entity, AudioSource::Start::Animation, e.text, 1.0f);
            if (scripts_) scripts_->event(e);
            for (size_t i = 0; i < listeners_.size(); ++i) {
                const Listener& l = listeners_[i];
                if (l.type == e.type && (l.entity == 0 || l.entity == e.entity || l.entity == e.other)) l.f(e);
            }
        }
        eventCount_ += now.size();
        const size_t keep = std::min(now.size(), kMaxEvents);
        events_.insert(events_.end(), std::make_move_iterator(now.end() - static_cast<std::ptrdiff_t>(keep)), std::make_move_iterator(now.end()));
        while (events_.size() > kMaxEvents) events_.pop_front();
    }
}

void Runtime::added(entt::entity e) {
    physics_->refresh(scene_, e);
    for (const entt::entity x : scene_.subtree(e)) {
        oryn::Event event;
        event.type   = oryn::Event::Type::Created;
        event.entity = scene_.id(x);
        event.name   = scene_.name(x);
        emit(std::move(event));
    }
}

void Runtime::changed(entt::entity e) {
    physics_->refresh(scene_, e);
    if (scripts_) scripts_->changed(scene_.id(e));
}

void Runtime::destroy(entt::entity e) {
    const entt::entity carrier = physics_->remove(scene_, e);
    for (const entt::entity x : scene_.subtree(e)) {
        oryn::Event event;
        event.type   = oryn::Event::Type::Destroyed;
        event.entity = scene_.id(x);
        event.name   = scene_.name(x);
        emit(std::move(event));
    }
    scene_.remove(e);
    if (carrier != entt::null) physics_->refresh(scene_, carrier);
}

// ---------------------------------------------------------------------------
// The game API
// ---------------------------------------------------------------------------

namespace oryn {

namespace {
glm::quat unit(const glm::quat& q) {
    const float length = glm::length(q);
    return length > 1e-6f ? q / length : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}
}  // namespace

// Defines `scene` and `e`, or returns the given default if the entity is gone.
#define ORYN_ENTITY(...)                                   \
    if (!runtime_) return __VA_ARGS__;                     \
    [[maybe_unused]] Scene& scene = runtime_->scene_;      \
    const entt::entity      e     = scene.findById(id_);   \
    if (e == entt::null) return __VA_ARGS__

bool Entity::exists() const { return runtime_ && runtime_->scene_.findById(id_) != entt::null; }

std::string Entity::name() const {
    ORYN_ENTITY({});
    return scene.name(e);
}
void Entity::setName(const std::string& name) {
    ORYN_ENTITY();
    scene.name(e) = name;
}
glm::vec3 Entity::position() const {
    ORYN_ENTITY(glm::vec3(0.0f));
    return scene.world(e).position;
}
glm::quat Entity::rotation() const {
    ORYN_ENTITY(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    return scene.world(e).rotation;
}
glm::vec3 Entity::scale() const {
    ORYN_ENTITY(glm::vec3(1.0f));
    return scene.world(e).scale;
}
glm::vec3 Entity::forward() const {
    ORYN_ENTITY(glm::vec3(0.0f, 0.0f, -1.0f));
    return scene.world(e).forward();
}
void Entity::setPosition(const glm::vec3& p) {
    ORYN_ENTITY();
    const Transform before = scene.transform(e);
    WorldTransform  w      = scene.world(e);
    w.position             = p;
    scene.setWorld(e, w);
    scene.transform(e).rotation = before.rotation;  // no drift
    scene.transform(e).scale    = before.scale;
    runtime_->physics_->moved(scene, e);
}
void Entity::setRotation(const glm::quat& r) {
    ORYN_ENTITY();
    const Transform before = scene.transform(e);
    WorldTransform  w      = scene.world(e);
    w.rotation             = unit(r);
    scene.setWorld(e, w);
    scene.transform(e).position = before.position;
    scene.transform(e).scale    = before.scale;
    runtime_->physics_->moved(scene, e);
}
void Entity::setScale(const glm::vec3& s) {
    ORYN_ENTITY();
    const Transform before = scene.transform(e);
    WorldTransform  w      = scene.world(e);
    w.scale                = glm::max(s, glm::vec3(kMinScale));
    scene.setWorld(e, w);
    scene.transform(e).position = before.position;
    scene.transform(e).rotation = before.rotation;
    runtime_->physics_->refresh(scene, e);
}
Transform Entity::localTransform() const {
    ORYN_ENTITY({});
    return scene.transform(e);
}
void Entity::setLocalTransform(const Transform& t) {
    ORYN_ENTITY();
    const bool resized          = scene.transform(e).scale != t.scale;
    scene.transform(e)          = t;
    scene.transform(e).scale    = glm::max(t.scale, glm::vec3(kMinChildScale));
    if (resized) runtime_->physics_->refresh(scene, e);
    else runtime_->physics_->moved(scene, e);
}
Entity Entity::parent() const {
    ORYN_ENTITY({});
    const entt::entity p = scene.parent(e);
    return p == entt::null ? Entity() : Entity(runtime_, scene.id(p));
}
std::vector<Entity> Entity::children() const {
    std::vector<Entity> list;
    ORYN_ENTITY(list);
    for (const entt::entity x : scene.subtree(e)) if (scene.parent(x) == e) list.push_back(Entity(runtime_, scene.id(x)));
    return list;
}
bool Entity::setParent(const Entity& parent) {
    ORYN_ENTITY(false);
    const entt::entity p = parent.exists() ? scene.findById(parent.id_) : entt::entity{entt::null};
    if ((parent.id_ && p == entt::null) || scene.isWithin(p, e)) return false;
    const glm::vec3    v = velocity(), spin = angularVelocity();
    const entt::entity carrier = runtime_->physics_->remove(scene, e);
    scene.setParent(e, p);
    if (carrier != entt::null) runtime_->physics_->refresh(scene, carrier);
    runtime_->physics_->refresh(scene, e);
    // Goes on as before if it is on its own now.
    if (p == entt::null) {
        setVelocity(v);
        setAngularVelocity(spin);
    }
    return true;
}

template <typename C>
std::optional<C> Entity::get() const {
    ORYN_ENTITY(std::nullopt);
    const C* c = scene.find<C>(e);
    return c ? std::optional<C>(*c) : std::nullopt;
}
// Which components decide about the body.
template <typename C>
constexpr bool kPhysical = std::is_same_v<C, RigidBody> || std::is_same_v<C, MeshRenderer> || std::is_same_v<C, PlayerController>;

template <typename C>
void Entity::set(const C& component) {
    ORYN_ENTITY();
    const C* old = scene.find<C>(e);
    if constexpr (std::is_same_v<C, AudioSource>) {
        std::string error;
        AudioSource source = component;
        if (!source.path.empty() && (!old || old->path != source.path)) {
            source.soundId = SoundLibrary::load(source.path, error);
            if (source.soundId < 0) runtime_->game_.log("Sound " + source.path + " cannot be played: " + error);
            else source.path = SoundLibrary::get(source.soundId).path;
        }
        scene.registry().emplace_or_replace<C>(e, source);
    } else {
        if (old && *old == component) return;
        [[maybe_unused]] const bool added = !old;
        scene.registry().emplace_or_replace<C>(e, component);
        // Speed and jump height are read in each step, so only a new player needs another body.
        if constexpr (std::is_same_v<C, PlayerController>) {
            if (added) runtime_->physics_->refresh(scene, e);
        } else if constexpr (kPhysical<C>) runtime_->physics_->refresh(scene, e);
        if constexpr (std::is_same_v<C, Scripts>) if (runtime_->scripts_) runtime_->scripts_->changed(id_);
    }
}
template <typename C>
void Entity::remove() {
    ORYN_ENTITY();
    if (scene.registry().remove<C>(e) == 0) return;
    if constexpr (kPhysical<C>) runtime_->physics_->refresh(scene, e);
    if constexpr (std::is_same_v<C, Scripts>) if (runtime_->scripts_) runtime_->scripts_->changed(id_);
}
#define ORYN_COMPONENT(C)                                \
    template std::optional<C> Entity::get<C>() const;    \
    template void             Entity::set<C>(const C&);  \
    template void             Entity::remove<C>()
ORYN_COMPONENT(MeshRenderer);
ORYN_COMPONENT(Surface);
ORYN_COMPONENT(Light);
ORYN_COMPONENT(RigidBody);
ORYN_COMPONENT(PlayerController);
ORYN_COMPONENT(GameCamera);
ORYN_COMPONENT(Animator);
ORYN_COMPONENT(BoneAttachment);
ORYN_COMPONENT(AudioSource);
ORYN_COMPONENT(AudioListener);
ORYN_COMPONENT(Scripts);
#undef ORYN_COMPONENT

glm::vec3 Entity::velocity() const {
    ORYN_ENTITY(glm::vec3(0.0f));
    return runtime_->physics_->velocity(scene, e);
}
glm::vec3 Entity::angularVelocity() const {
    ORYN_ENTITY(glm::vec3(0.0f));
    return runtime_->physics_->angularVelocity(scene, e);
}
void Entity::setVelocity(const glm::vec3& v) {
    ORYN_ENTITY();
    runtime_->physics_->setVelocity(scene, e, v);
}
void Entity::setAngularVelocity(const glm::vec3& v) {
    ORYN_ENTITY();
    runtime_->physics_->setAngularVelocity(scene, e, v);
}
void Entity::applyForce(const glm::vec3& newtons) { applyImpulse(newtons * (runtime_ ? runtime_->delta_ : 0.0f)); }
void Entity::applyImpulse(const glm::vec3& newtonSeconds) {
    ORYN_ENTITY();
    runtime_->physics_->applyImpulse(scene, e, newtonSeconds, {});
}
void Entity::applyImpulse(const glm::vec3& newtonSeconds, const glm::vec3& point) {
    ORYN_ENTITY();
    runtime_->physics_->applyImpulse(scene, e, newtonSeconds, point);
}
bool Entity::play(const std::string& state, float fadeSeconds, int layer) {
    ORYN_ENTITY(false);
    return layer >= 0 && ::animation::play(scene, e, state, fadeSeconds, static_cast<size_t>(layer));
}
std::string Entity::animation(int layer) const {
    ORYN_ENTITY({});
    return layer < 0 ? std::string() : ::animation::current(scene, e, static_cast<size_t>(layer));
}
bool Entity::setParameter(const std::string& name, float value) {
    ORYN_ENTITY(false);
    return ::animation::setParameter(scene, e, name, value);
}
float Entity::parameter(const std::string& name) const {
    ORYN_ENTITY(0.0f);
    return ::animation::parameter(scene, e, name);
}
bool Entity::grounded() const {
    ORYN_ENTITY(true);
    return runtime_->physics_->grounded(scene, e);
}
bool Entity::crouching() const {
    ORYN_ENTITY(false);
    return runtime_->physics_->crouching(scene, e);
}
bool Entity::playSound() {
    ORYN_ENTITY(false);
    return runtime_->audio_->play(scene, e);
}
void Entity::stopSound(float fadeSeconds) {
    if (runtime_) runtime_->audio_->stop(id_, fadeSeconds);
}
bool Entity::soundPlaying() const { return runtime_ && runtime_->audio_->playing(id_); }
glm::vec3 Entity::bonePosition(const std::string& bone) const {
    ORYN_ENTITY(glm::vec3(0.0f));
    const auto at = ::animation::bone(scene, e, bone);
    return at ? at->position : scene.world(e).position;
}
void Entity::destroy() {
    ORYN_ENTITY();
    runtime_->destroy(e);
}
#undef ORYN_ENTITY

Entity Game::find(const std::string& name) const {
    for (const entt::entity e : runtime_.scene_.entities()) if (runtime_.scene_.name(e) == name) return entity(runtime_.scene_.id(e));
    return {};
}
Entity Game::entity(EntityId id) const { return Entity(&runtime_, id); }
std::vector<Entity> Game::entities() const {
    std::vector<Entity> list;
    for (const entt::entity e : runtime_.scene_.entities()) list.push_back(entity(runtime_.scene_.id(e)));
    return list;
}

Entity Game::spawn(EntityData data) {
    Scene&              scene = runtime_.scene_;
    const KeepSelection keep{scene};
    const entt::entity  parent = data.parent ? scene.findById(data.parent) : entt::entity{entt::null};
    data.id     = 0;
    data.parent = 0;
    if (data.name.empty()) data.name = "Entity";
    data.transform.scale = glm::max(data.transform.scale, glm::vec3(kMinChildScale));
    const entt::entity e = scene.add(std::move(data));
    if (parent != entt::null) scene.setParent(e, parent, entt::null, false);
    runtime_.added(e);
    return entity(scene.id(e));
}
Entity Game::spawn(PrimitiveType shape, const glm::vec3& position) {
    const KeepSelection keep{runtime_.scene_};
    const entt::entity  e = runtime_.scene_.add(shape, position);
    runtime_.scene_.find<RigidBody>(e)->type = RigidBody::Type::Dynamic;
    runtime_.added(e);
    return entity(runtime_.scene_.id(e));
}
Entity Game::clone(const Entity& original) {
    if (!original.exists()) return {};
    Scene&              scene = runtime_.scene_;
    const KeepSelection keep{scene};
    const entt::entity  from = scene.findById(original.id_), e = scene.duplicate(from);
    scene.transform(e) = scene.transform(from);  // duplicates are put beside the original
    runtime_.added(e);
    return entity(scene.id(e));
}

float Game::time() const { return static_cast<float>(runtime_.time_); }
float Game::deltaTime() const { return runtime_.delta_; }
TimerId Game::after(float seconds, std::function<void()> f) {
    runtime_.timers_.push_back({runtime_.nextTimer_, runtime_.time_ + std::max(seconds, 0.0f), 0.0f, std::move(f)});
    return runtime_.nextTimer_++;
}
TimerId Game::every(float seconds, std::function<void()> f) {
    const float interval = std::max(seconds, 0.001f);
    runtime_.timers_.push_back({runtime_.nextTimer_, runtime_.time_ + interval, interval, std::move(f)});
    return runtime_.nextTimer_++;
}
void Game::cancel(TimerId timer) {
    std::erase_if(runtime_.timers_, [&](const Runtime::Timer& t) { return t.id == timer; });
}

const Input& Game::input() const { return runtime_.input_; }

std::optional<Hit> Game::raycast(const glm::vec3& origin, const glm::vec3& direction, float distance, const Entity& ignored) const {
    const auto hit = runtime_.physics_->raycast(runtime_.scene_, origin, direction, distance, ignored.exists() ? runtime_.scene_.findById(ignored.id_) : entt::entity{entt::null});
    if (!hit) return std::nullopt;
    return Hit{hit->entity == entt::null ? Entity() : entity(runtime_.scene_.id(hit->entity)), hit->point, hit->normal, hit->distance};
}

void Game::viewCamera(const Entity& camera, float blendSeconds) { runtime_.director_.use(camera.id_, blendSeconds); }

SoundId Game::playSound(const std::string& file, const SoundOptions& options) {
    AudioSource s;
    s.path           = file;
    s.volume         = options.volume;
    s.pitch          = options.pitch;
    s.loop           = options.loop;
    s.group          = options.group;
    s.fullDistance   = options.fullDistance;
    s.range          = options.range;
    const SoundId id = runtime_.audio_->play(s, options.position);
    if (!id) log("Sound " + file + " cannot be played");
    return id;
}
void Game::stopSound(SoundId sound, float fadeSeconds) { runtime_.audio_->stopSound(sound, fadeSeconds); }
bool Game::setVolume(const std::string& group, float volume, float fadeSeconds) { return runtime_.audio_->setVolume(runtime_.scene_, group, volume, fadeSeconds); }
float Game::volume(const std::string& group) const {
    const AudioSettings& audio = runtime_.scene_.environment.audio;
    for (const AudioGroup& g : audio.groups) if (g.name == group) return g.volume;
    return group == "Master" ? audio.volume : 0.0f;
}

void Game::onUpdate(std::function<void()> f) { runtime_.updates_.push_back(std::move(f)); }
void Game::on(Event::Type type, std::function<void(const Event&)> f) { runtime_.listeners_.push_back({type, 0, std::move(f)}); }
void Game::on(Event::Type type, const Entity& entity, std::function<void(const Event&)> f) {
    if (entity.id_) runtime_.listeners_.push_back({type, entity.id_, std::move(f)});
}

bool Game::loadScene(const std::string& file) {
    std::filesystem::path path = files::toPath(file);
    if (path.extension() != ".scene") path += ".scene";
    if (path.is_relative()) {
        if (runtime_.sceneFile_.empty()) return false;
        path = files::toPath(runtime_.sceneFile_).parent_path() / path;
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return false;
    runtime_.nextScene_ = files::normalized(files::toUtf8(path));
    return true;
}
std::string Game::scene() const { return files::toUtf8(files::toPath(runtime_.sceneFile_).stem()); }
void        Game::quit() { runtime_.quit_ = true; }

void Game::log(const std::string& text) {
    Event e;
    e.type = Event::Type::Log;
    e.text = text;
    runtime_.emit(std::move(e));
}

}  // namespace oryn
