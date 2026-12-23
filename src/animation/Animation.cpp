#include "animation/Animation.h"

#include "core/Jobs.h"
#include "render/MeshLibrary.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

struct NodePose {
    glm::vec3 position;
    glm::quat rotation;
    glm::vec3 scale;
};
struct Pose {
    std::vector<NodePose> nodes;
    std::vector<float>    morphs;
};

// Names of a component looked up in the rig, once.
struct Resolved {
    struct Point {
        int       clip;
        glm::vec2 at;
    };
    struct State {
        std::vector<Point> points;  // one for a single clip; none = does nothing
        int                x = -1, y = -1;
    };
    struct Transition {
        int              from = -1, to = -1;  // from -1 = any
        std::vector<int> when;                // parameters
        bool             valid = false;
    };
    struct Layer {
        std::vector<State>      states;
        std::vector<Transition> transitions;
        std::vector<char>       mask;  // of nodes; empty = all
    };
    std::vector<Layer>                   layers;
    std::vector<int>                     ik;      // nodes
    std::vector<std::pair<int, float>>   morphs;  // and weights
    std::vector<int>                     marks;   // clips
};

// Something that plays in a layer. The first one fades out while those after it fade in.
struct Playing {
    int    state = -1;  // -1: the clip below
    int    clip  = -1;
    double phase = 0.0, before = 0.0;  // 1 = played once
    float  fade = 0.0f, faded = 0.0f;  // seconds in all, and so far
};

struct AnimatorState {
    Animator                          source;  // that the rest was made for
    int                               modelId = -1, version = 0;
    Resolved                          names;
    std::vector<std::vector<Playing>> layers;
    std::vector<float>                parameters;
    std::vector<float>                lift;       // of feet on the ground, smoothed
    std::vector<std::string>          fired;
    bool                              preview = false;
};

const AnimationState& stateOf(const Animator& a, size_t layer, int state) { return a.layers[layer].states[static_cast<size_t>(state)]; }

std::string displayName(const AnimationState& s, const Rig& rig) {
    if (!s.name.empty()) return s.name;
    if (!s.clip.empty()) return s.clip;
    return rig.clips.empty() || !s.points.empty() ? std::string() : rig.clips[0].name;
}

int findState(const Animator& a, size_t layer, const Rig& rig, const std::string& name) {
    const auto& states = a.layers[layer].states;
    for (size_t i = 0; i < states.size(); ++i) if (displayName(states[i], rig) == name) return static_cast<int>(i);
    return -1;
}

int findParameter(const Animator& a, const std::string& name) {
    for (size_t i = 0; i < a.parameters.size(); ++i) if (a.parameters[i].name == name) return static_cast<int>(i);
    return -1;
}

Resolved resolve(const Animator& a, const Rig& rig) {
    Resolved r;
    for (size_t l = 0; l < a.layers.size(); ++l) {
        const AnimationLayer& layer = a.layers[l];
        Resolved::Layer&      out   = r.layers.emplace_back();
        for (const AnimationState& s : layer.states) {
            Resolved::State& state = out.states.emplace_back();
            if (s.points.empty()) {
                const int clip = s.clip.empty() ? (l == 0 && !rig.clips.empty() ? 0 : -1) : rig.findClip(s.clip);
                if (clip >= 0) state.points.push_back({clip, {}});
                continue;
            }
            state.x = findParameter(a, s.blendX);
            state.y = findParameter(a, s.blendY);
            for (const auto& p : s.points) if (const int clip = rig.findClip(p.clip); clip >= 0) state.points.push_back({clip, p.at});
        }
        for (const AnimationTransition& t : layer.transitions) {
            Resolved::Transition& transition = out.transitions.emplace_back();
            transition.from  = t.from.empty() ? -1 : findState(a, l, rig, t.from);
            transition.to    = findState(a, l, rig, t.to);
            transition.valid = transition.to >= 0 && (t.from.empty() || transition.from >= 0);
            for (const AnimationCondition& c : t.when) {
                transition.when.push_back(findParameter(a, c.parameter));
                transition.valid &= transition.when.back() >= 0;
            }
        }
        if (layer.bone.empty()) continue;
        const int root = rig.findNode(layer.bone);
        out.mask.assign(rig.nodes.size(), 0);
        for (size_t n = 0; n < rig.nodes.size(); ++n) out.mask[n] = static_cast<int>(n) == root || (rig.nodes[n].parent >= 0 && out.mask[static_cast<size_t>(rig.nodes[n].parent)]);
    }
    for (const AnimationIk& ik : a.ik) r.ik.push_back(rig.findNode(ik.bone));
    for (const MorphWeight& m : a.morphs) if (const int i = rig.findMorph(m.name); i >= 0) r.morphs.emplace_back(i, m.weight);
    for (const AnimationMark& m : a.marks) r.marks.push_back(rig.findClip(m.clip));
    return r;
}

// Makes the state fit to the component and the model. Goes on playing if only values have changed.
void prepare(AnimatorState& s, const Animator& a, const MeshRenderer& mesh, const Rig& rig, int version) {
    if (s.modelId == mesh.modelId && s.version == version && s.source == a) return;
    const bool same = s.modelId == mesh.modelId && s.version == version && s.source.layers == a.layers;
    std::vector<float> parameters;
    for (const AnimationParameter& p : a.parameters) {
        const int old = findParameter(s.source, p.name);
        parameters.push_back(old >= 0 && s.source.parameters[static_cast<size_t>(old)] == p ? s.parameters[static_cast<size_t>(old)] : p.value);
    }
    s.parameters = std::move(parameters);
    s.names      = resolve(a, rig);
    if (!same) {
        s.layers.assign(a.layers.size(), {});
        for (size_t l = 0; l < a.layers.size(); ++l) if (!a.layers[l].states.empty()) s.layers[l].push_back({0});
    }
    s.lift.resize(a.ik.size(), 0.0f);
    s.source  = a;
    s.modelId = mesh.modelId;
    s.version = version;
}

// ---- Sampling ----

Pose defaultPose(const Rig& rig) {
    Pose p;
    p.nodes.reserve(rig.nodes.size());
    for (const RigNode& n : rig.nodes) p.nodes.push_back({n.position, n.rotation, n.scale});
    p.morphs = rig.morphDefaults;
    return p;
}

glm::quat toQuat(const float* v) { return glm::quat(v[3], v[0], v[1], v[2]); }

void sample(const AnimationChannel& c, float time, size_t components, float* out) {
    const size_t keys = c.times.size(), stride = components * (c.mode == AnimationChannel::Mode::Cubic ? 3 : 1), middle = c.mode == AnimationChannel::Mode::Cubic ? components : 0;
    const size_t next = static_cast<size_t>(std::upper_bound(c.times.begin(), c.times.end(), time) - c.times.begin());
    const size_t a = next == 0 ? 0 : next - 1, b = std::min(next, keys - 1);
    const float* va = &c.values[a * stride + middle];
    if (a == b || c.mode == AnimationChannel::Mode::Step || time <= c.times[a]) {
        std::copy(va, va + components, out);
        return;
    }
    const float* vb   = &c.values[b * stride + middle];
    const float  span = c.times[b] - c.times[a], t = span > 0.0f ? (time - c.times[a]) / span : 1.0f;
    if (c.mode == AnimationChannel::Mode::Cubic) {
        const float *leave = va + components, *arrive = vb - components, t2 = t * t, t3 = t2 * t;
        for (size_t i = 0; i < components; ++i) {
            out[i] = (2 * t3 - 3 * t2 + 1) * va[i] + (t3 - 2 * t2 + t) * span * leave[i] + (3 * t2 - 2 * t3) * vb[i] + (t3 - t2) * span * arrive[i];
        }
    } else if (c.path == AnimationChannel::Path::Rotation) {
        const glm::quat q = glm::slerp(toQuat(va), toQuat(vb), t);
        out[0] = q.x, out[1] = q.y, out[2] = q.z, out[3] = q.w;
    } else {
        for (size_t i = 0; i < components; ++i) out[i] = va[i] + (vb[i] - va[i]) * t;
    }
}

void sample(const Rig& rig, const AnimationClip& clip, float time, Pose& pose) {
    float v[4];
    for (const AnimationChannel& c : clip.channels) {
        NodePose& n = pose.nodes[static_cast<size_t>(c.node)];
        switch (c.path) {
            case AnimationChannel::Path::Position: sample(c, time, 3, v); n.position = {v[0], v[1], v[2]}; break;
            case AnimationChannel::Path::Scale: sample(c, time, 3, v); n.scale = {v[0], v[1], v[2]}; break;
            case AnimationChannel::Path::Rotation: {
                sample(c, time, 4, v);
                const glm::quat q = toQuat(v);
                const float     l = glm::length(q);
                if (l > 1e-6f) n.rotation = q / l;
                break;
            }
            case AnimationChannel::Path::Morphs: {
                const int    first = rig.firstMorph[static_cast<size_t>(c.node)];
                const size_t count = c.values.size() / c.times.size() / (c.mode == AnimationChannel::Mode::Cubic ? 3 : 1);
                if (first >= 0 && static_cast<size_t>(first) + count <= pose.morphs.size()) sample(c, time, count, &pose.morphs[static_cast<size_t>(first)]);
                break;
            }
        }
    }
}

glm::quat mix(const glm::quat& a, const glm::quat& b, float t) { return glm::slerp(a, b, t); }

void blend(Pose& a, const Pose& b, float t, const std::vector<char>& mask) {
    if (t <= 0.0f) return;
    for (size_t i = 0; i < a.nodes.size(); ++i) {
        if (!mask.empty() && !mask[i]) continue;
        a.nodes[i].position = glm::mix(a.nodes[i].position, b.nodes[i].position, t);
        a.nodes[i].rotation = mix(a.nodes[i].rotation, b.nodes[i].rotation, t);
        a.nodes[i].scale    = glm::mix(a.nodes[i].scale, b.nodes[i].scale, t);
    }
    for (size_t i = 0; mask.empty() && i < a.morphs.size(); ++i) a.morphs[i] = glm::mix(a.morphs[i], b.morphs[i], t);
}

// ---- State machine ----

struct Weighted {
    int   clip;
    float weight;
};

// Which clips a state plays, and how much of each (gradient band interpolation).
std::vector<Weighted> clipsOf(const Resolved::State& s, const std::vector<float>& parameters) {
    if (s.points.empty()) return {};
    if (s.points.size() == 1) return {{s.points[0].clip, 1.0f}};
    const glm::vec2 p(s.x >= 0 ? parameters[static_cast<size_t>(s.x)] : 0.0f, s.y >= 0 ? parameters[static_cast<size_t>(s.y)] : 0.0f);
    std::vector<Weighted> out;
    float                 sum = 0.0f;
    for (size_t i = 0; i < s.points.size(); ++i) {
        float w = 1.0f;
        for (size_t j = 0; j < s.points.size(); ++j) {
            const glm::vec2 d      = s.points[j].at - s.points[i].at;
            const float     length = glm::dot(d, d);
            if (i != j && length > 1e-10f) w = std::min(w, 1.0f - glm::dot(p - s.points[i].at, d) / length);
        }
        w = std::max(w, 0.0f);
        if (w > 0.0f) out.push_back({s.points[i].clip, w});
        sum += w;
    }
    for (Weighted& w : out) w.weight /= sum;
    return out;
}

std::vector<Weighted> clipsOf(const AnimatorState& s, size_t layer, const Playing& p) {
    if (p.state < 0) return {{p.clip, 1.0f}};
    return clipsOf(s.names.layers[layer].states[static_cast<size_t>(p.state)], s.parameters);
}

float durationOf(const Rig& rig, const std::vector<Weighted>& clips) {
    float d = 0.0f;
    for (const Weighted& w : clips) d += rig.clips[static_cast<size_t>(w.clip)].duration * w.weight;
    return d > 1e-4f ? d : 1.0f;
}

bool loops(const Animator& a, size_t layer, const Playing& p) { return p.state < 0 || stateOf(a, layer, p.state).loop; }

double shownPhase(double phase, bool loop) { return loop ? phase - std::floor(phase) : std::clamp(phase, 0.0, 1.0); }

void enter(std::vector<Playing>& layer, Playing next, float fade) {
    if (fade <= 0.0f) layer.clear();
    next.fade = fade;
    layer.push_back(next);
    if (layer.size() > 6) layer.erase(layer.begin());  // of many quick changes, the oldest hardly shows
}

void advance(AnimatorState& s, const Animator& a, const Rig& rig, float dt) {
    for (size_t l = 0; l < s.layers.size(); ++l) {
        std::vector<Playing>& layer = s.layers[l];
        if (layer.empty()) continue;
        for (Playing& p : layer) {
            const float speed = p.state < 0 ? 1.0f : stateOf(a, l, p.state).speed;
            p.before = p.phase;
            p.phase += static_cast<double>(dt * speed / durationOf(rig, clipsOf(s, l, p)));
            if (!loops(a, l, p)) p.phase = std::clamp(p.phase, 0.0, 1.0);
            p.faded += dt;
        }
        // What came before one that has faded in completely can no longer be seen.
        for (size_t i = layer.size(); i-- > 1;) {
            if (layer[i].faded < layer[i].fade) continue;
            layer.erase(layer.begin(), layer.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
        const Playing now = layer.back();
        // Marks of the clip that can be seen most.
        const std::vector<Weighted> clips = clipsOf(s, l, now);
        if (!clips.empty()) {
            const int  main     = std::max_element(clips.begin(), clips.end(), [](const Weighted& x, const Weighted& y) { return x.weight < y.weight; })->clip;
            const auto length   = static_cast<double>(std::max(rig.clips[static_cast<size_t>(main)].duration, 1e-4f));
            for (size_t m = 0; m < a.marks.size(); ++m) {
                if (s.names.marks[m] != main) continue;
                const double at = std::clamp(static_cast<double>(a.marks[m].time) / length, 0.0, 1.0);
                // One at the very start fires when the state is entered, too.
                const double from = now.before == 0.0 ? -1e-9 : now.before;
                const int    times = loops(a, l, now) ? static_cast<int>(std::floor(now.phase - at) - std::floor(from - at)) : (from < at && now.phase >= at ? 1 : 0);
                for (int k = 0; k < std::min(times, 4); ++k) s.fired.push_back(a.marks[m].name);
            }
        }
        // The first transition that applies.
        const auto& transitions = a.layers[l].transitions;
        for (size_t i = 0; i < transitions.size(); ++i) {
            const Resolved::Transition& r = s.names.layers[l].transitions[i];
            const AnimationTransition&  t = transitions[i];
            if (!r.valid || (r.from >= 0 ? r.from != now.state : r.to == now.state)) continue;
            if (t.exit >= 0.0f) {
                const auto exit = static_cast<double>(t.exit);
                const bool done = loops(a, l, now) && t.exit <= 1.0f ? std::floor(now.phase - exit) > std::floor(now.before - exit) : now.phase >= exit;
                if (!done) continue;
            }
            const bool all = std::equal(t.when.begin(), t.when.end(), r.when.begin(), [&](const AnimationCondition& c, int p) {
                const float v = s.parameters[static_cast<size_t>(p)];
                if (c.test == AnimationCondition::Test::Above) return v > c.value;
                if (c.test == AnimationCondition::Test::Below) return v < c.value;
                return (v != 0.0f) == (c.value != 0.0f);
            });
            if (!all) continue;
            for (const int p : r.when) if (a.parameters[static_cast<size_t>(p)].kind == AnimationParameter::Kind::Trigger) s.parameters[static_cast<size_t>(p)] = 0.0f;
            enter(layer, {r.to}, t.fade);
            break;
        }
    }
}

Pose evaluate(const AnimatorState& s, const Animator& a, const Rig& rig) {
    const Pose base = defaultPose(rig);
    Pose       pose = base;
    for (size_t l = 0; l < s.layers.size(); ++l) {
        Pose  mixed;
        float coverage = 0.0f;  // of the layer over those below
        for (size_t i = 0; i < s.layers[l].size(); ++i) {
            const Playing& p     = s.layers[l][i];
            const float    fade  = i == 0 || p.fade <= 0.0f ? 1.0f : std::clamp(p.faded / p.fade, 0.0f, 1.0f);
            const auto     clips = clipsOf(s, l, p);
            if (!clips.empty()) {
                Pose  own;
                float sum = 0.0f;
                for (const Weighted& w : clips) {
                    const AnimationClip& clip = rig.clips[static_cast<size_t>(w.clip)];
                    Pose                 one  = base;
                    sample(rig, clip, static_cast<float>(shownPhase(p.phase, loops(a, l, p))) * clip.duration, one);
                    sum += w.weight;
                    if (own.nodes.empty()) own = std::move(one);
                    else blend(own, one, w.weight / sum, {});
                }
                if (mixed.nodes.empty() || coverage <= 0.0f) mixed = std::move(own);
                else blend(mixed, own, fade, {});
            }
            coverage = glm::mix(coverage, clips.empty() ? 0.0f : 1.0f, fade);
        }
        if (!mixed.nodes.empty()) blend(pose, mixed, l == 0 ? 1.0f : coverage * std::clamp(a.layers[l].weight, 0.0f, 1.0f), s.names.layers[l].mask);
    }
    for (const auto& [morph, weight] : s.names.morphs) pose.morphs[static_cast<size_t>(morph)] = weight;
    return pose;
}

// ---- Inverse kinematics. Everything in the space of the file ----

// The shortest turn from one unit vector to another.
glm::quat between(const glm::vec3& from, const glm::vec3& to) {
    const float d = glm::dot(from, to);
    if (d < -0.9999f) return glm::angleAxis(glm::pi<float>(), glm::normalize(glm::cross(from, std::abs(from.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0))));
    const glm::vec3 c = glm::cross(from, to);
    return glm::normalize(glm::quat(1.0f + d, c.x, c.y, c.z));
}

struct Skeleton {
    const Rig&             rig;
    Pose&                  pose;
    std::vector<glm::mat4> global;
    std::vector<glm::quat> turn;  // rotation part of the above

    Skeleton(const Rig& r, Pose& p) : rig(r), pose(p), global(r.nodes.size()), turn(r.nodes.size()) { update(0); }

    void update(size_t from) {
        for (size_t i = from; i < rig.nodes.size(); ++i) {
            const NodePose& n = pose.nodes[i];
            glm::mat4       m = glm::mat4_cast(n.rotation);
            for (int c = 0; c < 3; ++c) m[c] *= n.scale[c];
            m[3] = glm::vec4(n.position, 1.0f);
            const int parent = rig.nodes[i].parent;
            global[i] = parent < 0 ? m : global[static_cast<size_t>(parent)] * m;
            turn[i]   = parent < 0 ? n.rotation : turn[static_cast<size_t>(parent)] * n.rotation;
        }
    }
    glm::vec3 at(int n) const { return glm::vec3(global[static_cast<size_t>(n)][3]); }
    int       parent(int n) const { return n < 0 ? -1 : rig.nodes[static_cast<size_t>(n)].parent; }
    // Gives a node this rotation in the space of the file. update() has to follow.
    void set(int n, const glm::quat& q) {
        const int p = parent(n);
        turn[static_cast<size_t>(n)] = glm::normalize(q);
        pose.nodes[static_cast<size_t>(n)].rotation = glm::normalize(p < 0 ? q : glm::conjugate(turn[static_cast<size_t>(p)]) * q);
    }

    void reach(int end, const glm::vec3& target, float weight) {
        const int middle = parent(end), root = parent(middle);
        if (root < 0 || weight <= 0.0f) return;
        const glm::vec3 a = at(root), b = at(middle), c = at(end), t = glm::mix(c, target, std::min(weight, 1.0f));
        const float     ab = glm::distance(a, b), bc = glm::distance(b, c);
        if (ab < 1e-6f || bc < 1e-6f || glm::distance(a, t) < 1e-6f || glm::distance(a, c) < 1e-6f) return;
        const float at = std::clamp(glm::distance(a, t), std::abs(ab - bc) + 1e-4f * ab, (ab + bc) * 0.9999f);
        auto        angle = [](const glm::vec3& x, const glm::vec3& y) { return std::acos(std::clamp(glm::dot(glm::normalize(x), glm::normalize(y)), -1.0f, 1.0f)); };
        glm::vec3   axis = glm::cross(c - a, b - a);
        if (glm::length(axis) < 1e-5f * ab * bc) axis = turn[static_cast<size_t>(middle)] * glm::vec3(1, 0, 0);  // a straight limb bends like most do
        axis = glm::normalize(axis);
        const float     wantedRoot   = std::acos(std::clamp((ab * ab + at * at - bc * bc) / (2.0f * ab * at), -1.0f, 1.0f));
        const float     wantedMiddle = std::acos(std::clamp((ab * ab + bc * bc - at * at) / (2.0f * ab * bc), -1.0f, 1.0f));
        const glm::quat bendRoot     = glm::angleAxis(wantedRoot - angle(c - a, b - a), axis);
        const glm::quat bendMiddle   = glm::angleAxis(wantedMiddle - angle(a - b, c - b), axis);
        const glm::quat aim          = between(glm::normalize(c - a), glm::normalize(t - a));
        const glm::quat keep         = turn[static_cast<size_t>(end)];
        const glm::quat newRoot      = aim * bendRoot * turn[static_cast<size_t>(root)];
        const glm::quat newMiddle    = aim * bendRoot * bendMiddle * turn[static_cast<size_t>(middle)];
        set(root, newRoot);
        update(static_cast<size_t>(root) + 1);
        set(middle, newMiddle);
        update(static_cast<size_t>(middle) + 1);
        set(end, keep);
        update(static_cast<size_t>(root));
    }

    // Models look along +Z in glTF files.
    void look(int bone, const glm::vec3& target, float weight) {
        const glm::vec3 to = target - at(bone);
        if (glm::length(to) < 1e-6f || weight <= 0.0f) return;
        const glm::vec3 forward(0.0f, 0.0f, 1.0f), wanted = glm::normalize(to);
        const float     angle = std::acos(std::clamp(glm::dot(forward, wanted), -1.0f, 1.0f)), limit = glm::radians(75.0f);
        glm::vec3       axis = glm::cross(forward, wanted);
        axis                 = glm::length(axis) > 1e-5f ? glm::normalize(axis) : glm::vec3(0, 1, 0);
        set(bone, glm::angleAxis(std::min(angle, limit) * std::min(weight, 1.0f), axis) * turn[static_cast<size_t>(bone)]);
        update(static_cast<size_t>(bone));
    }
};

float largestScale(const glm::mat4& m) { return std::max({glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2]))}); }

void applyIk(Skeleton& bones, AnimatorState& s, const Animator& a, const Scene& scene, entt::entity e, float dt, const animation::Context* context) {
    if (a.ik.empty()) return;
    const glm::mat4 toWorld = scene.world(e).matrix() * bones.rig.toModel, toFile = glm::inverse(toWorld);
    const float     size = largestScale(toWorld);
    for (size_t i = 0; i < a.ik.size(); ++i) {
        const AnimationIk& ik   = a.ik[i];
        const int          bone = s.names.ik[i];
        if (bone < 0) continue;
        if (ik.kind == AnimationIk::Kind::Ground) {
            const int root = bones.parent(bones.parent(bone));
            if (!context || !context->ground || root < 0) continue;
            const float     leg  = (glm::distance(bones.at(root), bones.at(bones.parent(bone))) + glm::distance(bones.at(bones.parent(bone)), bones.at(bone))) * size;
            const glm::vec3 foot = glm::vec3(toWorld * glm::vec4(bones.at(bone), 1.0f));
            // Animations are made for a floor at the height of the origin of the file.
            const float floor  = (toWorld * glm::vec4(bones.at(bone).x, 0.0f, bones.at(bone).z, 1.0f)).y;
            const auto  below  = context->ground({foot.x, floor + leg * 0.6f, foot.z}, leg * 1.2f, e);
            const float wanted = below ? std::clamp(*below - floor, -leg * 0.6f, leg * 0.6f) : 0.0f;
            s.lift[i] += (wanted - s.lift[i]) * (1.0f - std::exp(-15.0f * dt));
            if (std::abs(s.lift[i]) > 1e-4f) bones.reach(bone, glm::vec3(toFile * glm::vec4(foot + glm::vec3(0.0f, s.lift[i], 0.0f), 1.0f)), ik.weight);
            continue;
        }
        const entt::entity target = ik.target ? scene.findById(ik.target) : entt::entity{entt::null};
        if (target == entt::null) continue;
        const glm::vec3 to = glm::vec3(toFile * glm::vec4(scene.world(target).position, 1.0f));
        if (ik.kind == AnimationIk::Kind::Reach) bones.reach(bone, to, ik.weight);
        else bones.look(bone, to, ik.weight);
    }
}

// ---- Result ----

void finish(const Rig& rig, const Skeleton& bones, const Pose& pose, const MeshRenderer& mesh, int version, AnimationPose& out) {
    out.modelId = mesh.modelId;
    out.version = version;
    out.morphs  = pose.morphs;
    out.nodes.resize(rig.nodes.size());
    for (size_t i = 0; i < rig.nodes.size(); ++i) out.nodes[i] = rig.toModel * bones.global[i];
    out.palette.assign(1 + rig.joints.size() * 3 + (pose.morphs.size() + 3) / 4, glm::vec4(0.0f));
    const auto weights = static_cast<uint32_t>(1 + rig.joints.size() * 3);
    std::memcpy(&out.palette[0].x, &weights, sizeof(weights));
    out.radius = 0.0f;
    for (size_t j = 0; j < rig.joints.size(); ++j) {
        const RigJoint& joint = rig.joints[j];
        const glm::mat4 node = out.nodes[static_cast<size_t>(joint.node)], m = node * joint.inverseBind, rows = glm::transpose(m);
        for (int r = 0; r < 3; ++r) out.palette[1 + j * 3 + static_cast<size_t>(r)] = rows[r];
        if (joint.radius > 0.0f) out.radius = std::max(out.radius, glm::length(glm::vec3(node * glm::vec4(joint.center, 1.0f))) + joint.radius * largestScale(node) * 1.05f);
    }
    if (!pose.morphs.empty()) std::memcpy(&out.palette[weights].x, pose.morphs.data(), pose.morphs.size() * sizeof(float));
    uint64_t       h    = 0xcbf29ce484222325ull;
    const auto*    data = reinterpret_cast<const unsigned char*>(out.palette.data());
    for (size_t i = 0; i < out.palette.size() * 2; ++i) {
        uint64_t word;
        std::memcpy(&word, data + i * 8, 8);
        h = (h ^ word) * 0x9e3779b97f4a7c15ull;
        h ^= h >> 32;
    }
    out.hash = h;
}

struct Item {
    entt::entity        entity;
    const MeshRenderer* mesh;
    const Animator*     animator;
    const Rig*          rig;
    int                 version;
    AnimatorState*      state;
    AnimationPose*      pose;
};

// All that can move, with room for their results. Nothing may be added to the registry while these are in use.
std::vector<Item> collect(Scene& scene) {
    entt::registry&           registry = scene.registry();
    std::vector<entt::entity> gone;
    for (const entt::entity e : registry.view<AnimationPose>()) if (!registry.all_of<Animator, MeshRenderer>(e) || !animation::rigOf(scene.find<MeshRenderer>(e))) gone.push_back(e);
    for (const entt::entity e : gone) registry.remove<AnimationPose, AnimatorState>(e);
    std::vector<Item> items;
    for (const auto [e, animator, mesh] : registry.view<const Animator, const MeshRenderer>().each()) {
        const Rig* rig = animation::rigOf(&mesh);
        if (!rig) continue;
        if (!registry.all_of<AnimatorState>(e)) registry.emplace<AnimatorState>(e);
        if (!registry.all_of<AnimationPose>(e)) registry.emplace<AnimationPose>(e);
        items.push_back({e, &mesh, &animator, rig, MeshLibrary::get(mesh.modelId).version, nullptr, nullptr});
    }
    for (Item& i : items) {
        i.state = &registry.get<AnimatorState>(i.entity);
        i.pose  = &registry.get<AnimationPose>(i.entity);
    }
    return items;
}

void show(const Item& i, const Scene& scene, float dt, const animation::Context* context) {
    Pose     pose = evaluate(*i.state, *i.animator, *i.rig);
    Skeleton bones(*i.rig, pose);
    applyIk(bones, *i.state, *i.animator, scene, i.entity, dt, context);
    finish(*i.rig, bones, pose, *i.mesh, i.version, *i.pose);
}

WorldTransform socketAt(const glm::mat4& m) {
    glm::mat3 turn(1.0f);
    for (int c = 0; c < 3; ++c) if (const float l = glm::length(glm::vec3(m[c])); l > 1e-12f) turn[c] = glm::vec3(m[c]) / l;
    if (glm::determinant(turn) < 0.0f) turn[0] = -turn[0];
    return {glm::vec3(m[3]), glm::normalize(glm::quat_cast(turn)), glm::vec3(1.0f)};
}

std::optional<WorldTransform> socketOf(const Scene& scene, entt::entity e, const std::string& bone) {
    const MeshRenderer* mesh = e == entt::null ? nullptr : scene.find<MeshRenderer>(e);
    const Rig*          rig  = animation::rigOf(mesh);
    const int           node = rig ? rig->findNode(bone) : -1;
    if (node < 0) return std::nullopt;
    if (const AnimationPose* pose = scene.find<AnimationPose>(e); pose && pose->fits(*mesh)) return socketAt(pose->nodes[static_cast<size_t>(node)]);
    // Not moving: as it was imported.
    glm::mat4 m(1.0f);
    for (int n = node; n >= 0; n = rig->nodes[static_cast<size_t>(n)].parent) {
        const RigNode& r = rig->nodes[static_cast<size_t>(n)];
        glm::mat4      l = glm::mat4_cast(r.rotation);
        for (int c = 0; c < 3; ++c) l[c] *= r.scale[c];
        l[3] = glm::vec4(r.position, 1.0f);
        m    = l * m;
    }
    return socketAt(rig->toModel * m);
}

void placeAttached(Scene& scene) {
    entt::registry&           registry = scene.registry();
    std::vector<entt::entity> gone;
    for (const entt::entity e : registry.view<BoneSocket>()) if (!registry.all_of<BoneAttachment>(e)) gone.push_back(e);
    for (const auto [e, attachment] : registry.view<const BoneAttachment>().each()) {
        const auto at = socketOf(scene, scene.parent(e), attachment.bone);
        if (at) registry.emplace_or_replace<BoneSocket>(e, *at);
        else gone.push_back(e);
    }
    for (const entt::entity e : gone) registry.remove<BoneSocket>(e);
}

}  // namespace

bool AnimationPose::fits(const MeshRenderer& mesh) const { return modelId >= 0 && mesh.modelId == modelId && MeshLibrary::get(modelId).version == version; }

const Rig* animation::rigOf(const MeshRenderer* mesh) {
    if (!mesh || mesh->modelId < 0) return nullptr;
    const Rig& rig = MeshLibrary::get(mesh->modelId).rig;
    return rig.empty() ? nullptr : &rig;
}

void animation::start(Scene& scene) { scene.registry().clear<AnimatorState>(); }

void animation::update(Scene& scene, float dt, const Context& context, std::vector<Fired>& fired) {
    const std::vector<Item> items = collect(scene);
    jobs::parallelFor(items.size(), 4, [&](size_t begin, size_t end) {
        for (size_t k = begin; k < end; ++k) {
            const Item&     i = items[k];
            AnimatorState&  s = *i.state;
            const Animator& a = *i.animator;
            s.preview = false;
            prepare(s, a, *i.mesh, *i.rig, i.version);
            for (size_t p = 0; p < a.parameters.size(); ++p) {
                const std::string& source = a.parameters[p].source;
                if (source.empty()) continue;
                float v = 0.0f;
                if (source.starts_with("input:")) {
                    const glm::vec2 value = context.input ? context.input(source.substr(6)) : glm::vec2(0.0f);
                    v                     = value.y == 0.0f ? value.x : glm::length(value);
                } else if (context.velocity) {
                    const glm::vec3 velocity = context.velocity(i.entity);
                    v                        = source == "verticalSpeed" ? velocity.y : glm::length(glm::vec2(velocity.x, velocity.z));
                }
                s.parameters[p] = v;
            }
            advance(s, a, *i.rig, dt);
            show(i, scene, dt, &context);
        }
    });
    for (const Item& i : items) {
        for (std::string& name : i.state->fired) fired.push_back({i.entity, std::move(name)});
        i.state->fired.clear();
    }
    std::stable_sort(fired.begin(), fired.end(), [&](const Fired& x, const Fired& y) { return scene.id(x.entity) < scene.id(y.entity); });
    placeAttached(scene);
}

void animation::refresh(Scene& scene) {
    const std::vector<Item> items = collect(scene);
    jobs::parallelFor(items.size(), 16, [&](size_t begin, size_t end) {
        for (size_t k = begin; k < end; ++k) {
            const Item&    i = items[k];
            AnimatorState& s = *i.state;
            if (s.preview && i.pose->fits(*i.mesh)) continue;
            // IK depends on other entities; everything else only on this one.
            if (i.animator->ik.empty() && i.pose->fits(*i.mesh) && s.modelId == i.mesh->modelId && s.source == *i.animator) continue;
            s = {};
            prepare(s, *i.animator, *i.mesh, *i.rig, i.version);
            show(i, scene, 0.0f, nullptr);
        }
    });
    placeAttached(scene);
}

bool animation::preview(Scene& scene, entt::entity e, const std::string& name, float phase) {
    const Rig*      rig = rigOf(scene.find<MeshRenderer>(e));
    const Animator* a   = scene.find<Animator>(e);
    if (!rig || !a) return false;
    for (const Item& i : collect(scene)) {
        if (i.entity != e) continue;
        AnimatorState s;
        prepare(s, *a, *i.mesh, *rig, i.version);
        Playing p;
        size_t  layer = 0;
        for (; layer < a->layers.size() && p.state < 0; ++layer) p.state = findState(*a, layer, *rig, name);
        if (p.state >= 0) --layer;
        else layer = 0, p.clip = rig->findClip(name);
        if (p.state < 0 && p.clip < 0) return false;
        if (s.layers.empty()) return false;
        p.phase = static_cast<double>(std::clamp(phase, 0.0f, 0.9999f));
        s.layers[layer] = {p};
        s.preview       = true;
        *i.state        = std::move(s);
        show(i, scene, 0.0f, nullptr);
    }
    placeAttached(scene);
    return true;
}

void animation::endPreview(Scene& scene, entt::entity e) {
    AnimatorState* s = scene.find<AnimatorState>(e);
    if (s && s->preview) scene.registry().remove<AnimatorState>(e);
}

bool animation::previewing(const Scene& scene, entt::entity e) {
    const AnimatorState* s = scene.find<AnimatorState>(e);
    return s && s->preview;
}

namespace {

// Of an entity in a running game, where it may just have been added or changed.
AnimatorState* ready(Scene& scene, entt::entity e) {
    const MeshRenderer* mesh = scene.find<MeshRenderer>(e);
    const Animator*     a    = scene.find<Animator>(e);
    const Rig*          rig  = animation::rigOf(mesh);
    if (!a || !rig) return nullptr;
    AnimatorState& s = scene.registry().get_or_emplace<AnimatorState>(e);
    prepare(s, *a, *mesh, *rig, MeshLibrary::get(mesh->modelId).version);
    return &s;
}

}  // namespace

bool animation::play(Scene& scene, entt::entity e, const std::string& name, float fade, size_t layer) {
    AnimatorState* s = ready(scene, e);
    if (!s || layer >= s->layers.size()) return false;
    const Rig& rig = *rigOf(scene.find<MeshRenderer>(e));
    Playing    p;
    p.state = findState(s->source, layer, rig, name);
    if (p.state < 0) p.clip = rig.findClip(name);
    if (p.state < 0 && p.clip < 0) return false;
    enter(s->layers[layer], p, fade);
    return true;
}

std::string animation::current(const Scene& scene, entt::entity e, size_t layer) {
    const AnimatorState* s   = scene.find<AnimatorState>(e);
    const Rig*           rig = rigOf(scene.find<MeshRenderer>(e));
    if (!s || !rig || layer >= s->layers.size() || s->layers[layer].empty()) return "";
    const Playing& p = s->layers[layer].back();
    return p.state >= 0 ? displayName(stateOf(s->source, layer, p.state), *rig) : rig->clips[static_cast<size_t>(p.clip)].name;
}

bool animation::setParameter(Scene& scene, entt::entity e, const std::string& name, float value) {
    AnimatorState* s = ready(scene, e);
    const int      i = s ? findParameter(s->source, name) : -1;
    if (i < 0) return false;
    s->parameters[static_cast<size_t>(i)] = value;
    return true;
}

float animation::parameter(const Scene& scene, entt::entity e, const std::string& name) {
    const AnimatorState* s = scene.find<AnimatorState>(e);
    const int            i = s ? findParameter(s->source, name) : -1;
    return i < 0 ? 0.0f : s->parameters[static_cast<size_t>(i)];
}

std::optional<WorldTransform> animation::bone(const Scene& scene, entt::entity e, const std::string& name) {
    const auto at = socketOf(scene, e, name);
    return at ? std::optional(scene.world(e) * *at) : std::nullopt;
}

std::vector<glm::vec3> animation::positions(const MeshRenderer& mesh, const AnimationPose& pose) {
    const MeshData&        data = mesh.mesh();
    std::vector<glm::vec3> out(data.skin.size());
    jobs::parallelFor(out.size(), 4096, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const SkinVertex& v = data.skin[i];
            glm::vec3         p = v.position;
            for (uint32_t m = 0; m < v.morphCount; ++m) p += data.morphs[v.firstMorph + m].position * pose.morphs[data.morphs[v.firstMorph + m].target];
            const uint16_t joints[] = {v.joints01[0], v.joints01[1], v.joints23[0], v.joints23[1]};
            glm::vec3      sum(0.0f);
            float          total = 0.0f;
            for (int k = 0; k < 4; ++k) {
                const float w = static_cast<float>(v.weights[k]);
                if (w == 0.0f) continue;
                const glm::vec4* rows = &pose.palette[1 + size_t(joints[k]) * 3];
                const glm::vec4  h(p, 1.0f);
                sum += w * glm::vec3(glm::dot(rows[0], h), glm::dot(rows[1], h), glm::dot(rows[2], h));
                total += w;
            }
            out[i] = total > 0.0f ? sum / total : sum;
        }
    });
    return out;
}

float animation::duration(const Rig& rig, const Animator& a, const std::string& name) {
    for (size_t l = 0; l < a.layers.size(); ++l) {
        const int state = findState(a, l, rig, name);
        if (state < 0) continue;
        const Resolved     r = resolve(a, rig);
        std::vector<float> parameters;
        for (const AnimationParameter& p : a.parameters) parameters.push_back(p.value);
        const float speed = std::abs(stateOf(a, l, state).speed);
        return durationOf(rig, clipsOf(r.layers[l].states[static_cast<size_t>(state)], parameters)) / std::max(speed, 0.01f);
    }
    const int clip = rig.findClip(name);
    return clip < 0 ? 0.0f : std::max(rig.clips[static_cast<size_t>(clip)].duration, 1e-4f);
}

std::string animation::problem(const Animator& a, const Rig* rig) {
    if (!rig) return "the model has no bones or moving parts";
    auto quoted = [](const std::string& s) { return "\"" + s + "\""; };
    auto known  = [&](const std::string& p) { return p.empty() || findParameter(a, p) >= 0; };
    for (const AnimationParameter& p : a.parameters) {
        if (p.name.empty()) return "a parameter has no name";
        if (!p.source.empty() && p.source != "speed" && p.source != "verticalSpeed" && !p.source.starts_with("input:")) return "the parameter " + quoted(p.name) + " has an unknown source";
    }
    for (size_t l = 0; l < a.layers.size(); ++l) {
        const AnimationLayer& layer = a.layers[l];
        if (!layer.bone.empty() && rig->findNode(layer.bone) < 0) return "the model has no bone " + quoted(layer.bone);
        for (const AnimationState& s : layer.states) {
            if (!s.clip.empty() && rig->findClip(s.clip) < 0) return "the model has no clip " + quoted(s.clip);
            if (!known(s.blendX) || !known(s.blendY)) return "the state " + quoted(displayName(s, *rig)) + " blends by a parameter that does not exist";
            for (const auto& p : s.points) if (rig->findClip(p.clip) < 0) return "the model has no clip " + quoted(p.clip);
        }
        for (const AnimationTransition& t : layer.transitions) {
            for (const std::string& name : {t.from, t.to}) {
                if (!name.empty() && findState(a, l, *rig, name) < 0) return "a transition refers to the state " + quoted(name) + ", which does not exist";
            }
            if (t.to.empty()) return "a transition leads nowhere";
            for (const AnimationCondition& c : t.when) if (findParameter(a, c.parameter) < 0) return "a transition refers to the parameter " + quoted(c.parameter) + ", which does not exist";
        }
    }
    for (const AnimationMark& m : a.marks) if (rig->findClip(m.clip) < 0) return "the model has no clip " + quoted(m.clip);
    for (const AnimationIk& ik : a.ik) {
        const int bone = rig->findNode(ik.bone);
        if (bone < 0) return "the model has no bone " + quoted(ik.bone);
        const int middle = rig->nodes[static_cast<size_t>(bone)].parent;
        if (ik.kind != AnimationIk::Kind::Look && (middle < 0 || rig->nodes[static_cast<size_t>(middle)].parent < 0)) return quoted(ik.bone) + " needs two bones above it";
    }
    for (const MorphWeight& m : a.morphs) if (rig->findMorph(m.name) < 0) return "the model has no morph target " + quoted(m.name);
    return "";
}
