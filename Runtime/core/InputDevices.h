#pragma once

#include "game/Input.h"

class Window;

// Reads keyboard, mouse and gamepads for games. Keys are meant by their place on a US keyboard, so that W, A, S and D are
// where they should be on all of them.
class InputDevices {
public:
    explicit InputDevices(Window& window) : window_(window) {}
    ~InputDevices() { captureMouse(false); vibrate(glm::vec2(0.0f)); }

    RawInput read();  // once per frame; the mouse only moves things while it is captured, but its wheel always turns

    void captureMouse(bool captured);  // hides the pointer and keeps it in the window
    bool mouseCaptured() const { return captured_; }
    void vibrate(const glm::vec2& motors);  // the heavy and the light one of all gamepads, 0 to 1; until the next call. Call it once per frame
    bool focused() const;
    glm::vec2 pointer() const;  // in pixels from the upper left corner of the window; while it isn't captured

private:
    Window&    window_;
    bool       captured_ = false;
    glm::dvec2 cursor_{0.0};
    glm::vec2  vibrating_{0.0f};
};
