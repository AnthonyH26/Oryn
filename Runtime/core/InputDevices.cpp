#include "core/InputDevices.h"

#include "core/Window.h"

#include <algorithm>
#include <cmath>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <Xinput.h>
#endif

namespace {

using S = InputSource;

constexpr std::pair<int, S> kKeys[] = {
    {GLFW_KEY_SPACE, S::Space}, {GLFW_KEY_ENTER, S::Enter}, {GLFW_KEY_TAB, S::Tab}, {GLFW_KEY_BACKSPACE, S::Backspace},
    {GLFW_KEY_UP, S::Up}, {GLFW_KEY_DOWN, S::Down}, {GLFW_KEY_LEFT, S::Left}, {GLFW_KEY_RIGHT, S::Right},
    {GLFW_KEY_LEFT_SHIFT, S::LeftShift}, {GLFW_KEY_RIGHT_SHIFT, S::RightShift}, {GLFW_KEY_LEFT_CONTROL, S::LeftCtrl},
    {GLFW_KEY_RIGHT_CONTROL, S::RightCtrl}, {GLFW_KEY_LEFT_ALT, S::LeftAlt}, {GLFW_KEY_RIGHT_ALT, S::RightAlt}, {GLFW_KEY_ESCAPE, S::Escape}};

constexpr std::pair<int, S> kPad[] = {
    {GLFW_GAMEPAD_BUTTON_A, S::PadA}, {GLFW_GAMEPAD_BUTTON_B, S::PadB}, {GLFW_GAMEPAD_BUTTON_X, S::PadX}, {GLFW_GAMEPAD_BUTTON_Y, S::PadY},
    {GLFW_GAMEPAD_BUTTON_LEFT_BUMPER, S::PadLeftBumper}, {GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER, S::PadRightBumper},
    {GLFW_GAMEPAD_BUTTON_BACK, S::PadBack}, {GLFW_GAMEPAD_BUTTON_START, S::PadStart},
    {GLFW_GAMEPAD_BUTTON_LEFT_THUMB, S::PadLeftThumb}, {GLFW_GAMEPAD_BUTTON_RIGHT_THUMB, S::PadRightThumb},
    {GLFW_GAMEPAD_BUTTON_DPAD_UP, S::PadUp}, {GLFW_GAMEPAD_BUTTON_DPAD_RIGHT, S::PadRight},
    {GLFW_GAMEPAD_BUTTON_DPAD_DOWN, S::PadDown}, {GLFW_GAMEPAD_BUTTON_DPAD_LEFT, S::PadLeft}};

// Sticks never rest exactly in the middle.
glm::vec2 withoutDeadZone(const glm::vec2& v) {
    constexpr float kDead  = 0.15f;
    const float     length = glm::length(v);
    return length <= kDead ? glm::vec2(0.0f) : v / length * std::min((length - kDead) / (1.0f - kDead), 1.0f);
}

}  // namespace

bool InputDevices::focused() const { return glfwGetWindowAttrib(window_.handle(), GLFW_FOCUSED) != 0; }

glm::vec2 InputDevices::pointer() const {
    glm::dvec2 p;
    glm::ivec2 window, pixels;
    glfwGetCursorPos(window_.handle(), &p.x, &p.y);
    glfwGetWindowSize(window_.handle(), &window.x, &window.y);
    glfwGetFramebufferSize(window_.handle(), &pixels.x, &pixels.y);
    return glm::vec2(p * glm::dvec2(pixels) / glm::dvec2(glm::max(window, 1)));
}

RawInput InputDevices::read() {
    RawInput    raw{};
    GLFWwindow* w     = window_.handle();
    const float wheel = window_.takeScroll();
    if (!focused()) return raw;
    auto at = [&](S s) -> float& { return raw[static_cast<size_t>(s)]; };

    auto key = [&](int code) { return glfwGetKey(w, code) == GLFW_PRESS ? 1.0f : 0.0f; };
    for (int i = 0; i < 26; ++i) raw[static_cast<size_t>(S::A) + static_cast<size_t>(i)] = key(GLFW_KEY_A + i);
    for (int i = 0; i < 10; ++i) raw[static_cast<size_t>(S::Key0) + static_cast<size_t>(i)] = key(GLFW_KEY_0 + i);
    for (const auto& [code, source] : kKeys) at(source) = key(code);

    auto button   = [&](int code) { return glfwGetMouseButton(w, code) == GLFW_PRESS ? 1.0f : 0.0f; };
    at(S::MouseLeft)   = button(GLFW_MOUSE_BUTTON_LEFT);
    at(S::MouseRight)  = button(GLFW_MOUSE_BUTTON_RIGHT);
    at(S::MouseMiddle) = button(GLFW_MOUSE_BUTTON_MIDDLE);
    if (captured_) {
        glm::dvec2 now;
        glfwGetCursorPos(w, &now.x, &now.y);
        at(S::MouseX)     = static_cast<float>(now.x - cursor_.x);
        at(S::MouseY)     = static_cast<float>(now.y - cursor_.y);
        at(S::MouseWheel) = wheel;
        cursor_           = now;
    }

    for (int i = GLFW_JOYSTICK_1; i <= GLFW_JOYSTICK_LAST; ++i) {
        GLFWgamepadstate pad;
        if (!glfwJoystickIsGamepad(i) || !glfwGetGamepadState(i, &pad)) continue;
        for (const auto& [code, source] : kPad) if (pad.buttons[code] == GLFW_PRESS) at(source) = 1.0f;
        auto strongest = [&](S s, float v) { if (std::abs(v) > std::abs(at(s))) at(s) = v; };
        const glm::vec2 left  = withoutDeadZone({pad.axes[GLFW_GAMEPAD_AXIS_LEFT_X], -pad.axes[GLFW_GAMEPAD_AXIS_LEFT_Y]});
        const glm::vec2 right = withoutDeadZone({pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_X], -pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y]});
        strongest(S::PadLeftX, left.x);
        strongest(S::PadLeftY, left.y);
        strongest(S::PadRightX, right.x);
        strongest(S::PadRightY, right.y);
        strongest(S::PadLeftTrigger, pad.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] * 0.5f + 0.5f);
        strongest(S::PadRightTrigger, pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] * 0.5f + 0.5f);
    }
    return raw;
}

// GLFW cannot do it. XInput knows all gamepads that behave like those of an Xbox.
void InputDevices::vibrate(const glm::vec2& motors) {
    const glm::vec2 now = focused() ? glm::clamp(motors, 0.0f, 1.0f) : glm::vec2(0.0f);
    if (now == vibrating_) return;  // asking for gamepads that aren't there takes a while
    vibrating_ = now;
#ifdef _WIN32
    using SetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
    static const SetState set = [] {
        const HMODULE library = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return library ? reinterpret_cast<SetState>(reinterpret_cast<void*>(GetProcAddress(library, "XInputSetState"))) : nullptr;
    }();
    if (!set) return;
    XINPUT_VIBRATION v{static_cast<WORD>(now.x * 65535.0f), static_cast<WORD>(now.y * 65535.0f)};
    for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) set(i, &v);
#endif
}

void InputDevices::captureMouse(bool captured) {
    if (captured == captured_) return;
    captured_     = captured;
    GLFWwindow* w = window_.handle();
    glfwSetInputMode(w, GLFW_CURSOR, captured ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    if (glfwRawMouseMotionSupported()) glfwSetInputMode(w, GLFW_RAW_MOUSE_MOTION, captured);
    glfwGetCursorPos(w, &cursor_.x, &cursor_.y);
}
