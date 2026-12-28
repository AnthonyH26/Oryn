#include "core/Window.h"

#include <algorithm>
#include <utility>

#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <dwmapi.h>
#endif

namespace {

// Matches the title bar to the dark editor UI. Older Windows versions ignore unknown attributes.
void useDarkTitleBar([[maybe_unused]] GLFWwindow* window) {
#ifdef _WIN32
    constexpr DWORD kUseImmersiveDarkMode = 20;  // Windows 10 2004+
    constexpr DWORD kCaptionColor         = 35;  // Windows 11
    const HWND      hwnd    = glfwGetWin32Window(window);
    const BOOL      dark    = TRUE;
    const COLORREF  caption = RGB(20, 21, 25);  // ui::color::kChrome
    DwmSetWindowAttribute(hwnd, kUseImmersiveDarkMode, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, kCaptionColor, &caption, sizeof(caption));
#endif
}

}  // namespace

Window::Window(int width, int height, const char* title, bool fullscreen) {
    if (!glfwInit()) {
        throw std::runtime_error("Failed to initialize GLFW");
    }
    if (!glfwVulkanSupported()) {
        glfwTerminate();
        throw std::runtime_error("GLFW reports that Vulkan is not supported on this system");
    }

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);  // we render with Vulkan, not OpenGL
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);

    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);  // shown once positioned and themed

    int minWidth = 960, minHeight = 600;
    int areaX = 0, areaY = 0, areaW = 0, areaH = 0;
    if (GLFWmonitor* monitor = glfwGetPrimaryMonitor()) {
        float scale = 1.0f;
        glfwGetMonitorContentScale(monitor, &scale, nullptr);
        glfwGetMonitorWorkarea(monitor, &areaX, &areaY, &areaW, &areaH);
        width  = std::min(static_cast<int>(width * scale), areaW * 9 / 10);
        height = std::min(static_cast<int>(height * scale), areaH * 9 / 10);
        minWidth  = std::min(static_cast<int>(minWidth * scale), width);
        minHeight = std::min(static_cast<int>(minHeight * scale), height);
    }

    GLFWmonitor*       full = fullscreen ? glfwGetPrimaryMonitor() : nullptr;
    const GLFWvidmode* mode = full ? glfwGetVideoMode(full) : nullptr;
    if (mode) {  // the same mode as now, so the display does not have to switch
        glfwWindowHint(GLFW_RED_BITS, mode->redBits);
        glfwWindowHint(GLFW_GREEN_BITS, mode->greenBits);
        glfwWindowHint(GLFW_BLUE_BITS, mode->blueBits);
        glfwWindowHint(GLFW_REFRESH_RATE, mode->refreshRate);
        width  = mode->width;
        height = mode->height;
    }
    window_ = glfwCreateWindow(width, height, title, mode ? full : nullptr, nullptr);
    if (!window_) {
        glfwTerminate();
        throw std::runtime_error("Failed to create window");
    }

    glfwSetWindowUserPointer(window_, this);
    glfwSetFramebufferSizeCallback(window_, onFramebufferResize);
    glfwSetDropCallback(window_, onDrop);
    glfwSetScrollCallback(window_, onScroll);  // the UI adds itself in front of this

    if (mode) {
        glfwShowWindow(window_);
        return;
    }
    useDarkTitleBar(window_);
    glfwSetWindowSizeLimits(window_, minWidth, minHeight, GLFW_DONT_CARE, GLFW_DONT_CARE);
    if (areaW > 0) glfwSetWindowPos(window_, areaX + (areaW - width) / 2, areaY + (areaH - height) / 2);
    glfwShowWindow(window_);
}

Window::~Window() {
    glfwDestroyWindow(window_);
    glfwTerminate();
}

bool Window::shouldClose() const { return glfwWindowShouldClose(window_); }

void Window::pollEvents() { glfwPollEvents(); }

void Window::waitEvents(double seconds) {
    if (seconds > 0.0) glfwWaitEventsTimeout(seconds);
    else glfwWaitEvents();
}

VkExtent2D Window::framebufferExtent() const {
    int w = 0, h = 0;
    glfwGetFramebufferSize(window_, &w, &h);
    return {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
}

bool Window::isMinimized() const {
    VkExtent2D e = framebufferExtent();
    return e.width == 0 || e.height == 0;
}

float Window::contentScale() const {
    float x = 1.0f, y = 1.0f;
    glfwGetWindowContentScale(window_, &x, &y);
    return x;
}

std::vector<std::string> Window::takeDroppedFiles(glm::vec2& position) {
    position = dropPosition_;
    return std::exchange(dropped_, {});
}

void Window::onDrop(GLFWwindow* window, int count, const char** paths) {
    auto*  self = static_cast<Window*>(glfwGetWindowUserPointer(window));
    double x = 0.0, y = 0.0;
    glfwGetCursorPos(window, &x, &y);
    self->dropPosition_ = {static_cast<float>(x), static_cast<float>(y)};
    self->dropped_.insert(self->dropped_.end(), paths, paths + count);
}

float Window::takeScroll() { return std::exchange(scroll_, 0.0f); }

void Window::onScroll(GLFWwindow* window, double, double y) {
    static_cast<Window*>(glfwGetWindowUserPointer(window))->scroll_ += static_cast<float>(y);
}

bool Window::consumeResized() {
    bool r = resized_;
    resized_ = false;
    return r;
}

void Window::onFramebufferResize(GLFWwindow* window, int, int) {
    static_cast<Window*>(glfwGetWindowUserPointer(window))->resized_ = true;
}
