#pragma once

#include "assets/Rig.h"
#include "scene/Components.h"
#include "scene/Scene.h"

#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

// The pose of a model that moves, for drawing and for what is attached to it. Not saved, and only made by the functions
// below; without one, a model is shown as it was imported.
struct AnimationPose {
    int                    modelId = -1, version = 0;  // of the asset it was made for
    std::vector<glm::mat4> nodes;    // from each node to the normalised mesh
    std::vector<glm::vec4> palette;  // for the GPU, see vertex.glsl: a header, 3 rows for each joint, then the morph weights
    std::vector<float>     morphs;
    float                  radius = 0.0f;  // around the origin of the mesh, for everything that it covers
    uint64_t               hash   = 0;     // of the palette

    bool fits(const MeshRenderer& mesh) const;  // false if the model has changed since
};

// Moves models by their Animator components, which are state machines. Each layer plays one state, and fades to the next
// one when a transition applies. Runs on all cores.
namespace animation {

// What a running game knows. All functions must be safe to call from several threads.
struct Context {
    std::function<glm::vec3(entt::entity)>                                                            velocity;
    std::function<glm::vec2(entt::entity, const std::string&)>                                        input;   // value of an action
    std::function<std::optional<float>(const glm::vec3& from, float distance, entt::entity ignored)>  ground;  // height of what is below
    std::function<bool(entt::entity)>                                                                 grounded;
    std::function<bool(entt::entity)>                                                                 crouching;
    // Root motion: whether a body moves the entity, and what it should move by in this frame (in the world; radians around y).
    std::function<bool(entt::entity)>                                                                 carried;
    std::function<void(entt::entity, const glm::vec3& by, float turn)>                                push;
};
struct Fired {
    entt::entity entity;
    std::string  event;
};

void start(Scene& scene);  // everything from the beginning
// What plays where, by the ids of the entities; and back again, after start().
nlohmann::ordered_json save(const Scene& scene);
void                   restore(Scene& scene, const nlohmann::ordered_json& saved);
void update(Scene& scene, float deltaSeconds, const Context& context, std::vector<Fired>& fired,
            std::vector<entt::entity>* moved = nullptr);  // those whose transforms were changed by root motion
// Without a game: shows the pose with which each one starts, unless it is previewed.
void refresh(Scene& scene);

// Shows a state or clip at a time from 0 (start) to 1 (end), until endPreview() or the start of a game. False if there is none.
bool preview(Scene& scene, entt::entity e, const std::string& name, float phase);
void endPreview(Scene& scene, entt::entity e);
bool previewing(const Scene& scene, entt::entity e);

// While playing. A state, or a clip that belongs to no state. False if there is neither.
bool        play(Scene& scene, entt::entity e, const std::string& name, float fadeSeconds, size_t layer = 0);
std::string current(const Scene& scene, entt::entity e, size_t layer = 0);  // name of the state or clip; "" = none
bool        setParameter(Scene& scene, entt::entity e, const std::string& name, float value);  // triggers and bools: 0 or 1
float       parameter(const Scene& scene, entt::entity e, const std::string& name);

// For a RemoteEntity, whose states and parameters come from elsewhere: what plays, by layer.
struct Played {
    uint32_t    count = 0;   // changes whenever something else begins, or the same again
    int         state = -1;  // -1: the clip
    std::string clip;
    float       phase = 0.0f, fade = 0.0f;
    // Whether others can know by themselves that it begins: not if a script wanted it, nor if it depends on a parameter that a script sets.
    enum class Why : uint8_t { Known, Parameter, Asked } why = Why::Known;
};
std::vector<Played> played(const Scene& scene, entt::entity e);
void                follow(Scene& scene, entt::entity e, size_t layer, const Played& p);
std::vector<float>  parameters(const Scene& scene, entt::entity e);  // in the order of the Animator
void                setParameters(Scene& scene, entt::entity e, const std::vector<float>& values, bool all = true);  // or only those that scripts set

// Where a bone is in the world, without the scale of the bone.
std::optional<WorldTransform> bone(const Scene& scene, entt::entity e, const std::string& name);
// Positions of the vertices in the pose, in the space of the mesh.
std::vector<glm::vec3> positions(const MeshRenderer& mesh, const AnimationPose& pose);

const Rig* rigOf(const MeshRenderer* mesh);  // null if the model cannot move
const Rig* rigOf(const MeshRenderer* mesh, const Animator* animator);  // with the clips of the files that it uses
// Standing, walking, running and jumping by how the entity moves, with feet on the ground, for a model whose clips are
// named like that. `scale` is the size of the entity in metres per unit of the file. Nothing if there are no such clips.
std::optional<Animator> locomotion(const Rig& rig, float scale);
// Gives the entity that animator, keeping its clip files. False, without changing anything, if the model has no such clips.
bool setUpWalking(Scene& scene, entt::entity e);
// The same, and makes it a player that turns to where it walks, at a speed that suits the clips.
bool setUpPlayer(Scene& scene, entt::entity e);
bool setUpNavigator(Scene& scene, entt::entity e);  // the same for a Navigator
float      duration(const Rig& rig, const Animator& animator, const std::string& name);  // of a state or clip, in seconds
// What does not fit to the model or to itself, such as a clip that doesn't exist; "" if all is well.
std::string problem(const Animator& animator, const Rig* rig);

}  // namespace animation
