#pragma once

#include "render/VkCommon.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <glm/glm.hpp>

#include <string>
#include <vector>

class Window {
public:
    // Size is in 96-DPI pixels: scaled by the display's DPI and limited to the desktop work area.
    // Fullscreen covers the main display with its current resolution instead.
    // A hidden one never appears, and counts as minimized.
    Window(int width, int height, const char* title, bool fullscreen = false, bool hidden = false);
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool shouldClose() const;
    void pollEvents();
    void waitEvents(double seconds = 0.0);  // 0 = until there are some

    VkExtent2D framebufferExtent() const;
    bool isMinimized() const;
    // Display scaling factor (1.0 = 96 DPI, 1.5 = 150 %, ...).
    float contentScale() const;

    bool fullscreen() const { return glfwGetWindowMonitor(window_) != nullptr; }
    // Of the display that the window is on: its size now, and all that it can show, the smallest first.
    glm::ivec2              displaySize() const;
    std::vector<glm::ivec2> displaySizes() const;
    // Full screen with this resolution, or the nearest one that the display can show; if it isn't exact, with the one it has. Or a
    // window in the middle of the display: of exactly so many pixels, or of so many at 96 DPI like the constructor.
    void setMode(bool fullscreen, int width, int height, bool exact);

    // Files dropped onto the window since the last call, as UTF-8 paths, and the pointer position at that time.
    std::vector<std::string> takeDroppedFiles(glm::vec2& position);

    // What was typed since the last call, UTF-8: also '\b' for backspace, '\n' for Enter, '\x1b' for Esc, and what Ctrl+V pastes.
    std::string takeTyped();
    float takeScroll();  // of the mouse wheel since the last call

    // Returns true once after the framebuffer has been resized.
    bool consumeResized();

    GLFWwindow* handle() const { return window_; }
    void*       native() const;  // as Windows knows it; null elsewhere

private:
    GLFWmonitor* display() const;
    static void onFramebufferResize(GLFWwindow* window, int width, int height);

    void        typed(const std::string& text);
    static void onCharacter(GLFWwindow* window, unsigned int c);
    static void onKey(GLFWwindow* window, int key, int code, int action, int mods);
    static void onScroll(GLFWwindow* window, double x, double y);
    static void onDrop(GLFWwindow* window, int count, const char** paths);

    GLFWwindow* window_ = nullptr;
    std::vector<std::string> dropped_;
    glm::vec2                dropPosition_{0.0f};
    float scroll_ = 0.0f;
    std::string typed_;
    bool resized_ = false;
};
