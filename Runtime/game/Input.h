#pragma once

// Input for games: named actions such as "Jump" or "Move", and the keys, mouse and gamepad controls that trigger them.
// Independent of where the input comes from; see InputDevices for the real devices.

#include <glm/glm.hpp>

#include <array>
#include <map>
#include <string>
#include <vector>

// Something on a device. Has a value: 0 or 1 for buttons, 0 to 1 for triggers, -1 to 1 for sticks, pixels for the mouse.
enum class InputSource : int {
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Key0, Key1, Key2, Key3, Key4, Key5, Key6, Key7, Key8, Key9,
    Space, Enter, Tab, Backspace, Up, Down, Left, Right,
    LeftShift, RightShift, LeftCtrl, RightCtrl, LeftAlt, RightAlt, Escape,
    MouseLeft, MouseRight, MouseMiddle, MouseX, MouseY, MouseWheel,
    PadA, PadB, PadX, PadY, PadLeftBumper, PadRightBumper, PadBack, PadStart, PadLeftThumb, PadRightThumb,
    PadUp, PadRight, PadDown, PadLeft,
    PadLeftX, PadLeftY, PadRightX, PadRightY, PadLeftTrigger, PadRightTrigger,  // sticks: right and up are positive
    Count
};
constexpr int kInputSources = static_cast<int>(InputSource::Count);

const char* inputSourceName(InputSource s);               // for files and agents, such as "LeftShift"
bool        findInputSource(const std::string& name, InputSource& s);
bool        isMotion(InputSource s);                      // the mouse: a distance instead of a position

using RawInput = std::array<float, kInputSources>;        // what the devices say in one frame

struct InputBinding {
    InputSource source = InputSource::Space;
    glm::vec2   direction{1.0f, 0.0f};  // what a value of 1 does. Buttons and 1D axes use x only

    bool operator==(const InputBinding&) const = default;
};

struct InputAction {
    enum class Kind : int { Button, Axis, Stick, Count };  // on or off, -1 to 1, and a direction of length 0 to 1

    std::string               name;
    Kind                      kind = Kind::Button;
    std::vector<InputBinding> bindings;

    bool operator==(const InputAction&) const = default;
};
const char* inputKindName(InputAction::Kind kind);

// Part of the scene. "Move", "Look", "Jump", "Sprint", "Crouch" and "Walk" control players and cameras; games add their own.
struct InputMap {
    std::vector<InputAction> actions = defaults();

    static std::vector<InputAction> defaults();  // those of the project, if it has its own, or else builtIn()
    static std::vector<InputAction> builtIn();
    static void                     setDefaults(std::vector<InputAction> actions);  // main thread, when a project is opened
    const InputAction*              find(const std::string& name) const;
    bool                            uses(InputSource source) const;  // whether it is bound to an action

    bool operator==(const InputMap&) const = default;
};

// The state of the actions while playing.
class Input {
public:
    glm::vec2 value(const std::string& action) const;     // 0 if there is no such action
    glm::vec2 motion(const std::string& action) const;    // what the mouse has moved in this frame
    bool      held(const std::string& action) const;
    bool      pressed(const std::string& action) const;   // since the last frame
    bool      released(const std::string& action) const;  // since the last frame
    glm::vec3 aim() const { return aim_; }                // where the player looks: the direction of the view, of length 1

    // For whoever runs the game. `overrides` replace what the devices say for these actions.
    void update(const InputMap& map, const RawInput& raw, const std::map<std::string, glm::vec2>& overrides = {});
    void lookAlong(const glm::vec3& direction) { aim_ = direction; }
    // For what a player elsewhere does: once per frame, for each action.
    void set(const std::string& action, const glm::vec2& value, const glm::vec2& motion, bool held);

private:
    struct State {
        glm::vec2 value{0.0f}, motion{0.0f};
        bool      held = false, before = false;
    };
    const State* find(const std::string& action) const;

    std::map<std::string, State> states_;
    glm::vec3                    aim_{0.0f, 0.0f, -1.0f};
};
