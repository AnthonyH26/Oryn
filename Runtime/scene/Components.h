#pragma once

// The components an entity can be made of. They hold data only; the renderer, physics and editor work on
// whichever entities have the components they need. To add one:
//   1. define it here and add it to `Components`: undo, play mode, duplicating and saving then include it,
//   2. give it a JSON form in SceneIO.cpp (the build fails without one),
//   3. let agents use it: entityProperties() in AgentTools.cpp,
//   4. let people use it: Editor::drawInspector().

#include "render/Blocks.h"
#include "render/Mesh.h"
#include "terrain/TerrainData.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

// Identifies an entity for as long as the program runs: survives undo, redo and play mode, and is never reused.
using EntityId = uint32_t;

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
    std::optional<BuildingBlock> block;  // made from numbers, with a modelId but without a file
    bool          shadows = true;  // it casts them

    const MeshData& mesh() const;
    void            setShape(PrimitiveType type);
    void            setBlock(const BuildingBlock& block);  // which must have no problem()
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
    TextureRef occlusionMap;          // red; darkens the light of the sky in cracks
    TextureRef emissiveMap;           // the colours in which it glows, instead of its own
    float      tiling = 1.0f;         // texture repetitions

    bool  mirror     = false;  // reflects what is in front of it, if it is flat: the side of its box that is seen, of a floor or a pane the large one
    float opacity    = 1.0f;   // less: one sees through, as with glass
    float refraction = 1.0f;   // how much what is behind it is bent: 1 = not at all, 1.33 = water, 1.5 = glass
    float clarity    = 0.0f;   // so many metres one can see into it, as with water; 0 = any distance
    float waves      = 0.0f;   // on the upper side, moved by the wind: 0 = none, 1 = rough water

    // Something on top that needs no texture, such as dirt, rust, moss, or the veins of marble. Also on the materials of a model.
    enum class Pattern : int { None, Patches, Veins, Specks, Count };
    Pattern   pattern = Pattern::None;
    glm::vec3 patternColor{0.30f, 0.21f, 0.13f};  // sRGB
    float patternAmount    = 0.5f;  // how much of the surface it covers
    float patternSize      = 1.0f;  // metres
    float patternSharpness = 0.6f;  // of its edges
    float patternRoughness = 0.9f, patternMetallic = 0.0f;
    float patternHeight    = 0.0f;  // metres that it seems to stand out; negative = it is deeper
    float patternUpward    = 0.0f;  // 1 = only where the surface faces up, like snow and moss

    // Light that passes through it, as with skin, wax, jade and leaves.
    float     scatter = 0.0f;  // how strong it is
    glm::vec3 scatterColor{1.0f, 0.38f, 0.22f};  // sRGB: skin; for wax and leaves, about their own
    float     scatterDepth = 0.02f;  // metres that it gets

    bool special() const { return pattern != Pattern::None || scatter > 0.0f; }
    bool clear() const { return !imported && (opacity < 1.0f || refraction > 1.0f || clarity > 0.0f); }

    std::string file;  // of a material that others share, see Materials.h: absolute, UTF-8; "" = its own values

    // Use the materials of the model file; of the values above, only colour (as a tint) and glow then apply.
    bool imported = false;

    std::array<const TextureRef*, 5> maps() const { return {&colorMap, &normalMap, &metallicRoughnessMap, &occlusionMap, &emissiveMap}; }
    bool operator==(const Surface&) const = default;
};

// What a mesh looks like without a Surface, and what a new one starts with: the materials of the model if it has any.
Surface defaultSurface(const MeshRenderer* mesh);

// Spot and directional lights shine along Transform::forward(). The sun is one of the latter, see Scene::sun().
struct Light {
    // Transform::rotation of a sun in this compass direction and height above the horizon, in degrees.
    static glm::vec3 sunRotation(float azimuth, float height) { return {-height, azimuth, 0.0f}; }

    enum class Type : int { Point, Spot, Directional, Count };

    Type      type = Type::Point;
    glm::vec3 color{1.0f, 0.86f, 0.68f};  // sRGB
    float     intensity = 4.0f;
    float     range     = 8.0f;   // not for directional lights
    float     angle     = 50.0f;  // of the whole cone of a spot light, in degrees
    float     softness  = 0.3f;   // of the edge of the cone: 0 = sharp, 1 = fades from the centre
    bool      shadows   = true;   // the light's own mesh casts none
    float     size      = 0.0f;   // of the lamp in metres; directional: how large it looks in the sky, in degrees. Shadows get softer with the distance from what casts them. 0 = equally soft everywhere

    bool operator==(const Light&) const = default;
};

// Takes part in the simulation while playing. A trigger is an area that things pass through; it only reports what enters
// and leaves. Shaped like the MeshRenderer, unless it has a shape of its own; without either, a box of the entity's scale.
struct RigidBody {
    enum class Type : int { Static, Dynamic, Trigger, Count };
    // Mesh: like the mesh (within a centimetre if it is detailed), or its convex hull if it moves. Hull: always the latter, as if wrapped in paper.
    enum class Shape : int { Mesh, Box, Sphere, Capsule, Cylinder, Hull, Count };

    Type  type       = Type::Dynamic;
    float mass       = 1.0f;
    float friction   = 0.6f;
    float bounciness = 0.2f;
    std::string layer = "Default";  // one of CollisionLayers, which say what passes through what

    // Everything but Shape::Mesh has a size and place of its own, as parts of those of the entity: a size of {1, 1, 1} is just as large.
    Shape     shape = Shape::Mesh;
    glm::vec3 shapeSize{1.0f};
    glm::vec3 shapeOffset{0.0f};
    int       shapeAxis = 1;  // along which capsules and cylinders lie: 0 = X, 1 = Y, 2 = Z

    // Dynamic only: directions of the world in which it cannot move, and axes around which it cannot turn.
    glm::bvec3 lockMove{false}, lockTurn{false};

    bool operator==(const RigidBody&) const = default;
};

// Walks by itself to where game code sends it, or after another entity. The way there is found on everything that doesn't
// move; see NavigationSettings and Runtime/navigation. It moves like a player: if it has a PlayerController too, that
// one's steps, slopes and so on count, but not the keyboard.
struct Navigator {
    float    speed        = 3.5f;    // m/s
    float    acceleration = 20.0f;   // m/s²
    float    turnSpeed    = 720.0f;  // degrees per second, to look where it walks. 0 = keeps its direction
    float    stopDistance = 0.3f;    // metres from the goal
    EntityId target       = 0;       // follows it; 0 = only goes where it is told to
    bool     avoid        = true;    // walks around others who walk

    bool operator==(const Navigator&) const = default;
};

// Connects the body that the entity belongs to with another one, or with the world. The two keep their place relative to
// each other from the start of the game, except for what the joint lets them do.
struct Joint {
    enum class Type : int {
        Fixed,   // nothing: like glued, but it can break
        Hinge,   // turns around the axis: doors, wheels
        Slider,  // moves along the axis: drawers, lifts, suspensions
        Ball,    // turns freely around the anchor: chains, lamps
        Spring,  // keeps a distance between two points
        Count
    };
    enum class Motor : int { Off, Speed, Position, Count };  // hinges and sliders only

    Type      type   = Type::Hinge;
    EntityId  target = 0;                 // 0 = the world
    glm::vec3 anchor{0.0f};               // from the centre of the entity in metres, turned with it
    glm::vec3 axis{0.0f, 1.0f, 0.0f};     // turned with the entity
    bool      limited = false;            // hinges and sliders: only from min to max, where 0 is how it starts
    float     min = 0.0f, max = 0.0f;     // degrees or metres
    Motor     motor = Motor::Off;
    float     speed = 0.0f;               // Motor::Speed: degrees or metres per second
    float     goal  = 0.0f;               // Motor::Position: degrees or metres. It is pulled there as by a spring
    float     force = 0.0f;               // the most that the motor can do, in N or Nm; 0 = no limit
    float     friction  = 0.0f;           // N or Nm
    float     stiffness = 2.0f;           // of springs and Motor::Position, in swings per second; 0 = rigid
    float     damping   = 0.5f;           // 0 swings forever, 1 not at all
    glm::vec3 targetAnchor{0.0f};         // Type::Spring: the other end, from the centre of the target or in the world
    float     length     = 0.0f;          // Type::Spring; 0 = as at the start
    float     breakForce = 0.0f;          // N; 0 = never breaks
    bool      collide    = false;         // whether the two can touch each other

    bool operator==(const Joint&) const = default;
};

// Driven by the actions Move, Jump, Sprint, Crouch and Walk while playing. Stays upright, climbs stairs and slopes, and is
// moved by Runtime/physics/Character.*. Its mass comes from the RigidBody, if any.
struct PlayerController {
    float moveSpeed    = 5.0f;  // m/s, with none of the other keys
    float sprintSpeed  = 8.0f;
    float walkSpeed    = 1.5f;
    float crouchSpeed  = 2.0f;
    float acceleration = 40.0f;  // m/s², to start, stop and change direction
    float airControl   = 0.3f;   // part of the acceleration that is left in the air
    float jumpHeight   = 1.2f;
    float jumpBuffer   = 0.12f;  // seconds before landing in which pressing jump still counts
    float coyoteTime   = 0.1f;   // seconds after walking over an edge in which it can still jump
    float crouchHeight = 0.65f;  // part of its height that is left
    float stepHeight   = 0.35f;  // of stairs that it walks up
    float maxSlope     = 50.0f;  // degrees; it slides down what is steeper
    float pushForce    = 300.0f; // N, against other bodies
    float turnSpeed    = 0.0f;   // degrees per second, to look (+Z, as in glTF) where it walks; 0 = does not turn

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
    float     orthographic = 0.0f;   // without perspective: so many metres from the top to the bottom of the picture, instead of fov; 0 = with

    // Draws what it sees into a picture with this name instead of showing the game. "camera:" and the name is used in the place of an image
    // file, in materials and user interfaces. "" = it doesn't.
    std::string picture;
    int         pictureWidth = 512, pictureHeight = 512;
    float       pictureRate  = 0.0f;  // times per second; 0 = in each frame

    // First and third person.
    float sensitivity = 1.0f;
    bool  invertX = false, invertY = false;
    bool  avoidWalls = true;  // ThirdPerson: comes closer instead of looking through something that doesn't move
    uint32_t focus   = 0;     // EntityId, ThirdPerson: turns so that this stays in view behind the target, such as an enemy that a player has locked on to; 0 = as the mouse says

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
    // Where it comes from: "" = set by the game, "speed" (horizontal), "verticalSpeed", "grounded", "crouching", or "input:" and the name of an action.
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
    std::optional<glm::vec2> place;  // in the picture of the states in the editor; without one, wherever there is room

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

// Moves the model of the MeshRenderer; see Runtime/animation. The default plays the first clip of the model.
struct Animator {
    std::vector<AnimationParameter> parameters;
    std::vector<AnimationLayer>     layers{1};
    std::vector<AnimationMark>      marks;
    std::vector<AnimationIk>        ik;
    std::vector<MorphWeight>        morphs;  // replace what the clips say
    std::vector<std::string>        clipFiles;  // absolute, UTF-8. Their clips can be used as well; see MeshLibrary::withClips
    bool                            rootMotion = false;  // clips that lead somewhere move the entity, instead of only its picture

    // A single clip and nothing else, which files and the Inspector show in a short form.
    bool simple() const { return parameters.empty() && layers.size() == 1 && layers[0].simple(); }

    bool operator==(const Animator&) const = default;
};

// Makes an entity follow a bone of its parent, such as a sword a hand. Its transform is then relative to the bone.
struct BoneAttachment {
    std::string bone;

    bool operator==(const BoneAttachment&) const = default;
};

// ---- Sound -----------------------------------------------------------------------------------------------------------

// Plays a sound while the game runs; see GameAudio.
struct AudioSource {
    // When it starts: with the game or the entity, when something hits the entity, when something enters its trigger area, with an
    // event of its animation, or only by game code. The entity can also be the parent. Except in code, a sound that has not
    // ended yet goes on beside the new one, unless it loops.
    enum class Start : int { Game, Collision, Enter, Animation, Code, Count };

    std::string path;          // absolute, UTF-8
    int         soundId = -1;  // of the SoundLibrary
    Start       start   = Start::Game;
    std::string event;         // Animation only: its name; "" = any
    float       volume  = 1.0f;
    float       pitch   = 1.0f;  // also the speed
    bool        loop    = false;
    std::string group   = "Effects";  // of AudioSettings
    bool        spatial = true;   // comes from where the entity is; otherwise it is heard everywhere, such as music
    float       fullDistance = 2.0f;   // up to here it has its full volume, in metres
    float       range        = 30.0f;  // from here on it cannot be heard

    bool operator==(const AudioSource&) const = default;
};

// Sounds are heard from here, instead of from the camera.
struct AudioListener {
    static constexpr size_t page_size = 1024;  // makes EnTT store it like the others, although it is empty

    bool operator==(const AudioListener&) const = default;
};

// ---- User interface of the game ------------------------------------------------------------------------------------

// A part of menus and displays, drawn over the picture; see GameUi. It lies within its parent, if that is one too, and
// otherwise on the screen, which is 1080 units high whatever its size. The Transform doesn't matter.
struct UiElement {
    enum class Kind : int { Panel, Text, Picture, Button, Slider, Toggle, Bar, Field, Count };  // Field: a text that the player can write
    enum class Layout : int { Free, Column, Row, Count };  // of those within it: each at its place, or one after the other
    enum class Align : int { Left, Centre, Right, Count };

    Kind      kind    = Kind::Panel;
    bool      visible = true;  // with everything in it
    bool      enabled = true;  // otherwise it is dim and doesn't react
    int       order   = 0;     // those with a higher one are drawn later, or stand behind in a column; the same: as in the hierarchy
    // The place: this part of the free room is to its left and above it. {0, 0} = upper left corner, {0.5, 0.5} = centre, {1, 1} = lower right one.
    glm::vec2 anchor{0.5f};
    glm::vec2 offset{0.0f};   // units to the right and down from there
    glm::vec2 size{0.0f};     // units; 0 = as large as its contents
    glm::vec2 stretch{0.0f};  // added to it: this part of the parent's size. Along a column or row: its share of what is left
    Layout    layout  = Layout::Column;
    float     gap     = 16.0f;  // between those within it
    float     padding = 32.0f;  // around them, or around the text
    bool      scroll  = false;  // if there is more in it than fits, one can scroll: down, or to the right in a row
    float     scrolled = 0.0f;  // units; more than there is means the end
    glm::vec3 color{0.07f, 0.08f, 0.11f};  // sRGB; multiplied with a picture
    float     opacity = 0.85f;  // of this colour or the picture
    float     radius  = 16.0f;  // of the corners
    std::string text;           // UTF-8
    glm::vec3 textColor{1.0f};  // also of knobs
    float     fontSize = 32.0f;
    std::string font;           // a font file: absolute, UTF-8; "" = the one of the engine
    int       fontId = 0;       // see ui/Font.h
    Align     align    = Align::Centre;  // of the text
    std::string image;          // Picture: absolute, UTF-8
    int       imageId = -1;     // of the TextureLibrary
    float     value = 0.0f, min = 0.0f, max = 1.0f, step = 0.0f;  // Slider and Bar; Toggle: 1 = on. step 0 = any value
    glm::vec3 fillColor{0.23f, 0.51f, 0.96f};                     // of the part up to the value, or if it is on
    // Shows and changes this setting of the player (see GameSettings) all by itself: a slider for numbers, a toggle for what is on or off, a
    // button for the next one of several. "key:Jump/Space" on a button: waits for another key. "defaults": sets everything back.
    // "close": hides the menu that the button is in. On a text or bar, it is only shown.
    std::string setting;

    void setKind(Kind k);  // with the looks and size that suit it

    bool operator==(const UiElement&) const = default;
};

// ---- Particles -------------------------------------------------------------------------------------------------------

// Sends out particles such as smoke, along its +Y. The GPU moves and draws them; see Particles.
struct ParticleEmitter {
    enum class Effect : int { Fire, Smoke, Sparks, Count };
    enum class Hit : int { Nothing, Bounce, Stick, Vanish, Count };

    Effect    effect   = Effect::Fire;  // which looks it started from
    bool      active   = true;     // sends some out; those that are there live on
    float     rate     = 90.0f;    // per second
    int       burst    = 0;        // so many at once when it becomes active
    float     duration = 0.0f;     // seconds after which it stops; 0 = never
    bool      warm     = true;     // starts as if it had been running for a while
    float     lifetime = 1.2f;     // seconds, at most
    float     variation = 0.4f;    // 0 to 1: how much lifetimes, speeds and sizes differ
    glm::vec3 area{0.35f, 0.05f, 0.35f};  // metres: the box in which they start
    float     speed    = 1.4f;     // m/s
    float     spread   = 10.0f;    // degrees: the whole angle of the cone; 360 = in all directions
    float     gravity  = -0.05f;   // 1 = falls like everything else, negative = rises
    float     drag     = 0.6f;     // how fast the air slows them down, per second
    float     turbulence = 0.9f;   // m/s²: swirls them around
    Hit       hit      = Hit::Nothing;  // what happens when they hit something that is in the picture
    float     bounce   = 0.4f;     // 0 to 1: how much of their speed they keep
    float     size     = 0.45f, endSize = 0.2f;  // metres
    float     stretch  = 0.0f;     // seconds: as long as the way they go in this time
    float     spin     = 60.0f;    // degrees per second, at most, in both directions
    glm::vec3 color{1.0f, 0.62f, 0.20f}, endColor{0.80f, 0.14f, 0.03f};  // sRGB, at first and at last
    float     opacity  = 0.45f;    // it always fades out at the end
    float     fadeIn   = 0.12f;    // part of the life in which it appears
    float     brightness = 1.3f;
    bool      additive = true;     // adds its light to what is behind it, like fire; otherwise it covers it, like smoke
    bool      lit      = false;    // by the lights of the scene; otherwise it always has its own colour
    float     detail   = 0.65f;    // 0 = smooth and round, 1 = ragged
    bool      attached = false;    // the particles move along with the entity
    std::string texture;           // instead of the round spot: absolute, UTF-8
    int       textureId = -1;      // of the TextureLibrary

    void setEffect(Effect e);  // with everything that suits it

    bool operator==(const ParticleEmitter&) const = default;
};

// ---- Landscapes ------------------------------------------------------------------------------------------------------

// What the ground of a Terrain is made of.
struct TerrainLayer {
    std::string name;
    glm::vec3   color{0.5f};  // sRGB; multiplied with the texture
    Surface::TextureRef colorMap, normalMap, metallicRoughnessMap;
    float       size      = 4.0f;  // metres after which the textures repeat
    float       roughness = 0.95f;
    float       metallic  = 0.0f;
    float       variation = 0.35f;  // how much brighter and darker some places are, so that it doesn't look the same everywhere

    bool operator==(const TerrainLayer&) const = default;
};

// Grass, trees and the like, all over a Terrain or on one of its materials. See Plants.h for where each one stands.
struct TerrainPlant {
    enum class Kind : int { Grass, Tree, Conifer, Bush, Rock, Model, Count };

    std::string name;
    Kind        kind = Kind::Grass;
    std::string modelPath;     // of Kind::Model: absolute
    int         modelId = -1;
    std::string layer;         // the TerrainLayer that it grows on; "" = all
    float       amount    = 1600.0f;  // on 100 m²
    float       height    = 0.35f;   // metres; of a Model, 0 = its own size
    float       variation = 0.35f;   // how much their heights differ
    glm::vec3   color{0.33f, 0.46f, 0.18f};     // sRGB; multiplies the colours of a Model
    glm::vec3   tipColor{0.52f, 0.63f, 0.28f};  // of grass
    float       maxSlope = 35.0f;    // degrees
    float       patches  = 1.0f;     // 0 to 1: the part of the ground on which it grows, in irregular patches
    float       wind     = 1.0f;     // how much it moves in Environment::wind
    float       distance = 70.0f;    // metres up to which it is seen
    float       trunk    = 0.0f;     // metres: the radius that is solid; 0 = one can walk through
    uint32_t    seed     = 1;

    static const char* kindName(Kind kind);  // "grass"
    void               setKind(Kind kind);   // with everything that suits it, except the layer

    bool operator==(const TerrainPlant&) const = default;
};

// Hills and plains around the entity, with several materials. Solid together with a static RigidBody.
struct Terrain {
    TerrainPtr                ground = terrain::standard();  // never null
    std::vector<TerrainLayer> layers = standardLayers();     // 1 to TerrainData::kLayers; the ground is made of the first unless painted
    std::vector<TerrainPlant> plants;                        // at most kMostPlants

    static constexpr size_t kMostPlants = 16;

    static std::vector<TerrainLayer> standardLayers();  // grass, rock, earth and sand, without textures

    // In the world, for an entity that is there. Nothing beside the terrain.
    std::optional<float>       heightAt(const WorldTransform& at, const glm::vec3& point) const;
    int                        layerAt(const WorldTransform& at, const glm::vec3& point) const;  // the one that there is most of; -1 = beside it
    glm::vec4                  sphere(const WorldTransform& at) const;                          // centre and radius of all of it
    std::optional<float>       raycast(const WorldTransform& at, const glm::vec3& origin, const glm::vec3& direction, float farthest) const;

    bool operator==(const Terrain&) const = default;
};

// ---- Scripts ---------------------------------------------------------------------------------------------------------

struct EntityRef {
    uint32_t id = 0;  // EntityId; 0 = none

    bool operator==(const EntityRef&) const = default;
};
using ScriptItem = std::variant<bool, double, std::string, glm::vec3, EntityRef>;
struct ScriptList {
    std::vector<ScriptItem> items;  // all of one type

    bool operator==(const ScriptList&) const = default;
};
using ScriptValue = std::variant<bool, double, std::string, glm::vec3, EntityRef, ScriptList>;
inline ScriptValue toValue(const ScriptItem& item) { return std::visit([](const auto& v) { return ScriptValue(v); }, item); }

struct ScriptFile {
    std::string                        path;    // absolute, UTF-8
    std::map<std::string, ScriptValue> values;  // of its properties, where they differ from what the file says

    bool operator==(const ScriptFile&) const = default;
};
// Game code in Python that belongs to the entity; see Runtime/script/Scripting.h.
struct Scripts {
    std::vector<ScriptFile> files;  // each one at most once

    bool operator==(const Scripts&) const = default;
};

// In a multiplayer game, the entity and everything beneath it is the same for everybody: the server decides about it, and the others see
// what happens to it there. Without a connection, it is like any other. See SharedWorld.
struct NetworkObject {
    bool     movement  = true;   // place, rotation and scale
    bool     animation = true;   // what the Animator plays, and its parameters
    uint32_t owner     = 0;      // the number of the player whose input it gets, see network::Player; 0 = the server's own
    bool     stays     = false;  // when the owner leaves, it belongs to the server again; otherwise it is removed

    bool operator==(const NetworkObject&) const = default;
};

// The entity is a part of a copy of a prefab; see Prefabs.h.
struct PrefabPart {
    std::string file;      // absolute, UTF-8; only of the top of a copy
    EntityId    part = 0;  // its number in the file

    // Only while the file is missing, so that saving the scene doesn't lose them: what differs from it, and parts that were deleted.
    std::string           changes;
    std::vector<EntityId> removed;

    bool operator==(const PrefabPart&) const = default;
};

// What is beneath the entity is only there while the camera or a player is near, so that a world can be larger than what fits into memory. The editor
// always shows everything; see Areas for what happens in a game.
struct Area {
    float distance = 150.0f;  // metres from the outermost things in it

    bool operator==(const Area&) const = default;
};

// Puts the material of the entity onto the surfaces within its box, seen along -Z: dirt, signs, cracks, markings on a road. It needs no mesh, and
// its color map says with its opacity where something is. If it is attached to something that moves, it only covers that; see Decals.h.
struct Decal {
    float opacity  = 1.0f;
    float angle    = 70.0f;  // degrees: surfaces that are turned away further are not covered, such as the sides of a box on whose top it is
    float distance = 0.0f;   // metres from which on it is not seen; 0 = never
    int   order    = 0;      // higher ones cover lower ones
    bool  moving   = false;  // also covers whatever moves through its box

    bool operator==(const Decal&) const = default;
};

// What the entity is, for games to find all of a kind: "enemy", "pickup".
struct Tags {
    std::vector<std::string> names;  // each once

    bool has(const std::string& name) const { return std::find(names.begin(), names.end(), name) != names.end(); }
    void add(const std::string& name) { if (!name.empty() && !has(name)) names.push_back(name); }

    bool operator==(const Tags&) const = default;
};

// In the editor, neither the entity nor what is beneath it can be selected in the viewport, changed or deleted, by agents either, until the user
// unlocks it. Games don't care.
struct Locked {
    static constexpr size_t page_size = 256;  // so that EnTT treats it like the others, although it has no values

    bool operator==(const Locked&) const = default;
};

// Neither the entity nor what is beneath it is drawn in the editor, nor can it be clicked there, so that it is not in the way. Games show it, and
// so do pictures from the cameras of the scene.
struct Hidden {
    static constexpr size_t page_size = 256;

    bool operator==(const Hidden&) const = default;
};

template <typename... C>
struct ComponentList {
    using Optionals = std::tuple<std::optional<C>...>;

    // Calls f.operator()<C>() for each component type.
    template <typename F>
    static void forEach(F&& f) { (f.template operator()<C>(), ...); }
};

// All optional components.
using Components = ComponentList<MeshRenderer, Surface, Light, RigidBody, Joint, PlayerController, Navigator, GameCamera, Animator, BoneAttachment, AudioSource, AudioListener, UiElement, ParticleEmitter, Terrain, Scripts, NetworkObject, PrefabPart, Area, Decal, Tags, Locked, Hidden>;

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
    if (auto& camera = e.get<GameCamera>(); camera) {
        if (camera->target) f(camera->target);
        if (camera->focus) f(camera->focus);
    }
    if (auto& scripts = e.get<Scripts>()) {
        for (ScriptFile& file : scripts->files) for (auto& [name, value] : file.values) {
            if (auto* ref = std::get_if<EntityRef>(&value); ref && ref->id) f(ref->id);
            if (auto* list = std::get_if<ScriptList>(&value)) for (ScriptItem& item : list->items) if (auto* ref = std::get_if<EntityRef>(&item); ref && ref->id) f(ref->id);
        }
    }
    if (auto& joint = e.get<Joint>(); joint && joint->target) f(joint->target);
    if (auto& navigator = e.get<Navigator>(); navigator && navigator->target) f(navigator->target);
    if (auto& animator = e.get<Animator>()) for (AnimationIk& ik : animator->ik) if (ik.target) f(ik.target);
}

enum class TextureSlot : int { Color, Normal, MetallicRoughness, Occlusion, Emissive, Count };  // a TerrainLayer has the first three

inline bool                isColor(TextureSlot slot) { return slot == TextureSlot::Color || slot == TextureSlot::Emissive; }  // sRGB

const char*                textureSlotName(TextureSlot slot);
Surface::TextureRef&       textureRef(Surface& s, TextureSlot slot);
const Surface::TextureRef& textureRef(const Surface& s, TextureSlot slot);
// Guesses from the file name, e.g. "wood_normal.png".
TextureSlot guessTextureSlot(const std::string& path);
// Assigns a texture and neutralises the values it is multiplied with. An empty path removes it.
// Returns false with `error` set if the file cannot be loaded; the surface is then unchanged.
bool assignTexture(Surface& s, TextureSlot slot, const std::string& path, std::string& error);
bool assignTexture(TerrainLayer& layer, TextureSlot slot, const std::string& path, std::string& error);
const Surface::TextureRef& textureRef(const TerrainLayer& layer, TextureSlot slot);
