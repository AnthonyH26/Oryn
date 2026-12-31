#include "assets/Rig.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace {

using Path = AnimationChannel::Path;
using Mode = AnimationChannel::Mode;

glm::quat toQuat(const float* v) { return glm::quat(v[3], v[0], v[1], v[2]); }

struct Node {
    glm::vec3 position;
    glm::quat rotation;
    glm::vec3 scale;
};

// All nodes in the space of the file, from the top down. Only for preparing clips; the animation system has its own.
std::vector<glm::mat4> globals(const Rig& rig, const std::vector<AnimationChannel>* channels, float time) {
    std::vector<Node> nodes;
    for (const RigNode& n : rig.nodes) nodes.push_back({n.position, n.rotation, n.scale});
    if (channels) {
        float v[4];
        for (const AnimationChannel& c : *channels) {
            if (c.path == Path::Morphs) continue;
            Node& n = nodes[static_cast<size_t>(c.node)];
            clips::sample(c, time, c.path == Path::Rotation ? 4 : 3, v);
            if (c.path == Path::Position) n.position = {v[0], v[1], v[2]};
            else if (c.path == Path::Scale) n.scale = {v[0], v[1], v[2]};
            else if (const glm::quat q = toQuat(v); glm::length(q) > 1e-6f) n.rotation = glm::normalize(q);
        }
    }
    std::vector<glm::mat4> out(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        glm::mat4 m = glm::mat4_cast(nodes[i].rotation);
        for (int k = 0; k < 3; ++k) m[k] *= nodes[i].scale[k];
        m[3]             = glm::vec4(nodes[i].position, 1.0f);
        const int parent = rig.nodes[i].parent;
        out[i]           = parent < 0 ? m : out[static_cast<size_t>(parent)] * m;
    }
    return out;
}

// How many joints move along with each node.
std::vector<int> carriedJoints(const Rig& rig) {
    std::vector<char> joint(rig.nodes.size(), 0);
    for (const RigJoint& j : rig.joints) joint[static_cast<size_t>(j.node)] = 1;
    std::vector<int> count(joint.begin(), joint.end());
    for (size_t i = rig.nodes.size(); i-- > 0;) if (rig.nodes[i].parent >= 0) count[static_cast<size_t>(rig.nodes[i].parent)] += count[i];
    return count;
}

float sizeOf(const std::vector<glm::mat4>& nodes) {
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const glm::mat4& m : nodes) lo = glm::min(lo, glm::vec3(m[3])), hi = glm::max(hi, glm::vec3(m[3]));
    return nodes.empty() ? 0.0f : glm::length(hi - lo);
}

// The angle around y between two orientations.
float turnBetween(const glm::mat4& a, const glm::mat4& b) {
    auto rotation = [](const glm::mat4& m) {
        glm::mat3 r(m);
        for (int k = 0; k < 3; ++k) r[k] /= std::max(glm::length(r[k]), 1e-12f);
        return r;
    };
    const glm::quat q = glm::quat_cast(rotation(b) * glm::transpose(rotation(a)));
    return 2.0f * std::atan2(q.y, q.w);
}

// A clip carries the character away if the topmost joint that holds most of it, or a node above that, ends in another place
// than it starts. If a skeleton has a root of its own, its hips may shift, as for sitting down, without that being travel.
void findPath(const Rig& rig, AnimationClip& clip) {
    clip.mover = -1;
    clip.path.clear();
    if (rig.joints.empty() || clip.duration <= 0.0f) return;
    const auto  first = globals(rig, clip.channels.get(), 0.0f), last = globals(rig, clip.channels.get(), clip.duration);
    const auto  carried = carriedJoints(rig);
    const float size    = std::max(sizeOf(globals(rig, nullptr, 0.0f)), 1e-6f);
    bool        root    = false;  // whether that joint has been reached
    for (size_t i = 0; i < rig.nodes.size() && clip.mover < 0 && !root; ++i) {
        if (static_cast<size_t>(carried[i]) * 2 <= rig.joints.size()) continue;
        root = std::any_of(rig.joints.begin(), rig.joints.end(), [&](const RigJoint& j) { return j.node == static_cast<int>(i); });
        const glm::vec3 way = glm::vec3(last[i][3] - first[i][3]);
        const float     turn = std::remainder(turnBetween(first[i], last[i]), glm::two_pi<float>());
        // Upright at both ends; otherwise, falling over would count as turning.
        const bool upright = glm::dot(glm::normalize(glm::mat3(last[i]) * glm::transpose(glm::mat3(first[i])) * glm::vec3(0, 1, 0)), glm::vec3(0, 1, 0)) > 0.95f;
        if (glm::length(glm::vec2(way.x, way.z)) > 0.05f * size || (upright && std::abs(turn) > glm::radians(5.0f))) clip.mover = static_cast<int>(i);
    }
    if (clip.mover < 0) return;
    const auto  mover = static_cast<size_t>(clip.mover);
    clip.start        = {first[mover][3].x, first[mover][3].z};
    const int   steps = std::clamp(static_cast<int>(std::ceil(clip.duration * 60.0f)), 1, 60 * 60);
    glm::mat4   before = first[mover];
    glm::vec3   at(0.0f);
    float       largestTurn = 0.0f;
    for (int k = 0; k <= steps; ++k) {
        const glm::mat4 now = globals(rig, clip.channels.get(), clip.duration * static_cast<float>(k) / static_cast<float>(steps))[mover];
        at.z += std::remainder(turnBetween(before, now), glm::two_pi<float>());
        at.x = now[3].x - first[mover][3].x;
        at.y = now[3].z - first[mover][3].z;
        largestTurn = std::max(largestTurn, std::abs(at.z));
        clip.path.push_back(at);
        before = now;
    }
    // Hips sway while walking. Only what is left at the end is a turn.
    if (std::abs(clip.path.back().z) < glm::radians(5.0f)) for (glm::vec3& p : clip.path) p.z = 0.0f;
}

// Bones have the same name, apart from upper and lower case, separators and what stands before a colon: "mixamorig:LeftArm".
std::string plainName(const std::string& name) {
    std::string  out;
    const size_t colon = name.rfind(':');
    for (size_t i = colon == std::string::npos ? 0 : colon + 1; i < name.size(); ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (std::isalnum(c) || c >= 128) out += static_cast<char>(std::tolower(c));
    }
    return out;
}

}  // namespace

void clips::sample(const AnimationChannel& c, float time, size_t components, float* out) {
    Moment at;
    sample(c, time, components, out, at);
}

void clips::sample(const AnimationChannel& c, float time, size_t components, float* out, Moment& at) {
    if (at.times != c.times.get()) {
        const std::vector<float>& times = *c.times;
        const size_t next = times.size() == 1 ? 0 : static_cast<size_t>(std::upper_bound(times.begin(), times.end(), time) - times.begin());
        at.times = &times;
        at.a     = next == 0 ? 0 : next - 1;
        at.b     = time <= times[at.a] ? at.a : std::min(next, times.size() - 1);
        at.span  = times[at.b] - times[at.a];
        at.t     = at.span > 0.0f ? (time - times[at.a]) / at.span : 1.0f;
    }
    const size_t a = at.a, b = at.b, stride = components * (c.mode == Mode::Cubic ? 3 : 1), middle = c.mode == Mode::Cubic ? components : 0;
    const float* va = &c.values[a * stride + middle];
    if (a == b || c.mode == Mode::Step) {
        std::copy(va, va + components, out);
        return;
    }
    const float* vb   = &c.values[b * stride + middle];
    const float  span = at.span, t = at.t;
    if (c.mode == Mode::Cubic) {
        const float *leave = va + components, *arrive = vb - components, t2 = t * t, t3 = t2 * t;
        for (size_t i = 0; i < components; ++i) {
            out[i] = (2 * t3 - 3 * t2 + 1) * va[i] + (t3 - 2 * t2 + t) * span * leave[i] + (3 * t2 - 2 * t3) * vb[i] + (t3 - t2) * span * arrive[i];
        }
    } else if (c.path == Path::Rotation) {
        // Keys are mostly so close that the straight way between them is as good as the arc. The caller normalises.
        const float d = va[0] * vb[0] + va[1] * vb[1] + va[2] * vb[2] + va[3] * vb[3];
        if (std::abs(d) > 0.995f) {
            const float s = d < 0.0f ? -t : t;
            for (size_t i = 0; i < 4; ++i) out[i] = va[i] * (1.0f - t) + vb[i] * s;
            return;
        }
        const glm::quat q = glm::slerp(toQuat(va), toQuat(vb), t);
        out[0] = q.x, out[1] = q.y, out[2] = q.z, out[3] = q.w;
    } else {
        for (size_t i = 0; i < components; ++i) out[i] = va[i] + (vb[i] - va[i]) * t;
    }
}

AnimationClip clips::finish(const Rig& rig, std::string name, float duration, std::vector<AnimationChannel> channels) {
    static const auto kOnce = std::make_shared<const std::vector<float>>(1, 0.0f);
    // Reduces what is constant to one key; true if even that makes no difference.
    auto needless = [&](AnimationChannel& c) {
        const size_t groups = c.mode == Mode::Cubic ? 3 : 1, keys = c.times->size();
        const size_t components = c.path == Path::Morphs ? c.values.size() / keys / groups : c.path == Path::Rotation ? 4 : 3;
        const float* first      = &c.values[components * (groups == 3 ? 1 : 0)];
        float        extent     = 1e-3f;  // positions can be in any unit
        if (c.path == Path::Position) for (size_t i = 0; i < 3; ++i) extent = std::max(extent, std::abs(first[i]));
        const float  tolerance = c.path == Path::Position ? extent * 1e-5f : 1e-5f;
        bool         constant  = true;
        for (size_t k = 0; k < keys && constant; ++k) {
            const float* key = &c.values[k * components * groups];
            for (size_t i = 0; i < components * groups && constant; ++i) {
                const bool value = groups == 1 || i / components == 1;
                constant         = std::abs(key[i] - (value ? first[i % components] : 0.0f)) <= tolerance;
            }
        }
        if (!constant) return false;
        std::vector<float> value(first, first + components);
        c.values = std::move(value);
        c.times  = kOnce;
        c.mode   = Mode::Step;
        // The same as without the channel?
        const RigNode& n = rig.nodes[static_cast<size_t>(c.node)];
        auto same = [&](const glm::vec3& rest) { return glm::all(glm::lessThanEqual(glm::abs(rest - glm::vec3(c.values[0], c.values[1], c.values[2])), glm::vec3(tolerance))); };
        if (c.path == Path::Position) return same(n.position);
        if (c.path == Path::Scale) return same(n.scale);
        if (c.path == Path::Rotation) return std::abs(glm::dot(toQuat(c.values.data()), n.rotation)) > 1.0f - 1e-7f;
        return false;
    };
    std::vector<AnimationChannel> kept;
    for (AnimationChannel& c : channels) if (!needless(c)) kept.push_back(std::move(c));
    AnimationClip clip;
    clip.name     = std::move(name);
    clip.duration = duration;
    clip.channels = std::make_shared<const std::vector<AnimationChannel>>(std::move(kept));
    findPath(rig, clip);
    return clip;
}

AnimationClip clips::fit(const Rig& from, const AnimationClip& clip, const Rig& to, int& matched, int& moved) {
    std::unordered_map<std::string, int> exact, plain;
    for (size_t i = to.nodes.size(); i-- > 0;) {  // the first of several wins
        exact[to.nodes[i].name]            = static_cast<int>(i);
        plain[plainName(to.nodes[i].name)] = static_cast<int>(i);
    }
    std::vector<int> target(from.nodes.size(), -1);
    float            lengthFrom = 0.0f, lengthTo = 0.0f;
    for (size_t i = 0; i < target.size(); ++i) {
        if (const auto it = exact.find(from.nodes[i].name); it != exact.end()) target[i] = it->second;
        else if (const auto p = plain.find(plainName(from.nodes[i].name)); p != plain.end()) target[i] = p->second;
        if (target[i] < 0) continue;
        lengthFrom += glm::length(from.nodes[i].position);
        lengthTo += glm::length(to.nodes[static_cast<size_t>(target[i])].position);
    }
    const float ratio = lengthFrom > 1e-6f && lengthTo > 1e-6f ? lengthTo / lengthFrom : 1.0f;

    std::vector<char>             seen(from.nodes.size(), 0);
    std::vector<AnimationChannel> channels;
    matched = moved = 0;
    for (const AnimationChannel& c : *clip.channels) {
        const auto source = static_cast<size_t>(c.node);
        const int  node   = target[source];
        if (!seen[source]) {
            seen[source] = 1;
            ++moved;
            matched += node >= 0;
        }
        if (node < 0) continue;
        const RigNode &a = from.nodes[source], &b = to.nodes[static_cast<size_t>(node)];
        AnimationChannel out = c;
        out.node             = node;
        const bool cubic     = c.mode == Mode::Cubic;
        if (c.path == Path::Position) {
            // Bones keep the lengths of the new skeleton; only the movement is taken over.
            for (size_t i = 0; i < out.values.size(); ++i) {
                const int  axis  = static_cast<int>(i % 3);
                const bool value = !cubic || i / 3 % 3 == 1;
                out.values[i]    = value ? b.position[axis] + (c.values[i] - a.position[axis]) * ratio : c.values[i] * ratio;
            }
        } else if (c.path == Path::Scale) {
            for (size_t i = 0; i < out.values.size(); ++i) {
                const int axis = static_cast<int>(i % 3);
                if (std::abs(a.scale[axis]) > 1e-6f) out.values[i] *= b.scale[axis] / a.scale[axis];
            }
        } else if (c.path == Path::Morphs) {
            // Only if it is the same face.
            const int    fromFirst = from.firstMorph[source], toFirst = to.firstMorph[static_cast<size_t>(node)];
            const size_t count     = c.values.size() / c.times->size() / (cubic ? 3 : 1);
            bool         same      = fromFirst >= 0 && toFirst >= 0;
            for (size_t i = 0; i < count && same; ++i) {
                const size_t x = static_cast<size_t>(fromFirst) + i, y = static_cast<size_t>(toFirst) + i;
                same = x < from.morphs.size() && y < to.morphs.size() && from.morphs[x] == to.morphs[y];
            }
            if (!same) continue;
        }
        channels.push_back(std::move(out));
    }
    return finish(to, clip.name, clip.duration, std::move(channels));
}

float clips::speed(const Rig& rig, const AnimationClip& clip) {
    if (clip.duration <= 0.0f || rig.nodes.empty()) return 0.0f;
    if (clip.mover >= 0) return glm::length(glm::vec2(clip.path.back())) / clip.duration;
    // The foot on the ground stays where it is, so in a clip that runs on the spot it goes backwards as fast as the character
    // should go forwards.
    // A root on the floor is no foot: it holds everything.
    const auto        carried = carriedJoints(rig);
    std::vector<char> joint(rig.nodes.size(), 0);
    for (const RigJoint& j : rig.joints) joint[static_cast<size_t>(j.node)] = static_cast<size_t>(carried[static_cast<size_t>(j.node)]) * 2 <= rig.joints.size();
    constexpr int                       kSteps = 48;
    std::vector<std::vector<glm::mat4>> poses;
    for (int k = 0; k <= kSteps; ++k) poses.push_back(globals(rig, clip.channels.get(), clip.duration * static_cast<float>(k) / kSteps));
    std::vector<std::pair<float, float>> steps;  // height and speed of the lowest joint
    const float        dt = clip.duration / kSteps;
    for (int k = 0; k < kSteps; ++k) {
        const auto &a = poses[static_cast<size_t>(k)], &b = poses[static_cast<size_t>(k) + 1];
        int         lowest = -1;
        for (size_t i = 0; i < a.size(); ++i) if (joint[i] && (lowest < 0 || a[i][3].y + b[i][3].y < a[static_cast<size_t>(lowest)][3].y + b[static_cast<size_t>(lowest)][3].y)) lowest = static_cast<int>(i);
        if (lowest < 0) return 0.0f;
        const glm::vec4 d = b[static_cast<size_t>(lowest)][3] - a[static_cast<size_t>(lowest)][3];
        steps.push_back({a[static_cast<size_t>(lowest)][3].y, glm::length(glm::vec2(d.x, d.z)) / dt});
    }
    // While running, both feet are in the air for a part of the time.
    const float        ground = std::min_element(steps.begin(), steps.end())->first, near = 0.02f * sizeOf(globals(rig, nullptr, 0.0f));
    std::vector<float> speeds;
    for (const auto& [height, speed] : steps) if (height <= ground + near) speeds.push_back(speed);
    const auto middle = speeds.begin() + static_cast<std::ptrdiff_t>(speeds.size() / 2);
    std::nth_element(speeds.begin(), middle, speeds.end());
    return *middle;
}
