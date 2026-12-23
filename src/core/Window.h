#pragma once

#include "render/VkCommon.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

class Window {
public:
    // Size is in 96-DPI pixels: scaled by the display's DPI and limited to the desktop work area.
    Window(int width, int height, const char* title);
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool shouldClose() const;
    void pollEvents();
    void waitEvents();

    VkExtent2D framebufferExtent() const;
    bool isMinimized() const;
    // Display scaling factor (1.0 = 96 DPI, 1.5 = 150 %, ...).
    float contentScale() const;

    // Returns true once after the framebuffer has been resized.
    bool consumeResized();

    GLFWwindow* handle() const { return window_; }

private:
    static void onFramebufferResize(GLFWwindow* window, int width, int height);

    GLFWwindow* window_ = nullptr;
    bool resized_ = false;
};
