#pragma once

// The components an entity can be made of. They hold data only; the renderer, physics and editor work on
// whichever entities have the components they need. To add one:
//   1. define it here and add it to `Components`: undo, play mode, duplicating and saving then include it,
//   2. give it a JSON form in SceneIO.cpp (the build fails without one),
//   3. let agents use it: entityProperties() in AgentTools.cpp,
//   4. let people use it: Editor::drawInspector().

#include "render/Mesh.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

// Every entity has a name and a transform, which is relative to its parent if it has one; see WorldTransform.
struct Transform {
    glm::vec3 position{0.0f};
    glm::vec3 rotation{0.0f};  // Euler angles in degrees (around X, then Y, then Z; as in ImGuizmo)
    glm::vec3 scale{1.0f};

    glm::mat4 matrix() const;
    void      setFromMatrix(const glm::mat4& m);
    glm::quat orientation() const;
    glm::vec3 forward() const;  // -Z: where lights shine and cameras look

    bool operator==(const Transform&) const = default;
};

// Where an entity is in the world. Positions, rotations and scales are combined separately, so that a rotated child of
// an unevenly scaled parent is not skewed: its scale is along its own axes.
struct WorldTransform {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};

    WorldTransform() = default;
    WorldTransform(const glm::vec3& p, const glm::quat& r, const glm::vec3& s) : position(p), rotation(r), scale(s) {}
    WorldTransform(const Transform& t) : position(t.position), rotation(t.orientation()), scale(t.scale) {}

    glm::mat4 matrix() const;
    glm::vec3 forward() const { return rotation * glm::vec3(0.0f, 0.0f, -1.0f); }

    // Combine them from the top of the hierarchy down: (a * b) * c is not a * (b * c) if scales are uneven.
    // From a child of this to the world and back. `world` = *this * local
    WorldTransform operator*(const WorldTransform& local) const;
    WorldTransform toLocal(const WorldTransform& world) const;
    Transform      asTransform() const;  // with Euler angles
};

// Smallest scale along an axis. Children may need a lower one to have a sensible size beneath a large parent.
constexpr float kMinScale = 0.01f, kMinChildScale = 1e-5f;

// What the entity looks like: a primitive, or an imported model. Without a Surface it is drawn with the
// materials of the model, or in plain grey.
struct MeshRenderer {
    PrimitiveType shape = PrimitiveType::Cube;
    std::string   modelPath;     // absolute, UTF-8; empty for primitives
    int           modelId = -1;  // MeshLibrary id of modelPath; -1 draws `shape` instead

    const MeshData& mesh() const;
    void            setShape(PrimitiveType type);
    bool            hasMaterials() const;  // the model file brings its own

    bool operator==(const MeshRenderer&) const = default;
};

// The material of the MeshRenderer.
struct Surface {
    // Textures multiply the values. Paths are absolute; ids are of the TextureLibrary, -1 if missing.
    struct TextureRef {
        std::string path;
        int         id = -1;
        bool        operator==(const TextureRef&) const = default;
    };

    glm::vec3  color{0.8f};  // sRGB
    bool       gradient  = false;
    float      roughness = 0.45f;
    float      metallic  = 0.0f;
    float      emissive  = 0.0f;
    TextureRef colorMap;
    TextureRef normalMap;
    TextureRef metallicRoughnessMap;  // green = roughness, blue = metallic, as in glTF
    float      tiling = 1.0f;         // texture repetitions

    // Use the materials of the model file; of the values above, only colour (as a tint) and glow then apply.
    bool imported = false;

    bool operator==(const Surface&) const = default;
};

// What a mesh looks like without a Surface, and what a new one starts with: the materials of the model if it has any.
Surface defaultSurface(const MeshRenderer* mesh);

// Spot and directional lights shine along Transform::forward(). The sun is part of the Environment.
struct Light {
    enum class Type : int { Point, Spot, Directional, Count };

    Type      type = Type::Point;
    glm::vec3 color{1.0f, 0.86f, 0.68f};  // sRGB
    float     intensity = 4.0f;
    float     range     = 8.0f;   // not for directional lights
    float     angle     = 50.0f;  // of the whole cone of a spot light, in degrees
    float     softness  = 0.3f;   // of the edge of the cone: 0 = sharp, 1 = fades from the centre
    bool      shadows   = true;   // the light's own mesh casts none

    bool operator==(const Light&) const = default;
};

// Takes part in the simulation while playing. A trigger is an area that things pass through; it only reports what enters
// and leaves. Shaped like the MeshRenderer; without one, a box of the entity's scale.
struct RigidBody {
    enum class Type : int { Static, Dynamic, Trigger, Count };

    Type  type       = Type::Dynamic;
    float mass       = 1.0f;
    float friction   = 0.6f;
    float bounciness = 0.2f;

    bool operator==(const RigidBody&) const = default;
};

// Driven by WASD + Space while playing, as an upright dynamic body. Mass comes from the RigidBody, if any.
struct PlayerController {
    float moveSpeed  = 5.0f;
    float jumpHeight = 1.2f;

    bool operator==(const PlayerController&) const = default;
};

// Shows the game while playing; see CameraDirector.
struct GameCamera {
    enum class Mode : int { Fixed, Follow, FirstPerson, ThirdPerson, Count };

    Mode      mode   = Mode::Fixed;  // Fixed stays at the Transform; the others go where the target goes
    uint32_t  target = 0;            // EntityId; 0 = the player, or nothing for Fixed, which otherwise turns towards it
    glm::vec3 offset{0.0f};          // from the target to the camera, or to the point that ThirdPerson orbits
    float     distance  = 5.0f;      // ThirdPerson only
    float     fov       = 60.0f;     // vertical, in degrees
    float     nearPlane = 0.05f;
    float     farPlane  = 500.0f;

    bool  automatic = true;  // takes over by itself at startTime
    float startTime = 0.0f;  // seconds after the start of the game
    float duration  = 0.0f;  // 0 = until another camera takes over
    float blend     = 0.0f;  // seconds to glide from the previous camera; 0 = cut

    void setMode(Mode m);  // with an offset that suits it

    bool operator==(const GameCamera&) const = default;
};

// ---- Animation -------------------------------------------------------------------------------------------------------

// A value that decides between states or blends clips.
struct AnimationParameter {
    enum class Kind : int { Number, Bool, Trigger, Count };  // a trigger is reset by the transition that it causes

    std::string name;
    Kind        kind  = Kind::Number;
    float       value = 0.0f;  // at the start
    // Where it comes from: "" = set by the game, "speed" (horizontal), "verticalSpeed", or "input:" and the name of an action.
    std::string source;

    bool operator==(const AnimationParameter&) const = default;
};

struct AnimationState {
    struct Point {
        std::string clip;
        glm::vec2   at{0.0f};  // values of the parameters at which only this clip is played

        bool operator==(const Point&) const = default;
    };

    std::string        name;
    std::string        clip;  // "" = the first one of the model; in other layers than the first: nothing
    float              speed = 1.0f;
    bool               loop  = true;
    std::string        blendX, blendY;  // parameters. If there are points, they decide between clips, instead of `clip`
    std::vector<Point> points;

    bool operator==(const AnimationState&) const = default;
};

struct AnimationCondition {
    enum class Test : int { Above, Below, Is, Count };

    std::string parameter;
    Test        test  = Test::Is;
    float       value = 1.0f;  // Is: 1 = true, 0 = false

    bool operator==(const AnimationCondition&) const = default;
};

struct AnimationTransition {
    std::string                     from;  // "" = any other state
    std::string                     to;
    float                           fade = 0.2f;   // seconds
    float                           exit = -1.0f;  // only when this part of the state has been played: 1 = its end. -1 = at any time
    std::vector<AnimationCondition> when;          // all of them

    bool operator==(const AnimationTransition&) const = default;
};

struct AnimationLayer {
    std::string                      name;
    float                            weight = 1.0f;
    std::string                      bone;      // applies to this one and those beneath it; "" = all
    std::vector<AnimationState>      states{1};  // starts with the first
    std::vector<AnimationTransition> transitions;

    bool simple() const {
        return name.empty() && weight == 1.0f && bone.empty() && transitions.empty() && states.size() == 1 && states[0].points.empty() &&
               (states[0].name.empty() || states[0].name == states[0].clip);
    }

    bool operator==(const AnimationLayer&) const = default;
};

struct AnimationMark {  // reports an event when a clip reaches a time
    std::string clip;
    float       time = 0.0f;  // seconds
    std::string name;

    bool operator==(const AnimationMark&) const = default;
};

struct AnimationIk {
    enum class Kind : int { Reach, Look, Ground, Count };  // hand to target, head towards target, foot onto the ground

    Kind        kind = Kind::Reach;
    std::string bone;        // the hand, head or foot. Reach and Ground also bend its two parents
    uint32_t    target = 0;  // EntityId; not for Ground
    float       weight = 1.0f;

    bool operator==(const AnimationIk&) const = default;
};

struct MorphWeight {
    std::string name;
    float       weight = 0.0f;

    bool operator==(const MorphWeight&) const = default;
};

// Moves the model of the MeshRenderer; see src/animation. The default plays the first clip of the model.
struct Animator {
    std::vector<AnimationParameter> parameters;
    std::vector<AnimationLayer>     layers{1};
    std::vector<AnimationMark>      marks;
    std::vector<AnimationIk>        ik;
    std::vector<MorphWeight>        morphs;  // replace what the clips say

    // A single clip and nothing else, which files and the Inspector show in a short form.
    bool simple() const { return parameters.empty() && layers.size() == 1 && layers[0].simple(); }

    bool operator==(const Animator&) const = default;
};

// Makes an entity follow a bone of its parent, such as a sword a hand. Its transform is then relative to the bone.
struct BoneAttachment {
    std::string bone;

    bool operator==(const BoneAttachment&) const = default;
};

template <typename... C>
struct ComponentList {
    using Optionals = std::tuple<std::optional<C>...>;

    // Calls f.operator()<C>() for each component type.
    template <typename F>
    static void forEach(F&& f) { (f.template operator()<C>(), ...); }
};

// All optional components.
using Components = ComponentList<MeshRenderer, Surface, Light, RigidBody, PlayerController, GameCamera, Animator, BoneAttachment>;

// Identifies an entity for as long as the program runs: survives undo, redo and play mode, and is never reused.
using EntityId = uint32_t;

// A complete entity as a plain value, for undo, scene files and agents. Live entities are in the Scene's registry.
struct EntityData {
    EntityId              id = 0;  // 0 = assigned when added to a scene
    EntityId              parent = 0;  // 0 = none; comes before its children in a scene
    std::string           name;
    Transform             transform;
    Components::Optionals components;

    template <typename C> std::optional<C>&       get() { return std::get<std::optional<C>>(components); }
    template <typename C> const std::optional<C>& get() const { return std::get<std::optional<C>>(components); }

    bool operator==(const EntityData&) const = default;
};

// Calls f(id) for each reference to another entity, which may change it. Not for the parent.
template <typename F>
void forEachReference(EntityData& e, F&& f) {
    if (auto& camera = e.get<GameCamera>(); camera && camera->target) f(camera->target);
    if (auto& animator = e.get<Animator>()) for (AnimationIk& ik : animator->ik) if (ik.target) f(ik.target);
}

enum class TextureSlot : int { Color, Normal, MetallicRoughness, Count };

const char*                textureSlotName(TextureSlot slot);
Surface::TextureRef&       textureRef(Surface& s, TextureSlot slot);
const Surface::TextureRef& textureRef(const Surface& s, TextureSlot slot);
// Guesses from the file name, e.g. "wood_normal.png".
TextureSlot guessTextureSlot(const std::string& path);
// Assigns a texture and neutralises the values it is multiplied with. An empty path removes it.
// Returns false with `error` set if the file cannot be loaded; the surface is then unchanged.
bool assignTexture(Surface& s, TextureSlot slot, const std::string& path, std::string& error);
