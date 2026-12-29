#include "game/Input.h"

#include <algorithm>
#include <utility>
#include <cmath>

namespace {

const char* const kNames[] = {
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "Space", "Enter", "Tab", "Backspace", "Up", "Down", "Left", "Right",
    "LeftShift", "RightShift", "LeftCtrl", "RightCtrl", "LeftAlt", "RightAlt", "Escape",
    "MouseLeft", "MouseRight", "MouseMiddle", "MouseX", "MouseY", "MouseWheel",
    "PadA", "PadB", "PadX", "PadY", "PadLeftBumper", "PadRightBumper", "PadBack", "PadStart", "PadLeftThumb", "PadRightThumb",
    "PadUp", "PadRight", "PadDown", "PadLeft",
    "PadLeftX", "PadLeftY", "PadRightX", "PadRightY", "PadLeftTrigger", "PadRightTrigger",
};
static_assert(std::size(kNames) == static_cast<size_t>(kInputSources));

}  // namespace

const char* inputSourceName(InputSource s) { return kNames[static_cast<int>(s)]; }

bool findInputSource(const std::string& name, InputSource& s) {
    const auto it = std::find(std::begin(kNames), std::end(kNames), name);
    if (it == std::end(kNames)) return false;
    s = static_cast<InputSource>(it - std::begin(kNames));
    return true;
}

bool isMotion(InputSource s) { return s == InputSource::MouseX || s == InputSource::MouseY || s == InputSource::MouseWheel; }

const char* inputKindName(InputAction::Kind kind) {
    static const char* const kKinds[] = {"button", "axis", "stick"};
    return kKinds[static_cast<int>(kind)];
}

namespace {
std::vector<InputAction>& standard() {
    static std::vector<InputAction> actions = InputMap::builtIn();
    return actions;
}
}  // namespace

std::vector<InputAction> InputMap::defaults() { return standard(); }
void                     InputMap::setDefaults(std::vector<InputAction> actions) { standard() = std::move(actions); }

std::vector<InputAction> InputMap::builtIn() {
    using S = InputSource;
    using K = InputAction::Kind;
    return {{"Move", K::Stick, {{S::W, {0, 1}}, {S::S, {0, -1}}, {S::A, {-1, 0}}, {S::D, {1, 0}}, {S::PadLeftX, {1, 0}}, {S::PadLeftY, {0, 1}}}},
            {"Look", K::Stick, {{S::MouseX, {1, 0}}, {S::MouseY, {0, 1}}, {S::PadRightX, {1, 0}}, {S::PadRightY, {0, -1}}}},
            {"Jump", K::Button, {{S::Space, {1, 0}}, {S::PadA, {1, 0}}}},
            {"Sprint", K::Button, {{S::LeftShift, {1, 0}}, {S::PadLeftThumb, {1, 0}}}},
            // Not Ctrl: together with the keys for walking, it would be a shortcut of the editor.
            {"Crouch", K::Button, {{S::C, {1, 0}}, {S::PadB, {1, 0}}}},
            {"Walk", K::Button, {{S::LeftAlt, {1, 0}}}}};  // a stick that is not pushed all the way does the same
}

bool InputMap::uses(InputSource source) const {
    return std::any_of(actions.begin(), actions.end(), [&](const InputAction& a) { return std::any_of(a.bindings.begin(), a.bindings.end(), [&](const InputBinding& b) { return b.source == source; }); });
}

const InputAction* InputMap::find(const std::string& name) const {
    const auto it = std::find_if(actions.begin(), actions.end(), [&](const InputAction& a) { return a.name == name; });
    return it == actions.end() ? nullptr : &*it;
}

const Input::State* Input::find(const std::string& action) const {
    const auto it = states_.find(action);
    return it == states_.end() ? nullptr : &it->second;
}

glm::vec2 Input::value(const std::string& action) const {
    const State* s = find(action);
    return s ? s->value : glm::vec2(0.0f);
}

glm::vec2 Input::motion(const std::string& action) const {
    const State* s = find(action);
    return s ? s->motion : glm::vec2(0.0f);
}

bool Input::held(const std::string& action) const {
    const State* s = find(action);
    return s && s->held;
}

bool Input::pressed(const std::string& action) const {
    const State* s = find(action);
    return s && s->held && !s->before;
}

bool Input::released(const std::string& action) const {
    const State* s = find(action);
    return s && !s->held && s->before;
}

void Input::set(const std::string& action, const glm::vec2& value, const glm::vec2& motion, bool held) {
    State& s = states_[action];
    s        = {value, motion, held, s.held};
}

void Input::update(const InputMap& map, const RawInput& raw, const std::map<std::string, glm::vec2>& overrides) {
    std::map<std::string, State> now;
    for (const InputAction& a : map.actions) {
        State& s = now[a.name];
        if (const State* old = find(a.name)) s.before = old->held;
        for (const InputBinding& b : a.bindings) {
            const float v = raw[static_cast<size_t>(b.source)];
            // The mouse wheel is a button, too: turned or not.
            (isMotion(b.source) && a.kind != InputAction::Kind::Button ? s.motion : s.value) += v * b.direction;
        }
        if (const auto it = overrides.find(a.name); it != overrides.end()) {
            s.value  = it->second;
            s.motion = glm::vec2(0.0f);
        }
        if (a.kind == InputAction::Kind::Button) s.value = {std::abs(s.value.x) >= 0.5f ? 1.0f : 0.0f, 0.0f};
        if (a.kind == InputAction::Kind::Axis) s.value = {std::clamp(s.value.x, -1.0f, 1.0f), 0.0f}, s.motion.y = 0.0f;
        if (const float length = glm::length(s.value); length > 1.0f) s.value /= length;
        s.held = glm::length(s.value) >= 0.5f;
    }
    states_ = std::move(now);
}
