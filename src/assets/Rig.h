#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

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
    std::vector<float> times;   // seconds, increasing
    std::vector<float> values;  // for each time as many as the property has; cubic: tangent in, value, tangent out
};

struct AnimationClip {
    std::string                   name;  // unique
    float                         duration = 0.0f;
    std::vector<AnimationChannel> channels;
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
