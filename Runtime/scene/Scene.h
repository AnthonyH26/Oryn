#pragma once

#include "game/Input.h"
#include "scene/Components.h"

#include <entt/entity/registry.hpp>

#include <glm/glm.hpp>

#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

// Volumes of the scene. Each AudioSource belongs to a group.
struct AudioGroup {
    std::string name;
    float       volume = 1.0f;

    bool operator==(const AudioGroup&) const = default;
};
struct AudioSettings {
    float                   volume = 1.0f;  // of everything
    std::vector<AudioGroup> groups{{"Music"}, {"Effects"}, {"Speech"}};

    bool operator==(const AudioSettings&) const = default;
};

// Which bodies pass through each other. Each RigidBody is in one of the layers; if that doesn't exist, in the first one.
struct CollisionLayers {
    static constexpr size_t kMax = 16;

    std::vector<std::string>                         names{"Default"};  // never empty
    std::vector<std::pair<std::string, std::string>> apart;             // those that don't collide; both sorted

    bool collide(const std::string& a, const std::string& b) const;
    void setCollide(const std::string& a, const std::string& b, bool collide);
    void remove(const std::string& name);  // not the first one

    bool operator==(const CollisionLayers&) const = default;
};

// Whom the walkable ground is made for.
struct NavigationSettings {
    float radius = 0.4f;   // metres to keep from walls
    float height = 1.8f;
    float climb  = 0.35f;  // the highest step
    float slope  = 45.0f;  // degrees

    bool operator==(const NavigationSettings&) const = default;
};

// How light that is brighter than the screen becomes a colour. Must match tone.glsl.
enum class ToneMapping : int {
    Neutral,  // colours stay as they are, only what is very bright is squeezed
    Filmic,   // more contrast
    None,     // cut off at white
    Count
};

struct Environment {
    float     ambient = 1.0f;  // light of the sky; only while the scene has a sun, see Scene::sun()
    glm::vec3 background{0.105f, 0.11f, 0.125f};

    float gravity         = 9.81f;
    bool  groundCollision = true;  // invisible floor at y = 0

    CollisionLayers    collision;
    NavigationSettings navigation;

    float     exposure = 1.0f;  // brightness of the picture
    ToneMapping toneMapping = ToneMapping::Neutral;
    float       contrast    = 1.0f, saturation = 1.0f;
    float       bloom       = 0.0f;  // glow around what is brighter than white; 0 = none
    float       occlusion   = 0.0f;  // how dark corners are for the light from all sides; 0 = off, 1 = natural
    float       reflections = 0.0f;  // of what is in the picture, on smooth surfaces; 0 = only the sky, 1 = natural
    float       shadowDistance = 120.0f;  // up to which the sun casts shadows, in metres; less is sharper

    // A picture of the whole sky, which is seen behind everything and lights the scene in place of the sky above; see SkyLibrary.
    std::string sky;  // absolute path; "" = none
    int         skyId         = -1;
    float       skyBrightness = 1.0f;
    float       skyRotation   = 0.0f;  // degrees around the vertical axis

    // Instead of the picture: sun, blue sky, clouds and stars by the time of day; see render/DaySky.h. The sun of the scene says how strong the light is.
    bool  dayNight  = false;
    float time      = 12.0f;  // hours, 0 to 24
    float dayLength = 0.0f;   // minutes that a whole day takes while playing; 0 = the time stands still
    float clouds    = 0.3f;   // 0 = none, 1 = the whole sky

    float     wind          = 3.0f;  // m/s; moves the plants of terrains
    float     windDirection = 60.0f;  // degrees: where it blows to; 0 = along -Z, 90 = along +X

    float     fog      = 0.0f;  // density per metre; 0 = none
    glm::vec3 fogColor{0.105f, 0.11f, 0.125f};  // sRGB
    float     fogHeight = 0.0f;  // metres over which it gets three times thinner, above fogBase; 0 = the same everywhere
    float     fogBase   = 0.0f;  // up to this height it is as dense as `fog` says
    float     fogLight  = 0.0f;  // how much light of the sun and of lamps is seen in it; 0 = none, 1 = natural

    InputMap      input;
    AudioSettings audio;

    bool operator==(const Environment&) const = default;
};

EntityData sunData();  // what Scene::addSun() adds

// Everything that is saved, undone and restored after play mode, as a plain value.
struct SceneState {
    std::vector<EntityData> entities;
    Environment             environment;

    bool operator==(const SceneState&) const = default;
};

// Set by the animation system for entities with a BoneAttachment: where the bone is, relative to the parent. Not saved.
struct BoneSocket {
    WorldTransform at;
};

// Set by SharedWorld for entities that the server of a multiplayer game decides about: they only go where they are told to. Not saved.
struct RemoteEntity {
    bool mine = false;  // the character of this player, which moves here at once and is only corrected by the server
};
// Likewise, for entities that belong to a player, on all computers, and for those beneath them.
struct PlayersEntity {
    bool here = false;  // to the one who plays here
};

// The live scene: an EnTT registry with the components of Components.h, plus the order of the entities in the
// hierarchy and in files: each entity is directly followed by its children and theirs. Systems use registry() views. Create and destroy entities only through this class.
class Scene {
public:
    Environment  environment;
    entt::entity selected = entt::null;  // null or a live entity. Whoever sets it selects only this one

    // Several can be selected: `selected`, which comes first, and others.
    std::vector<entt::entity> selection() const;
    std::vector<entt::entity> selectedTops() const;  // without those that are beneath other ones, in the order of the hierarchy
    bool                      isSelected(entt::entity e) const;
    void                      select(std::span<const entt::entity> all);  // the first one becomes `selected`
    void                      toggleSelected(entt::entity e);
    std::vector<EntityId>     selectedIds() const;
    void                      selectIds(std::span<const EntityId> ids);  // those that exist

    entt::registry&                  registry() { return registry_; }
    const entt::registry&            registry() const { return registry_; }
    const std::vector<entt::entity>& entities() const { return order_; }

    // Component of a live entity, or nullptr.
    template <typename C> C*       find(entt::entity e) { return registry_.try_get<C>(e); }
    template <typename C> const C* find(entt::entity e) const { return registry_.try_get<C>(e); }
    template <typename C> bool     has(entt::entity e) const { return registry_.all_of<C>(e); }

    std::string&       name(entt::entity e) { return registry_.get<Identity>(e).name; }
    const std::string& name(entt::entity e) const { return registry_.get<Identity>(e).name; }
    EntityId           id(entt::entity e) const { return registry_.get<Identity>(e).id; }
    entt::entity       findById(EntityId id) const;  // null if there is none
    Transform&         transform(entt::entity e) { return registry_.get<Transform>(e); }
    const Transform&   transform(entt::entity e) const { return registry_.get<Transform>(e); }

    // Hierarchy. A transform is relative to the parent; world() goes through all ancestors, so it is always up to date.
    entt::entity   parent(entt::entity e) const { return registry_.get<Identity>(e).parent; }
    int            depth(entt::entity e) const { return registry_.get<Identity>(e).depth; }  // number of ancestors
    WorldTransform world(entt::entity e) const;
    WorldTransform frame(entt::entity e) const;  // what the transform is relative to: the parent, or a bone of it
    void           setWorld(entt::entity e, const WorldTransform& world);
    bool           remote(entt::entity e) const {  // goes only where the server says
        const RemoteEntity* r = find<RemoteEntity>(e);
        return r && !r->mine;
    }
    bool           foreign(entt::entity e) const {  // belongs to another player
        const PlayersEntity* p = find<PlayersEntity>(e);
        return p && !p->here;
    }
    bool           isWithin(entt::entity e, entt::entity ancestor) const;  // also true for the entity itself
    bool           hasChildren(entt::entity e) const;
    // The entity, its children, their children and so on. Valid until the next change of the hierarchy.
    std::span<const entt::entity> subtree(entt::entity e) const;
    // Moves the entity with everything beneath it, in front of the sibling `before` or else to the end. It stays where it
    // is in the world, unless told to keep its local transform. With another parent, it is no longer attached to a bone. False if it would end up beneath itself.
    bool     setParent(entt::entity e, entt::entity parent, entt::entity before = entt::null, bool keepWorld = true);
    uint64_t structure() const { return structure_; }  // changes with the entities, their order and their parents
    // Sphere (centre, radius) around the entity and everything beneath it, to look at them.
    glm::vec4 bounds(entt::entity e) const;

    // These select the new entity.
    entt::entity add(EntityData data) { return append(std::move(data)); }  // the parent, if any, must be the last branch
    entt::entity add(PrimitiveType type, const glm::vec3& position);
    entt::entity addLight(const glm::vec3& position, Light::Type type = Light::Type::Point);  // pointing down
    entt::entity addSun();  // a directional light like the midday sun
    entt::entity addCamera(GameCamera::Mode mode, const Transform& transform);
    entt::entity addSound(const std::string& path, int soundId, const glm::vec3& position);  // named after the file, if any
    entt::entity addPlayer(const glm::vec3& position);
    entt::entity addDecal(const Transform& transform);  // see decals::put
    entt::entity addEffect(ParticleEmitter::Effect effect, const glm::vec3& position);  // fire also shines
    std::string  uniqueName(const std::string& base) const { return uniqueNames({base})[0]; }  // with a number behind it if it is taken
    entt::entity addUi(UiElement::Kind kind, entt::entity parent = entt::null);  // with a sample text, if it has one
    entt::entity addModel(int modelId, const glm::vec3& position, const std::string& name = "");  // called like the file by default
    entt::entity addBlock(const BuildingBlock& block, const glm::vec3& position);  // standing there; static
    entt::entity addTerrain(const glm::vec3& position);  // flat; static
    entt::entity addEmpty(const glm::vec3& position);  // no components yet
    // Both include everything beneath the entity, and do nothing for null.
    entt::entity duplicate(entt::entity e);
    std::vector<entt::entity> duplicate(std::span<const entt::entity> tops);  // together: what refers to each other does so in the copies. Selects them
    // Adds entities from elsewhere with new ids and, if needed, names, and selects the topmost ones, which it returns. Those are where their
    // transforms say in the world, also beneath a parent.
    std::vector<entt::entity> insert(std::vector<EntityData> entities, entt::entity parent = entt::null);
    bool         locked(entt::entity e) const;  // itself or something above it
    bool         hidden(entt::entity e) const;  // likewise
    void         remove(entt::entity e);
    void         removeChildren(entt::entity e);
    void         addChildren(entt::entity e, std::span<const EntityData> all);  // with their ids and everything beneath them, parents first; to the end
    void         clear();
    void         startNew();  // clear() and a sun, as nothing can be seen without light

    // The oldest directional light, or null. It has the sharpest shadows, and the sky only shines together with it.
    entt::entity sun() const;
    bool floor() const;  // whether there is an invisible one at y = 0: a terrain replaces it
    // Strength of the light from all sides: of the sky map if there is one, otherwise only while there is a sun.
    float        skyLight() const { return environment.dayNight ? environment.ambient : environment.skyId >= 0 ? environment.ambient * environment.skyBrightness : sun() == entt::null ? 0.0f : environment.ambient; }

    EntityData data(entt::entity e) const;
    void       setData(entt::entity e, const EntityData& data);  // keeps the id and the parent

    SceneState state() const;
    bool       matches(const SceneState& state) const;  // same as state() == state, without copying
    bool       matches(entt::entity e, const EntityData& data) const;
    // Replaces everything. Entities get new handles but keep their ids.
    void setState(const SceneState& state, EntityId selection);
    void rebuild(const Environment& env, size_t count, const std::function<const EntityData&(size_t)>& entity, EntityId selection);
    // Replaces everything by a scene from a file, whose ids are only used to resolve references.
    void     load(SceneState state);
    EntityId nextId() const { return nextId_; }  // of the next entity; ids are never used again
    void     reserveIds(EntityId next) { nextId_ = std::max(nextId_, next); }
    EntityId selectedId() const { return selected == entt::null ? 0 : id(selected); }

private:
    struct Identity {
        EntityId     id     = 0;
        entt::entity parent = entt::null;
        int          depth  = 0;
        std::string  name;
        mutable uint32_t place = 0;  // in the order, when it was last looked for
    };

    entt::entity create(EntityData data);  // without a place in the order
    entt::entity append(EntityData data);
    size_t       indexOf(entt::entity e) const;  // in the order
    void         renew(std::vector<EntityData>& copies, bool names);  // gives them new ids, also where they refer to each other
    template <typename C> bool marked(entt::entity e) const;
    std::vector<std::string> uniqueNames(const std::vector<std::string>& bases) const;

    entt::registry            registry_;
    std::vector<entt::entity> order_;
    std::unordered_map<EntityId, entt::entity> byId_;
    uint64_t                  structure_  = 1;
    EntityId                  nextId_     = 1;
    int                       colorIndex_ = 0;
    std::vector<EntityId>     others_;         // that are selected as well, as long as the first one is othersOf_
    EntityId                  othersOf_ = 0;
};
