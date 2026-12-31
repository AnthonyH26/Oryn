#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <memory>
#include <string>
#include <vector>

// A node of a model file: a bone, or a part that can move.
struct RigNode {
    std::string name;         // unique
    int         parent = -1;  // comes before its children
    glm::vec3   position{0.0f};
    glm::quat   rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3   scale{1.0f};
};

// What vertices follow: a node, and where it was when they were attached.
struct RigJoint {
    int       node = 0;
    glm::mat4 inverseBind{1.0f};
    glm::vec3 center{0.0f};  // sphere around its vertices, relative to the joint
    float     radius = 0.0f;
};

// The change of one property of one node over time.
struct AnimationChannel {
    enum class Path : int { Position, Rotation, Scale, Morphs };
    enum class Mode : int { Step, Linear, Cubic };

    int                node = 0;
    Path               path = Path::Position;
    Mode               mode = Mode::Linear;
    std::shared_ptr<const std::vector<float>> times;  // seconds, increasing; often the same for many channels
    std::vector<float> values;  // for each time as many as the property has; cubic: tangent in, value, tangent out
};

struct AnimationClip {
    std::string                   name;  // unique
    float                         duration = 0.0f;
    std::shared_ptr<const std::vector<AnimationChannel>> channels;  // shared by all rigs that have the clip

    // For root motion: the node that carries the character away, if one does, and its way over the ground.
    int                    mover = -1;
    glm::vec2              start{0.0f};  // x and z of the mover at the start
    std::vector<glm::vec3> path;  // x, z and angle around y at equal intervals, relative to the start; in the space of the file
};

// How a model can move. Empty for models that cannot.
struct Rig {
    std::vector<RigNode>       nodes;
    std::vector<RigJoint>      joints;
    std::vector<AnimationClip> clips;
    std::vector<std::string>   morphs;         // names of the morph targets of all meshes
    std::vector<float>         morphDefaults;  // their weights
    std::vector<int>           firstMorph;     // of each node, into `morphs`; -1 = none
    glm::mat4                  toModel{1.0f};  // from the space of the file to that of the normalised mesh

    bool empty() const { return nodes.empty(); }
    int  findNode(const std::string& name) const;  // -1 if there is none
    int  findClip(const std::string& name) const;
    int  findMorph(const std::string& name) const;
};

namespace clips {

// Value of a channel at a time. `components` is 3 for positions and scales, 4 for rotations.
void sample(const AnimationChannel& channel, float time, size_t components, float* out);
// The same for many channels at the same time: `at` keeps where that is, as most of them have the same times.
struct Moment {
    const std::vector<float>* times = nullptr;
    size_t                    a = 0, b = 0;  // keys before and after
    float                     span = 0.0f, t = 0.0f;
};
void sample(const AnimationChannel& channel, float time, size_t components, float* out, Moment& at);
// Leaves out what does not change anything, and keeps only one key of what is constant. Works out `mover` and `path`.
AnimationClip finish(const Rig& rig, std::string name, float duration, std::vector<AnimationChannel> channels);
// The clip for another rig, whose bones have the same names. Positions are adapted to its size. `matched` is how many
// of the bones that the clip moves were found, and `moved` how many there are.
AnimationClip fit(const Rig& from, const AnimationClip& clip, const Rig& to, int& matched, int& moved);
// Of the character over the ground, in metres of the file per second: by its root motion, or else by how its feet push it.
float speed(const Rig& rig, const AnimationClip& clip);

}  // namespace clips
