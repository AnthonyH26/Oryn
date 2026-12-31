#include "animation/Animation.h"

#include "core/Jobs.h"
#include "core/Profile.h"
#include "render/MeshLibrary.h"
#include "scene/SceneJson.h"

#include <emmintrin.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_inverse.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>

namespace {

struct NodePose {
    glm::vec3 position;
    glm::quat rotation;
    glm::vec3 scale;
};
glm::mat4 matrixOf(const NodePose& n) {
    glm::mat4 m = glm::mat4_cast(n.rotation);
    for (int c = 0; c < 3; ++c) m[c] *= n.scale[c];
    m[3] = glm::vec4(n.position, 1.0f);
    return m;
}
// For matrices whose last row is 0 0 0 1. Every character needs a few hundred of these in each frame.
struct Columns {
    __m128 c[4];
    explicit Columns(const glm::mat4& m) { for (int i = 0; i < 4; ++i) c[i] = _mm_loadu_ps(&m[i].x); }
    __m128 times(const glm::vec4& v) const {
        return _mm_add_ps(_mm_add_ps(_mm_mul_ps(c[0], _mm_set1_ps(v.x)), _mm_mul_ps(c[1], _mm_set1_ps(v.y))), _mm_mul_ps(c[2], _mm_set1_ps(v.z)));
    }
    __m128 at(const glm::vec4& v) const { return _mm_add_ps(times(v), c[3]); }  // of a place
};
void combine(const Columns& a, const glm::mat4& b, glm::mat4& out) {
    for (int i = 0; i < 3; ++i) _mm_storeu_ps(&out[i].x, a.times(b[i]));
    _mm_storeu_ps(&out[3].x, a.at(b[3]));
}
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

// A movement over the ground: turns around y, then moves by x and z.
struct Travel {
    glm::vec2 by{0.0f};
    float     turn = 0.0f;
};

struct AnimatorState {
    Animator                          source;  // that the rest was made for
    int                               modelId = -1, version = 0, clipVersion = 0;
    const Rig*                        rig = nullptr;    // the model's, or the one with the clips of other files
    uint64_t                          generation = 0;   // of the MeshLibrary, for which `rig` is right
    Resolved                          names;
    std::vector<std::vector<Playing>> layers;
    std::vector<uint32_t>             entered;    // for each layer: how often something has begun to play
    std::vector<animation::Played::Why> why;      // and why it did the last time
    std::vector<float>                parameters;
    std::vector<float>                lift;       // of feet on the ground, smoothed
    std::vector<std::string>          fired;
    bool                              preview = false;
    Travel                            travel;            // of this frame, in the space of the file
    bool                              travels = false;  // whether something plays that leads somewhere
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

// A state at its start, which is the end of the clip if it is played once, backwards.
Playing starting(const Animator& a, size_t layer, int state) {
    const AnimationState& s = stateOf(a, layer, state);
    Playing               p{state};
    if (s.speed < 0.0f && !s.loop) p.phase = p.before = 1.0;
    return p;
}

// The model that moves, with all clips that it can play.
struct Source {
    const Rig* rig = nullptr;
    int        modelId = -1, version = 0, clipVersion = 0;
};

Source sourceOf(const MeshRenderer* mesh, const Animator* a) {
    const Rig* rig = animation::rigOf(mesh);
    if (!rig) return {};
    Source out{rig, mesh->modelId, MeshLibrary::get(mesh->modelId).version};
    if (!a || a->clipFiles.empty()) return out;
    const MeshLibrary::ClipSet* set = MeshLibrary::withClips(mesh->modelId, a->clipFiles);
    out.rig         = &set->rig;
    out.clipVersion = set->version;
    return out;
}

// Makes the state fit to the component and the model. Goes on playing if only values have changed.
void prepare(AnimatorState& s, const Animator& a, const Source& from) {
    s.rig        = from.rig;
    s.generation = MeshLibrary::generation();
    const bool model = s.modelId == from.modelId && s.version == from.version && s.clipVersion == from.clipVersion;
    if (model && s.source == a) return;
    const Rig& rig  = *from.rig;
    const bool same = model && s.source.layers == a.layers && s.source.clipFiles == a.clipFiles;
    std::vector<float> parameters;
    for (const AnimationParameter& p : a.parameters) {
        const int old = findParameter(s.source, p.name);
        parameters.push_back(old >= 0 && s.source.parameters[static_cast<size_t>(old)] == p ? s.parameters[static_cast<size_t>(old)] : p.value);
    }
    s.parameters = std::move(parameters);
    s.names      = resolve(a, rig);
    if (!same) {
        s.layers.assign(a.layers.size(), {});
        for (size_t l = 0; l < a.layers.size(); ++l) if (!a.layers[l].states.empty()) s.layers[l].push_back(starting(a, l, 0));
    }
    s.lift.resize(a.ik.size(), 0.0f);
    s.source      = a;
    s.modelId     = from.modelId;
    s.version     = from.version;
    s.clipVersion = from.clipVersion;
}

// ---- Sampling ----

glm::quat toQuat(const float* v) { return glm::quat(v[3], v[0], v[1], v[2]); }

// Memory that each thread uses again and again, so that posing thousands of characters allocates nothing.
struct Scratch {
    Pose                   pose, mixed, own, one;
    std::vector<glm::mat4> global;
    std::vector<glm::quat> turn;
};
Scratch& scratch() {
    thread_local Scratch s;
    return s;
}

void rest(const Rig& rig, Pose& p) {
    p.nodes.resize(rig.nodes.size());
    for (size_t i = 0; i < rig.nodes.size(); ++i) p.nodes[i] = {rig.nodes[i].position, rig.nodes[i].rotation, rig.nodes[i].scale};
    p.morphs = rig.morphDefaults;
}

void sample(const Rig& rig, const AnimationClip& clip, float time, Pose& pose) {
    float         v[4];
    clips::Moment at;
    for (const AnimationChannel& c : *clip.channels) {
        NodePose& n = pose.nodes[static_cast<size_t>(c.node)];
        switch (c.path) {
            case AnimationChannel::Path::Position: clips::sample(c, time, 3, v, at); n.position = {v[0], v[1], v[2]}; break;
            case AnimationChannel::Path::Scale: clips::sample(c, time, 3, v, at); n.scale = {v[0], v[1], v[2]}; break;
            case AnimationChannel::Path::Rotation: {
                clips::sample(c, time, 4, v, at);
                const glm::quat q = toQuat(v);
                const float     l = glm::length(q);
                if (l > 1e-6f) n.rotation = q / l;
                break;
            }
            case AnimationChannel::Path::Morphs: {
                const int    first = rig.firstMorph[static_cast<size_t>(c.node)];
                const size_t count = c.values.size() / c.times->size() / (c.mode == AnimationChannel::Mode::Cubic ? 3 : 1);
                if (first >= 0 && static_cast<size_t>(first) + count <= pose.morphs.size()) clips::sample(c, time, count, &pose.morphs[static_cast<size_t>(first)], at);
                break;
            }
        }
    }
}

// The arc is only needed for orientations that are far apart.
glm::quat mix(const glm::quat& a, const glm::quat& b, float t) {
    const float d = glm::dot(a, b);
    if (std::abs(d) < 0.98f) return glm::slerp(a, b, t);
    return glm::normalize(a * (1.0f - t) + b * (d < 0.0f ? -t : t));
}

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

// ---- Root motion ----

glm::vec2 turned(const glm::vec2& v, float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {v.x * c + v.y * s, v.y * c - v.x * s};
}
Travel operator*(const Travel& a, const Travel& b) { return {a.by + turned(b.by, a.turn), a.turn + b.turn}; }
Travel inverse(const Travel& a) { return {turned(-a.by, -a.turn), -a.turn}; }
Travel mix(const Travel& a, const Travel& b, float t) { return {glm::mix(a.by, b.by, t), glm::mix(a.turn, b.turn, t)}; }

// How far the clip has carried the character since its start.
Travel travelled(const AnimationClip& clip, double phase) {
    if (clip.path.empty()) return {};
    const float     at = std::clamp(static_cast<float>(phase), 0.0f, 1.0f) * static_cast<float>(clip.path.size() - 1);
    const size_t    i  = std::min(static_cast<size_t>(at), clip.path.size() - 1), next = std::min(i + 1, clip.path.size() - 1);
    const glm::vec3 p  = glm::mix(clip.path[i], clip.path[next], at - static_cast<float>(i));
    // Around where it stood at the start.
    return {clip.start + glm::vec2(p) - turned(clip.start, p.z), p.z};
}

Travel travelled(const AnimationClip& clip, double from, double to, bool loop) {
    if (clip.path.empty() || from == to) return {};
    if (!loop) return inverse(travelled(clip, from)) * travelled(clip, to);
    const double base = std::floor(from);
    auto         since = [&](double phase) {
        const int    rounds = std::clamp(static_cast<int>(std::floor(phase - base)), -8, 8);
        const Travel whole  = rounds < 0 ? inverse(travelled(clip, 1.0)) : travelled(clip, 1.0);
        Travel       t;
        for (int i = 0; i < std::abs(rounds); ++i) t = t * whole;
        return t * travelled(clip, phase - std::floor(phase));
    };
    return inverse(since(from)) * since(to);
}

// Leaves the character where the clip began.
void stayInPlace(const Rig& rig, const AnimationClip& clip, double phase, Pose& pose) {
    if (clip.mover < 0) return;
    NodePose&    n = pose.nodes[static_cast<size_t>(clip.mover)];
    const Travel t = travelled(clip, phase);
    glm::mat4    parent(1.0f);
    glm::quat    turn(1.0f, 0.0f, 0.0f, 0.0f);
    for (int p = rig.nodes[static_cast<size_t>(clip.mover)].parent; p >= 0; p = rig.nodes[static_cast<size_t>(p)].parent) {
        const NodePose& x = pose.nodes[static_cast<size_t>(p)];
        parent            = matrixOf(x) * parent;
        turn              = x.rotation * turn;
    }
    glm::vec3       at    = glm::vec3(parent * glm::vec4(n.position, 1.0f));
    const glm::vec2 moved = turned(glm::vec2(at.x, at.z) - t.by, -t.turn);
    at                    = {moved.x, at.y, moved.y};
    n.position            = glm::vec3(glm::affineInverse(parent) * glm::vec4(at, 1.0f));
    if (t.turn != 0.0f) n.rotation = glm::normalize(glm::conjugate(turn) * glm::angleAxis(-t.turn, glm::vec3(0, 1, 0)) * turn * n.rotation);
}

// ---- State machine ----

struct Weighted {
    int   clip;
    float weight;
};
struct Mix {  // of clips; more than these would not be told apart
    std::array<Weighted, 16> items;
    size_t                   count = 0;

    const Weighted* begin() const { return items.data(); }
    const Weighted* end() const { return items.data() + count; }
    bool            empty() const { return count == 0; }
};

// Which clips a state plays, and how much of each (gradient band interpolation).
Mix clipsOf(const Resolved::State& s, const std::vector<float>& parameters) {
    Mix out;
    if (s.points.empty()) return out;
    if (s.points.size() == 1) {
        out.items[out.count++] = {s.points[0].clip, 1.0f};
        return out;
    }
    const glm::vec2 p(s.x >= 0 ? parameters[static_cast<size_t>(s.x)] : 0.0f, s.y >= 0 ? parameters[static_cast<size_t>(s.y)] : 0.0f);
    float           sum = 0.0f;
    for (size_t i = 0; i < s.points.size() && out.count < out.items.size(); ++i) {
        float w = 1.0f;
        for (size_t j = 0; j < s.points.size(); ++j) {
            const glm::vec2 d      = s.points[j].at - s.points[i].at;
            const float     length = glm::dot(d, d);
            if (i != j && length > 1e-10f) w = std::min(w, 1.0f - glm::dot(p - s.points[i].at, d) / length);
        }
        w = std::max(w, 0.0f);
        if (w > 0.0f) out.items[out.count++] = {s.points[i].clip, w};
        sum += w;
    }
    for (size_t i = 0; i < out.count; ++i) out.items[i].weight /= sum;
    return out;
}

Mix clipsOf(const AnimatorState& s, size_t layer, const Playing& p) {
    if (p.state >= 0) return clipsOf(s.names.layers[layer].states[static_cast<size_t>(p.state)], s.parameters);
    Mix one;
    one.items[one.count++] = {p.clip, 1.0f};
    return one;
}

float durationOf(const Rig& rig, const Mix& clips) {
    float d = 0.0f;
    for (const Weighted& w : clips) d += rig.clips[static_cast<size_t>(w.clip)].duration * w.weight;
    return d > 1e-4f ? d : 1.0f;
}

bool loops(const Animator& a, size_t layer, const Playing& p) { return p.state < 0 || stateOf(a, layer, p.state).loop; }

double shownPhase(double phase, bool loop) { return loop ? phase - std::floor(phase) : std::clamp(phase, 0.0, 1.0); }

float fadeOf(const Playing& p, size_t index) { return index == 0 || p.fade <= 0.0f ? 1.0f : std::clamp(p.faded / p.fade, 0.0f, 1.0f); }

void enter(std::vector<Playing>& layer, Playing next, float fade) {
    if (fade <= 0.0f) layer.clear();
    next.fade = fade;
    layer.push_back(next);
    if (layer.size() > 6) layer.erase(layer.begin());  // of many quick changes, the oldest hardly shows
}

// Adds what the clips of a layer move the character in this frame, mixed in the same way as their poses.
void addTravel(AnimatorState& s, const Animator& a, const Rig& rig, size_t l) {
    if (!s.names.layers[l].mask.empty()) return;  // only a part of the body
    Travel mixed;
    float  coverage = 0.0f;
    bool   any = false, travels = false;
    for (size_t i = 0; i < s.layers[l].size(); ++i) {
        const Playing& p    = s.layers[l][i];
        const float    fade = fadeOf(p, i);
        const Mix      mix_ = clipsOf(s, l, p);
        if (!mix_.empty()) {
            Travel own;
            for (const Weighted& w : mix_) {
                const AnimationClip& clip = rig.clips[static_cast<size_t>(w.clip)];
                const Travel         t    = travelled(clip, p.before, p.phase, loops(a, l, p));
                own.by += t.by * w.weight;
                own.turn += t.turn * w.weight;
                travels |= clip.mover >= 0 && (loops(a, l, p) || p.phase != p.before);
            }
            mixed = any && coverage > 0.0f ? mix(mixed, own, fade) : own;
            any   = true;
        }
        coverage = glm::mix(coverage, mix_.empty() ? 0.0f : 1.0f, fade);
    }
    if (!any) return;
    const float weight = l == 0 ? 1.0f : coverage * std::clamp(a.layers[l].weight, 0.0f, 1.0f);
    s.travel           = mix(s.travel, mixed, weight);
    s.travels |= travels && weight > 0.0f;
}

// `remote`: what comes next is decided elsewhere.
void advance(AnimatorState& s, const Animator& a, const Rig& rig, float dt, bool remote) {
    s.travel  = {};
    s.travels = false;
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
        if (a.rootMotion && !remote) addTravel(s, a, rig, l);
        // What came before one that has faded in completely can no longer be seen.
        for (size_t i = layer.size(); i-- > 1;) {
            if (layer[i].faded < layer[i].fade) continue;
            layer.erase(layer.begin(), layer.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
        const Playing now  = layer.back();
        const bool    back = now.state >= 0 && stateOf(a, l, now.state).speed < 0.0f;
        // Marks of the clip that can be seen most.
        const Mix clips = clipsOf(s, l, now);
        if (!clips.empty()) {
            const int  main     = std::max_element(clips.begin(), clips.end(), [](const Weighted& x, const Weighted& y) { return x.weight < y.weight; })->clip;
            const auto length   = static_cast<double>(std::max(rig.clips[static_cast<size_t>(main)].duration, 1e-4f));
            for (size_t m = 0; m < a.marks.size(); ++m) {
                if (s.names.marks[m] != main) continue;
                const double at = std::clamp(static_cast<double>(a.marks[m].time) / length, 0.0, 1.0);
                // One at the very start fires when the state is entered, too.
                const double from = now.before == 0.0 ? -1e-9 : now.before;
                const int    times = back ? (loops(a, l, now) ? static_cast<int>(std::ceil(now.before - at) - std::ceil(now.phase - at)) : now.phase <= at && (now.before > at || (at == 1.0 && now.before == 1.0 && now.phase < 1.0)) ? 1 : 0)
                                   : loops(a, l, now) ? static_cast<int>(std::floor(now.phase - at) - std::floor(from - at)) : (from < at && now.phase >= at ? 1 : 0);
                for (int k = 0; k < std::min(times, 4); ++k) s.fired.push_back(a.marks[m].name);
            }
        }
        if (remote) continue;
        // The first transition that applies.
        const auto& transitions = a.layers[l].transitions;
        for (size_t i = 0; i < transitions.size(); ++i) {
            const Resolved::Transition& r = s.names.layers[l].transitions[i];
            const AnimationTransition&  t = transitions[i];
            if (!r.valid || (r.from >= 0 ? r.from != now.state : r.to == now.state)) continue;
            if (t.exit >= 0.0f) {
                const auto exit = static_cast<double>(t.exit);
                // How much of the state has been played, in whichever direction.
                const bool   loop = loops(a, l, now);
                const double played = !back ? now.phase : loop ? -now.phase : 1.0 - now.phase, before = !back ? now.before : loop ? -now.before : 1.0 - now.before;
                const bool   done   = loop && t.exit <= 1.0f ? std::floor(played - exit) > std::floor(before - exit) : played >= exit;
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
            enter(layer, starting(a, l, r.to), t.fade);
            s.entered.resize(s.layers.size());
            ++s.entered[l];
            s.why.resize(s.layers.size());
            s.why[l] = std::any_of(r.when.begin(), r.when.end(), [&](int p) { return a.parameters[static_cast<size_t>(p)].source.empty(); }) ? animation::Played::Why::Parameter : animation::Played::Why::Known;
            break;
        }
    }
}

// The pose of all layers together, in memory of this thread. With `inPlace`, clips that lead somewhere stay where they begin.
Pose& evaluate(const AnimatorState& s, const Animator& a, const Rig& rig, bool inPlace) {
    Scratch& work = scratch();
    Pose&    pose = work.pose;
    rest(rig, pose);
    for (size_t l = 0; l < s.layers.size(); ++l) {
        bool  any      = false;
        float coverage = 0.0f;  // of the layer over those below
        for (size_t i = 0; i < s.layers[l].size(); ++i) {
            const Playing& p      = s.layers[l][i];
            const float    fade   = fadeOf(p, i);
            const Mix      played = clipsOf(s, l, p);
            if (!played.empty()) {
                const double phase = shownPhase(p.phase, loops(a, l, p));
                float        sum   = 0.0f;
                for (const Weighted& w : played) {
                    const AnimationClip& clip = rig.clips[static_cast<size_t>(w.clip)];
                    Pose&                one  = sum == 0.0f ? work.own : work.one;
                    rest(rig, one);
                    sample(rig, clip, static_cast<float>(phase) * clip.duration, one);
                    if (inPlace) stayInPlace(rig, clip, phase, one);
                    sum += w.weight;
                    if (&one == &work.one) blend(work.own, one, w.weight / sum, {});
                }
                if (!any || coverage <= 0.0f) std::swap(work.mixed, work.own);
                else blend(work.mixed, work.own, fade, {});
                any = true;
            }
            coverage = glm::mix(coverage, played.empty() ? 0.0f : 1.0f, fade);
        }
        if (!any) continue;
        if (l == 0) std::swap(pose, work.mixed);
        else blend(pose, work.mixed, coverage * std::clamp(a.layers[l].weight, 0.0f, 1.0f), s.names.layers[l].mask);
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
    const Rig&              rig;
    Pose&                   pose;
    std::vector<glm::mat4>& global;
    std::vector<glm::quat>& turn;  // rotation part of the above
    bool                    turns;  // only for inverse kinematics

    Skeleton(const Rig& r, Pose& p, bool withTurns) : rig(r), pose(p), global(scratch().global), turn(scratch().turn), turns(withTurns) {
        global.resize(r.nodes.size());
        turn.resize(r.nodes.size());
        update(0);
    }

    void update(size_t from) {
        for (size_t i = from; i < rig.nodes.size(); ++i) {
            const NodePose& n = pose.nodes[i];
            const glm::mat4 m = matrixOf(n);
            const int parent = rig.nodes[i].parent;
            if (parent < 0) global[i] = m;
            else combine(Columns(global[static_cast<size_t>(parent)]), m, global[i]);
            if (turns) turn[i] = parent < 0 ? n.rotation : turn[static_cast<size_t>(parent)] * n.rotation;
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

// Puts feet on what is below them, and lowers the hips if a leg is too short for that.
void standOnGround(Skeleton& bones, AnimatorState& s, const Animator& a, const glm::mat4& toWorld, const glm::mat4& toFile, entt::entity e, float dt, const animation::Context& context) {
    struct Foot {
        size_t               ik;
        int                  bone, root;
        float                leg, floor;
        glm::vec3            at;
        std::optional<float> below;
    };
    std::array<Foot, 8> feet;
    size_t              count   = 0;
    bool                stands  = false;
    const float         size    = largestScale(toWorld);
    for (size_t i = 0; i < a.ik.size() && count < feet.size(); ++i) {
        const int bone = s.names.ik[i], middle = bones.parent(bone), root = bones.parent(middle);
        if (a.ik[i].kind != AnimationIk::Kind::Ground || root < 0) continue;
        Foot& f = feet[count++];
        f       = {i, bone, root, (glm::distance(bones.at(root), bones.at(middle)) + glm::distance(bones.at(middle), bones.at(bone))) * size, 0.0f, glm::vec3(toWorld * glm::vec4(bones.at(bone), 1.0f)), {}};
        // Animations are made for a floor at the height of the origin of the file.
        f.floor = (toWorld * glm::vec4(bones.at(bone).x, 0.0f, bones.at(bone).z, 1.0f)).y;
        f.below = context.ground({f.at.x, f.floor + f.leg * 0.6f, f.at.z}, f.leg * 1.2f, e);
        // In the air, the ground is far below all of them.
        stands |= f.below && *f.below - f.floor > -0.25f * f.leg;
    }
    float drop = 0.0f;
    for (size_t k = 0; k < count; ++k) {
        const Foot& f      = feet[k];
        float&      lift   = s.lift[f.ik];
        const float wanted = stands && f.below ? std::clamp(*f.below - f.floor, -f.leg * 0.6f, f.leg * 0.6f) : 0.0f;
        lift += (wanted - lift) * (1.0f - std::exp(-15.0f * dt));
        if (lift > -1e-4f) continue;
        const glm::vec3 hip = glm::vec3(toWorld * glm::vec4(bones.at(f.root), 1.0f)), way = hip - f.at;
        const float     reach = f.leg * 0.998f, down = std::sqrt(std::max(reach * reach - way.x * way.x - way.z * way.z, 0.0f));
        drop = std::max(drop, std::min((way.y - lift - down) * std::min(a.ik[f.ik].weight, 1.0f), f.leg * 0.5f));
    }
    if (drop > 1e-4f) {
        // The node that holds all of these legs.
        int  hips  = bones.parent(feet[0].root);
        auto holds = [&](int n, int x) { while (x >= 0 && x != n) x = bones.parent(x); return x == n; };
        for (size_t k = 1; k < count; ++k) while (hips >= 0 && !holds(hips, feet[k].root)) hips = bones.parent(hips);
        if (hips >= 0) {
            const glm::vec3 down  = glm::mat3(toFile) * glm::vec3(0.0f, -drop, 0.0f);
            const int       above = bones.parent(hips);
            bones.pose.nodes[static_cast<size_t>(hips)].position += above < 0 ? down : glm::inverse(glm::mat3(bones.global[static_cast<size_t>(above)])) * down;
            bones.update(static_cast<size_t>(hips));
        }
    }
    for (size_t k = 0; k < count; ++k) {
        const float lift = s.lift[feet[k].ik];
        if (std::abs(lift) > 1e-4f || drop > 1e-4f) bones.reach(feet[k].bone, glm::vec3(toFile * glm::vec4(feet[k].at + glm::vec3(0.0f, lift, 0.0f), 1.0f)), a.ik[feet[k].ik].weight);
    }
}

void applyIk(Skeleton& bones, AnimatorState& s, const Animator& a, const Scene& scene, entt::entity e, float dt, const animation::Context* context) {
    if (a.ik.empty()) return;
    const glm::mat4 toWorld = scene.world(e).matrix() * bones.rig.toModel, toFile = glm::inverse(toWorld);
    if (context && context->ground) standOnGround(bones, s, a, toWorld, toFile, e, dt, *context);
    for (size_t i = 0; i < a.ik.size(); ++i) {
        const AnimationIk& ik   = a.ik[i];
        const int          bone = s.names.ik[i];
        if (bone < 0 || ik.kind == AnimationIk::Kind::Ground) continue;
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
    const Columns toModel(rig.toModel);
    for (size_t i = 0; i < rig.nodes.size(); ++i) combine(toModel, bones.global[i], out.nodes[i]);
    out.palette.resize(1 + rig.joints.size() * 3 + (pose.morphs.size() + 3) / 4);
    out.palette[0] = glm::vec4(0.0f);
    if (!pose.morphs.empty()) out.palette.back() = glm::vec4(0.0f);
    const auto weights = static_cast<uint32_t>(1 + rig.joints.size() * 3);
    std::memcpy(&out.palette[0].x, &weights, sizeof(weights));
    out.radius = 0.0f;
    for (size_t j = 0; j < rig.joints.size(); ++j) {
        const RigJoint& joint = rig.joints[j];
        const Columns   node(out.nodes[static_cast<size_t>(joint.node)]);
        const glm::mat4& bind = joint.inverseBind;
        __m128 a = node.times(bind[0]), b = node.times(bind[1]), c = node.times(bind[2]), d = node.at(bind[3]);
        _MM_TRANSPOSE4_PS(a, b, c, d);
        glm::vec4* rows = &out.palette[1 + j * 3];
        _mm_storeu_ps(&rows[0].x, a), _mm_storeu_ps(&rows[1].x, b), _mm_storeu_ps(&rows[2].x, c);
        if (joint.radius <= 0.0f) continue;
        // The squares of how long its three axes are, and of how far away its middle is; then all roots at once.
        __m128 x = node.c[0], y = node.c[1], z = node.c[2], w = node.at(glm::vec4(joint.center, 1.0f));
        _MM_TRANSPOSE4_PS(x, y, z, w);
        alignas(16) float lengths[4];
        _mm_store_ps(lengths, _mm_sqrt_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(x, x), _mm_mul_ps(y, y)), _mm_mul_ps(z, z))));
        out.radius = std::max(out.radius, lengths[3] + joint.radius * std::max({lengths[0], lengths[1], lengths[2]}) * 1.05f);
    }
    if (!pose.morphs.empty()) std::memcpy(&out.palette[weights].x, pose.morphs.data(), pose.morphs.size() * sizeof(float));
    // Two at a time, which don't wait for each other.
    uint64_t    h[2] = {0xcbf29ce484222325ull, 0x84222325cbf29ce4ull};
    for (const glm::vec4& v : out.palette) {
        uint64_t words[2];
        std::memcpy(words, &v, sizeof(words));
        for (int k = 0; k < 2; ++k) h[k] = (h[k] ^ words[k]) * 0x9e3779b97f4a7c15ull, h[k] ^= h[k] >> 32;
    }
    out.hash = h[0] ^ h[1] * 0xc2b2ae3d27d4eb4full;
}

struct Item {
    entt::entity        entity;
    const MeshRenderer* mesh;
    const Animator*     animator;
    Source              from;
    AnimatorState*      state;
    AnimationPose*      pose;
    glm::vec3           by{0.0f};         // root motion of this frame: in the space of the entity, or of the world if
    bool                carried = false;  // a body carries it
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
        items.push_back({e, &mesh, &animator, {rig, mesh.modelId, MeshLibrary::get(mesh.modelId).version}, nullptr, nullptr});
    }
    for (Item& i : items) {
        i.state = &registry.get<AnimatorState>(i.entity);
        i.pose  = &registry.get<AnimationPose>(i.entity);
        if (i.animator->clipFiles.empty()) continue;
        // Looking the files up takes longer than comparing them with those of the last frame.
        const AnimatorState& s = *i.state;
        if (s.rig && s.generation == MeshLibrary::generation() && s.modelId == i.from.modelId && s.source.clipFiles == i.animator->clipFiles) i.from.rig = s.rig, i.from.clipVersion = s.clipVersion;
        else i.from = sourceOf(i.mesh, i.animator);
    }
    return items;
}

void show(const Item& i, const Scene& scene, float dt, const animation::Context* context) {
    // A preview shows where the clip leads.
    const Rig& rig  = *i.from.rig;
    Pose&      pose = evaluate(*i.state, *i.animator, rig, i.animator->rootMotion && !i.state->preview);
    Skeleton   bones(rig, pose, !i.animator->ik.empty());
    applyIk(bones, *i.state, *i.animator, scene, i.entity, dt, context);
    finish(rig, bones, pose, *i.mesh, i.from.version, *i.pose);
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

const Rig* animation::rigOf(const MeshRenderer* mesh, const Animator* a) { return sourceOf(mesh, a).rig; }

void animation::start(Scene& scene) { scene.registry().clear<AnimatorState>(); }

SceneJson::json animation::save(const Scene& scene) {
    using SceneJson::json;
    json list = json::array();
    for (const auto [e, s] : scene.registry().view<const AnimatorState>().each()) {
        if (!s.rig || s.preview || s.generation != MeshLibrary::generation()) continue;
        json layers = json::array(), parameters = json::object();
        for (const auto& layer : s.layers) {
            json playing = json::array();
            for (const Playing& p : layer) {
                json j = {{"phase", p.phase}, {"before", p.before}, {"fade", p.fade}, {"faded", p.faded}};
                if (p.state >= 0) j["state"] = p.state;
                else if (p.clip >= 0 && static_cast<size_t>(p.clip) < s.rig->clips.size()) j["clip"] = s.rig->clips[static_cast<size_t>(p.clip)].name;
                else continue;
                playing.push_back(std::move(j));
            }
            layers.push_back(std::move(playing));
        }
        for (size_t i = 0; i < s.parameters.size() && i < s.source.parameters.size(); ++i) parameters[s.source.parameters[i].name] = s.parameters[i];
        list.push_back({{"id", scene.id(e)}, {"layers", std::move(layers)}, {"parameters", std::move(parameters)}, {"lift", s.lift}});
    }
    return list;
}

void animation::restore(Scene& scene, const SceneJson::json& saved) {
    for (const auto& j : saved) {
        const entt::entity  e    = scene.findById(j.at("id").get<EntityId>());
        const Animator*     a    = e == entt::null ? nullptr : scene.find<Animator>(e);
        const Source        from = sourceOf(e == entt::null ? nullptr : scene.find<MeshRenderer>(e), a);
        if (!a || !from.rig) continue;
        AnimatorState& s = scene.registry().get_or_emplace<AnimatorState>(e);
        prepare(s, *a, from);
        const auto& layers = j.at("layers");
        for (size_t l = 0; l < s.layers.size() && l < layers.size(); ++l) {
            std::vector<Playing> list;
            for (const auto& item : layers[l]) {
                Playing p;
                p.state = item.value("state", -1);
                if (p.state >= static_cast<int>(a->layers[l].states.size())) continue;
                if (p.state < 0) {  // the model may have changed since
                    const std::string name = item.value("clip", "");
                    const auto        clip = std::find_if(from.rig->clips.begin(), from.rig->clips.end(), [&](const auto& c) { return c.name == name; });
                    if (clip == from.rig->clips.end()) continue;
                    p.state = -1;
                    p.clip  = static_cast<int>(clip - from.rig->clips.begin());
                }
                p.phase  = std::clamp(item.at("phase").get<double>(), 0.0, 1e9);
                p.before = std::clamp(item.at("before").get<double>(), 0.0, 1e9);
                p.fade   = item.at("fade").get<float>();
                p.faded  = item.at("faded").get<float>();
                list.push_back(p);
            }
            if (!list.empty() || layers[l].empty()) s.layers[l] = std::move(list);
        }
        const auto& parameters = j.at("parameters");
        for (size_t i = 0; i < s.parameters.size(); ++i) s.parameters[i] = parameters.value(a->parameters[i].name, s.parameters[i]);
        const auto lift = j.at("lift").get<std::vector<float>>();
        if (lift.size() == s.lift.size()) s.lift = lift;
    }
}

void animation::update(Scene& scene, float dt, const Context& context, std::vector<Fired>& fired, std::vector<entt::entity>* moved) {
    PROFILE("Animation");
    std::vector<Item> items = collect(scene);
    // First the state machines. Entities stay where they are, as others may look at them.
    jobs::parallelFor(items.size(), 8, [&](size_t begin, size_t end) {
        for (size_t k = begin; k < end; ++k) {
            Item&           i = items[k];
            AnimatorState&  s = *i.state;
            const Animator& a = *i.animator;
            s.preview = false;
            prepare(s, a, i.from);
            const bool remote = scene.remote(i.entity);
            for (size_t p = 0; p < a.parameters.size() && !remote; ++p) {
                const std::string& source = a.parameters[p].source;
                if (source.empty()) continue;
                float v = 0.0f;
                if (source.starts_with("input:")) {
                    const glm::vec2 value = context.input ? context.input(i.entity, source.substr(6)) : glm::vec2(0.0f);
                    v                     = value.y == 0.0f ? value.x : glm::length(value);
                } else if (source == "grounded") {
                    v = !context.grounded || context.grounded(i.entity) ? 1.0f : 0.0f;
                } else if (source == "crouching") {
                    v = context.crouching && context.crouching(i.entity) ? 1.0f : 0.0f;
                } else if (context.velocity) {
                    const glm::vec3 velocity = context.velocity(i.entity);
                    // Players reach their speed almost at once, which would make the character jump from one pose to another.
                    if (source == "verticalSpeed") v = velocity.y;
                    else v = glm::mix(s.parameters[p], glm::length(glm::vec2(velocity.x, velocity.z)), 1.0f - std::exp(-12.0f * dt));
                }
                s.parameters[p] = v;
            }
            advance(s, a, *i.from.rig, dt, remote);
            if (!s.travels) continue;
            // From the space of the file to that of the entity, whose origin is the middle of the model.
            const glm::mat4& m      = i.from.rig->toModel;
            const glm::vec2  middle(m[3].x, m[3].z), by = s.travel.by * m[0].x + middle - turned(middle, s.travel.turn);
            i.by = {by.x, 0.0f, by.y};
            if (context.push && context.carried && context.carried(i.entity)) {
                const WorldTransform w = scene.world(i.entity);
                i.carried              = true;
                i.by                   = w.rotation * (w.scale * i.by);
            }
        }
    });
    // Then what root motion moves.
    const bool travelling = std::any_of(items.begin(), items.end(), [](const Item& i) { return i.state->travels; });
    if (travelling) {
        jobs::parallelFor(items.size(), 256, [&](size_t begin, size_t end) {
            for (size_t k = begin; k < end; ++k) {
                Item& i = items[k];
                if (!i.state->travels) continue;
                if (i.carried) {
                    context.push(i.entity, i.by, i.state->travel.turn);
                    continue;
                }
                Transform& t = scene.transform(i.entity);
                if (i.state->travel.turn == 0.0f) {
                    t.position += t.orientation() * (t.scale * i.by);
                    continue;
                }
                const WorldTransform now(t);
                const glm::vec3      scale = t.scale;
                t       = WorldTransform(now.position + now.rotation * (now.scale * i.by), now.rotation * glm::angleAxis(i.state->travel.turn, glm::vec3(0, 1, 0)), scale).asTransform();
                t.scale = scale;  // no drift
            }
        });
        if (moved) for (const Item& i : items) if (i.state->travels && !i.carried) moved->push_back(i.entity);
    }
    jobs::parallelFor(items.size(), 4, [&](size_t begin, size_t end) {
        for (size_t k = begin; k < end; ++k) show(items[k], scene, dt, &context);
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
            if (i.animator->ik.empty() && i.pose->fits(*i.mesh) && s.modelId == i.mesh->modelId && s.clipVersion == i.from.clipVersion && s.source == *i.animator) {
                s.generation = MeshLibrary::generation();
                continue;
            }
            s = {};
            prepare(s, *i.animator, i.from);
            show(i, scene, 0.0f, nullptr);
        }
    });
    placeAttached(scene);
}

bool animation::preview(Scene& scene, entt::entity e, const std::string& name, float phase) { return preview(scene, e, Look{name, std::clamp(phase, 0.0f, 0.9999f), {}, {}}); }

bool animation::preview(Scene& scene, entt::entity e, const Look& look) {
    const Animator* a   = scene.find<Animator>(e);
    const Rig*      rig = rigOf(scene.find<MeshRenderer>(e), a);
    if (!rig || !a) return false;
    for (const Item& i : collect(scene)) {
        if (i.entity != e) continue;
        AnimatorState s;
        prepare(s, *a, i.from);
        Playing p;
        size_t  layer = 0;
        for (; layer < a->layers.size() && p.state < 0; ++layer) p.state = findState(*a, layer, *rig, look.name);
        if (p.state >= 0) --layer;
        else layer = 0, p.clip = rig->findClip(look.name);
        if (p.state < 0 && p.clip < 0) return false;
        if (s.layers.empty()) return false;
        p.phase = static_cast<double>(look.phase);
        s.layers[layer] = {p};
        if (Playing next; !look.next.empty() && (next.state = findState(*a, layer, *rig, look.next)) >= 0) {
            next.phase = static_cast<double>(look.nextPhase);
            next.fade  = 1.0f;
            next.faded = std::clamp(look.fade, 0.0f, 1.0f);
            s.layers[layer].push_back(next);
        }
        for (const auto& [parameter, value] : look.values) if (const int known = findParameter(*a, parameter); known >= 0) s.parameters[static_cast<size_t>(known)] = value;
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
    const Source        from = sourceOf(mesh, a);
    if (!a || !from.rig) return nullptr;
    AnimatorState& s = scene.registry().get_or_emplace<AnimatorState>(e);
    prepare(s, *a, from);
    return &s;
}

}  // namespace

bool animation::play(Scene& scene, entt::entity e, const std::string& name, float fade, size_t layer) {
    AnimatorState* s = ready(scene, e);
    if (!s || layer >= s->layers.size()) return false;
    const Rig& rig = *s->rig;
    Playing    p;
    p.state = findState(s->source, layer, rig, name);
    if (p.state >= 0) p = starting(s->source, layer, p.state);
    else p.clip = rig.findClip(name);
    if (p.state < 0 && p.clip < 0) return false;
    enter(s->layers[layer], p, fade);
    s->entered.resize(s->layers.size());
    ++s->entered[layer];
    s->why.resize(s->layers.size());
    s->why[layer] = Played::Why::Asked;
    return true;
}

std::vector<animation::Played> animation::played(const Scene& scene, entt::entity e) {
    std::vector<Played>  list;
    const AnimatorState* s   = scene.find<AnimatorState>(e);
    const Rig*           rig = s && rigOf(scene.find<MeshRenderer>(e)) && s->generation == MeshLibrary::generation() ? s->rig : nullptr;
    for (size_t l = 0; rig && l < s->layers.size(); ++l) {
        Played p;
        p.count = l < s->entered.size() ? s->entered[l] : 0;
        if (l < s->why.size()) p.why = s->why[l];
        if (!s->layers[l].empty()) {
            const Playing& now = s->layers[l].back();
            p.state = now.state;
            p.phase = static_cast<float>(now.phase);
            p.fade  = now.fade;
            if (now.state < 0 && now.clip >= 0 && static_cast<size_t>(now.clip) < rig->clips.size()) p.clip = rig->clips[static_cast<size_t>(now.clip)].name;
        }
        list.push_back(std::move(p));
    }
    return list;
}

void animation::follow(Scene& scene, entt::entity e, size_t layer, const Played& played) {
    AnimatorState* s = ready(scene, e);
    if (!s || layer >= s->layers.size()) return;
    Playing p;
    if (played.state >= 0 && static_cast<size_t>(played.state) < s->source.layers[layer].states.size()) p.state = played.state;
    else if (played.state < 0) p.clip = s->rig->findClip(played.clip);
    if (p.state < 0 && p.clip < 0) return;
    if (const RemoteEntity* r = scene.find<RemoteEntity>(e); r && r->mine) {  // finds out most of it itself, and earlier
        if (played.why == Played::Why::Known) return;
        const auto& now = s->layers[layer];
        if (played.why == Played::Why::Parameter && !now.empty() && now.back().state == p.state && now.back().clip == p.clip) return;
    }
    p.phase = p.before = std::clamp(static_cast<double>(played.phase), -1e6, 1e6);
    enter(s->layers[layer], p, std::clamp(played.fade, 0.0f, 60.0f));
}

std::vector<float> animation::parameters(const Scene& scene, entt::entity e) {
    const AnimatorState* s = scene.find<AnimatorState>(e);
    return s && scene.has<Animator>(e) ? s->parameters : std::vector<float>{};
}

void animation::setParameters(Scene& scene, entt::entity e, const std::vector<float>& values, bool all) {
    AnimatorState* s = ready(scene, e);
    if (!s || s->parameters.size() != values.size()) return;
    for (size_t i = 0; i < values.size(); ++i) if (all || s->source.parameters[i].source.empty()) s->parameters[i] = values[i];
}

std::string animation::current(const Scene& scene, entt::entity e, size_t layer) {
    const AnimatorState* s   = scene.find<AnimatorState>(e);
    const Rig*           rig = s && rigOf(scene.find<MeshRenderer>(e)) ? s->rig : nullptr;
    if (!rig || layer >= s->layers.size() || s->layers[layer].empty()) return "";
    const Playing& p = s->layers[layer].back();
    return p.state >= 0 ? displayName(stateOf(s->source, layer, p.state), *rig) : static_cast<size_t>(p.clip) < rig->clips.size() ? rig->clips[static_cast<size_t>(p.clip)].name : "";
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

namespace {
std::vector<float> valuesOf(const Animator& a, const animation::Values& values) {
    std::vector<float> out;
    for (const AnimationParameter& p : a.parameters) {
        const auto it = values.find(p.name);
        out.push_back(it == values.end() ? p.value : it->second);
    }
    return out;
}
}  // namespace

std::string animation::stateName(const AnimationState& state, const Rig& rig) { return displayName(state, rig); }

std::vector<std::pair<std::string, float>> animation::shares(const Rig& rig, const Animator& a, const std::string& name, const Values& values) {
    std::vector<std::pair<std::string, float>> out;
    for (size_t l = 0; l < a.layers.size(); ++l) {
        const int state = findState(a, l, rig, name);
        if (state < 0) continue;
        const Resolved r = resolve(a, rig);
        for (const Weighted& w : clipsOf(r.layers[l].states[static_cast<size_t>(state)], valuesOf(a, values))) out.emplace_back(rig.clips[static_cast<size_t>(w.clip)].name, w.weight);
        return out;
    }
    if (rig.findClip(name) >= 0) out.emplace_back(name, 1.0f);
    return out;
}

std::optional<animation::Moment> animation::transitionAt(const Rig& rig, const Animator& a, size_t layer, size_t transition, float t, const Values& values) {
    if (layer >= a.layers.size() || transition >= a.layers[layer].transitions.size()) return {};
    const AnimationTransition& way = a.layers[layer].transitions[transition];
    const int                  to  = findState(a, layer, rig, way.to);
    int                        from = way.from.empty() ? -1 : findState(a, layer, rig, way.from);
    if (way.from.empty()) for (int i = 0; i < static_cast<int>(a.layers[layer].states.size()) && from < 0; ++i) if (i != to) from = i;  // any other
    if (from < 0 || to < 0) return {};
    constexpr float kBefore = 0.7f, kAfter = 0.9f;
    const auto      side = [&](int state) { return std::pair(duration(rig, a, displayName(stateOf(a, layer, state), rig), values), stateOf(a, layer, state).speed < 0.0f); };
    const auto [fromSeconds, fromBack] = side(from);
    const auto [toSeconds, toBack]     = side(to);
    Moment m;
    m.seconds       = kBefore + way.fade + kAfter;
    m.begin         = kBefore / m.seconds;
    m.end           = (kBefore + way.fade) / m.seconds;
    const float now = std::clamp(t, 0.0f, 1.0f) * m.seconds - kBefore, played = (way.exit >= 0.0f ? way.exit : 1.0f) + now / fromSeconds;
    m.look.name     = displayName(stateOf(a, layer, from), rig);
    m.look.phase    = fromBack ? 1.0f - played : played;
    m.look.values   = values;
    if (now < 0.0f) return m;
    m.look.next      = displayName(stateOf(a, layer, to), rig);
    m.look.nextPhase = toBack ? 1.0f - now / toSeconds : now / toSeconds;
    m.look.fade      = way.fade > 0.0f ? now / way.fade : 1.0f;
    return m;
}

float animation::duration(const Rig& rig, const Animator& a, const std::string& name, const Values& values) {
    for (size_t l = 0; l < a.layers.size(); ++l) {
        const int state = findState(a, l, rig, name);
        if (state < 0) continue;
        const Resolved r = resolve(a, rig);
        const float speed = std::abs(stateOf(a, l, state).speed);
        return durationOf(rig, clipsOf(r.layers[l].states[static_cast<size_t>(state)], valuesOf(a, values))) / std::max(speed, 0.01f);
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
        if (!p.source.empty() && p.source != "speed" && p.source != "verticalSpeed" && p.source != "grounded" && p.source != "crouching" && !p.source.starts_with("input:")) return "the parameter " + quoted(p.name) + " has an unknown source";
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

namespace {

std::string lowered(const std::string& name) {
    std::string s = name.substr(name.rfind('/') == std::string::npos ? 0 : name.rfind('/') + 1);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// The clip with the shortest name that contains the word: "Walk" rather than "Walk with torch".
int clipFor(const Rig& rig, const char* word, const char* also = "", bool crouched = false) {
    int best = -1;
    for (size_t i = 0; i < rig.clips.size(); ++i) {
        const std::string name = lowered(rig.clips[i].name);
        if (name.find(word) == std::string::npos || name.find(also) == std::string::npos) continue;
        const auto other = [&](const char* x) { return name.find(x) != std::string::npos; };
        if (other("back") || other("bwd") || other("left") || other("right") || other("crouch") != crouched || other("swim") || other("start") || other("stop")) continue;
        if (best < 0 || name.size() < lowered(rig.clips[static_cast<size_t>(best)].name).size()) best = static_cast<int>(i);
    }
    return best;
}

constexpr float kSneak = 2.0f;  // clips for crouching are made for very slow steps

}  // namespace

std::optional<Animator> animation::locomotion(const Rig& rig, float scale) {
    const int idle = clipFor(rig, "idle");
    std::vector<std::pair<float, int>> gaits;
    for (const char* word : {"walk", "jog", "run", "sprint"}) {
        const int   clip  = clipFor(rig, word);
        const float speed = clip < 0 ? 0.0f : clips::speed(rig, rig.clips[static_cast<size_t>(clip)]) * scale;
        if (speed > 0.05f && std::none_of(gaits.begin(), gaits.end(), [&](const auto& g) { return g.second == clip; })) gaits.emplace_back(speed, clip);
    }
    if (idle < 0 || gaits.empty()) return std::nullopt;
    std::sort(gaits.begin(), gaits.end());
    const auto name = [&](int clip) { return rig.clips[static_cast<size_t>(clip)].name; };

    Animator a;
    a.parameters.push_back({"speed", AnimationParameter::Kind::Number, 0.0f, "speed"});
    AnimationState move;
    move.name   = "Move";
    move.blendX = "speed";
    move.points.push_back({name(idle), {0.0f, 0.0f}});
    for (const auto& [speed, clip] : gaits) {
        if (speed < move.points.back().at.x + 0.1f) continue;
        move.points.push_back({name(clip), {std::round(speed * 10.0f) / 10.0f, 0.0f}});
    }
    a.layers[0].states = {move};

    int air = clipFor(rig, "jump", "loop");
    if (air < 0) air = clipFor(rig, "fall");
    const bool whole = air < 0;  // from the start of the jump to landing
    if (whole) air = clipFor(rig, "jump");
    if (air >= 0) {
        a.parameters.push_back({"grounded", AnimationParameter::Kind::Bool, 1.0f, "grounded"});
        AnimationState jump;
        jump.name = "Air";
        jump.clip = name(air);
        jump.loop = !whole;
        a.layers[0].states.push_back(jump);
        using T = AnimationCondition::Test;
        a.layers[0].transitions = {{"Move", "Air", 0.15f, -1.0f, {{"grounded", T::Is, 0.0f}}}, {"Air", "Move", 0.15f, -1.0f, {{"grounded", T::Is, 1.0f}}}};
    }

    const int low = clipFor(rig, "idle", "", true);
    int       sneak = clipFor(rig, "fwd", "", true);
    if (sneak < 0) sneak = clipFor(rig, "walk", "", true);
    if (low >= 0 && sneak >= 0) {
        using T = AnimationCondition::Test;
        a.parameters.push_back({"crouching", AnimationParameter::Kind::Bool, 0.0f, "crouching"});
        AnimationState crouch, crawl;
        crouch.name = "Crouch";
        crouch.clip = name(low);
        crawl.name  = "Sneak";
        crawl.clip  = name(sneak);
        crawl.speed = kSneak;
        a.layers[0].states.push_back(crouch);
        a.layers[0].states.push_back(crawl);
        auto& next = a.layers[0].transitions;
        if (air >= 0) {
            next.insert(next.begin(), {"Air", "Crouch", 0.15f, -1.0f, {{"grounded", T::Is, 1.0f}, {"crouching", T::Is, 1.0f}}});
            for (const char* from : {"Crouch", "Sneak"}) next.push_back({from, "Air", 0.15f, -1.0f, {{"grounded", T::Is, 0.0f}}});
        }
        next.push_back({"Move", "Crouch", 0.2f, -1.0f, {{"crouching", T::Is, 1.0f}}});
        for (const char* from : {"Crouch", "Sneak"}) next.push_back({from, "Move", 0.2f, -1.0f, {{"crouching", T::Is, 0.0f}}});
        next.push_back({"Crouch", "Sneak", 0.2f, -1.0f, {{"speed", T::Above, 0.3f}}});
        next.push_back({"Sneak", "Crouch", 0.2f, -1.0f, {{"speed", T::Below, 0.2f}}});
    }
    for (const RigNode& n : rig.nodes) {
        const std::string part = lowered(n.name);
        const bool        leg  = n.parent >= 0 && rig.nodes[static_cast<size_t>(n.parent)].parent >= 0;
        if (leg && part.find("foot") != std::string::npos && part.find("ik") == std::string::npos && a.ik.size() < 2) a.ik.push_back({AnimationIk::Kind::Ground, n.name});
    }
    return a;
}

bool animation::setUpWalking(Scene& scene, entt::entity e) {
    const MeshRenderer* mesh = scene.find<MeshRenderer>(e);
    const Animator*     old  = scene.find<Animator>(e);
    const Rig*          rig  = rigOf(mesh, old);
    if (!rig) return false;
    std::optional<Animator> made = locomotion(*rig, rig->toModel[0].x * scene.world(e).scale.y);
    if (!made) return false;
    if (old) made->clipFiles = old->clipFiles, made->morphs = old->morphs, made->rootMotion = old->rootMotion;
    scene.registry().emplace_or_replace<Animator>(e, std::move(*made));
    return true;
}

bool animation::setUpNavigator(Scene& scene, entt::entity e) {
    if (!setUpWalking(scene, e)) return false;
    const auto& points = scene.find<Animator>(e)->layers[0].states[0].points;
    scene.registry().get_or_emplace<Navigator>(e).speed = points[std::min<size_t>(points.size() - 1, 1)].at.x;  // the calmest way to walk
    return true;
}

bool animation::setUpPlayer(Scene& scene, entt::entity e) {
    if (!setUpWalking(scene, e)) return false;
    PlayerController& player = scene.registry().get_or_emplace<PlayerController>(e);
    const Animator&   made   = *scene.find<Animator>(e);
    const auto&       points = made.layers[0].states[0].points;  // standing, then from slow to fast
    player.moveSpeed         = points[std::min<size_t>(points.size() - 1, 2)].at.x;  // at these speeds, the feet don't slide
    player.walkSpeed         = points.size() > 2 ? points[1].at.x : player.moveSpeed * 0.5f;
    player.sprintSpeed       = points.size() > 3 ? points.back().at.x : player.moveSpeed * 1.4f;
    player.crouchSpeed       = player.moveSpeed * 0.4f;
    const Rig& rig           = *rigOf(scene.find<MeshRenderer>(e), &made);
    for (const AnimationState& s : made.layers[0].states) {
        if (s.name != "Sneak") continue;
        const float speed = clips::speed(rig, rig.clips[static_cast<size_t>(rig.findClip(s.clip))]) * rig.toModel[0].x * scene.world(e).scale.y * s.speed;
        if (speed > 0.05f) player.crouchSpeed = std::round(speed * 10.0f) / 10.0f;
    }
    player.turnSpeed         = 720.0f;
    return true;
}
