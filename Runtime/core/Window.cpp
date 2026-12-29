#include "core/Window.h"

#include <algorithm>
#include <utility>

#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <dwmapi.h>
#endif

void* Window::native() const {
#ifdef _WIN32
    return glfwGetWin32Window(window_);
#else
    return nullptr;
#endif
}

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

Window::Window(int width, int height, const char* title, bool fullscreen, bool hidden) {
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
    glfwSetCharCallback(window_, onCharacter);
    glfwSetKeyCallback(window_, onKey);
    glfwSetScrollCallback(window_, onScroll);  // the UI adds itself in front of this

    if (mode) {
        glfwShowWindow(window_);
        return;
    }
    useDarkTitleBar(window_);
    glfwSetWindowSizeLimits(window_, minWidth, minHeight, GLFW_DONT_CARE, GLFW_DONT_CARE);
    if (areaW > 0) glfwSetWindowPos(window_, areaX + (areaW - width) / 2, areaY + (areaH - height) / 2);
    if (!hidden) glfwShowWindow(window_);
}

Window::~Window() {
    glfwDestroyWindow(window_);
    glfwTerminate();
}

GLFWmonitor* Window::display() const {
    if (GLFWmonitor* full = glfwGetWindowMonitor(window_)) return full;
    int x, y, w, h, count = 0;
    glfwGetWindowPos(window_, &x, &y);
    glfwGetWindowSize(window_, &w, &h);
    GLFWmonitor** all = glfwGetMonitors(&count);
    for (int i = 0; i < count; ++i) {
        int                left, top;
        const GLFWvidmode* mode = glfwGetVideoMode(all[i]);
        glfwGetMonitorPos(all[i], &left, &top);
        if (mode && x + w / 2 >= left && x + w / 2 < left + mode->width && y + h / 2 >= top && y + h / 2 < top + mode->height) return all[i];
    }
    return glfwGetPrimaryMonitor();
}

glm::ivec2 Window::displaySize() const {
    GLFWmonitor*       monitor = display();
    // While a game shows another resolution, the largest one is that of the desktop.
    if (glfwGetWindowMonitor(window_)) if (const auto all = displaySizes(); !all.empty()) return all.back();
    const GLFWvidmode* mode = monitor ? glfwGetVideoMode(monitor) : nullptr;
    return mode ? glm::ivec2(mode->width, mode->height) : glm::ivec2(1920, 1080);
}

std::vector<glm::ivec2> Window::displaySizes() const {
    std::vector<glm::ivec2> sizes;
    int                     count = 0;
    GLFWmonitor*            monitor = display();
    const GLFWvidmode*      modes   = monitor ? glfwGetVideoModes(monitor, &count) : nullptr;
    for (int i = 0; i < count; ++i) if (modes[i].width >= 1024 && modes[i].height >= 600) sizes.push_back({modes[i].width, modes[i].height});
    std::sort(sizes.begin(), sizes.end(), [](const glm::ivec2& a, const glm::ivec2& b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    return sizes;
}

void Window::setMode(bool fullscreen, int width, int height, bool exact) {
    GLFWmonitor* monitor = display();
    if (!monitor) return;
    GLFWmonitor* full = glfwGetWindowMonitor(window_);
    if (fullscreen) {
        // Going back from another resolution, GLFW first has to give the display its own again.
        if (full && !exact) glfwSetWindowMonitor(window_, nullptr, 100, 100, 640, 400, GLFW_DONT_CARE);
        const GLFWvidmode mode = *glfwGetVideoMode(monitor);
        if (!exact) width = mode.width, height = mode.height;
        int rate = mode.refreshRate;
        if (exact) {  // the fastest that it can do with this size
            int                count = 0;
            const GLFWvidmode* modes = glfwGetVideoModes(monitor, &count);
            int                best  = 0;
            for (int i = 0; i < count; ++i) if (modes[i].width == width && modes[i].height == height) best = std::max(best, modes[i].refreshRate);
            if (best) rate = best;
        }
        glfwSetWindowSizeLimits(window_, GLFW_DONT_CARE, GLFW_DONT_CARE, GLFW_DONT_CARE, GLFW_DONT_CARE);
        glfwSetWindowMonitor(window_, monitor, 0, 0, width, height, rate);
        return;
    }
    if (full) {  // so that the display has its own resolution back when the place is worked out
        glfwSetWindowMonitor(window_, nullptr, 100, 100, 640, 400, GLFW_DONT_CARE);
        useDarkTitleBar(window_);
    }
    if (glfwGetWindowAttrib(window_, GLFW_MAXIMIZED)) glfwRestoreWindow(window_);
    int   x, y, w, h, left = 0, top = 0, right = 0, bottom = 0;
    float scale = 1.0f;
    glfwGetMonitorWorkarea(monitor, &x, &y, &w, &h);
    glfwGetMonitorContentScale(monitor, &scale, nullptr);
    glfwGetWindowFrameSize(window_, &left, &top, &right, &bottom);
    if (!exact) width = std::min(static_cast<int>(static_cast<float>(width) * scale), w * 9 / 10), height = std::min(static_cast<int>(static_cast<float>(height) * scale), h * 9 / 10);
    width  = std::min(width, w - left - right);
    height = std::min(height, h - top - bottom);
    glfwSetWindowSizeLimits(window_, std::min(static_cast<int>(320 * scale), width), std::min(static_cast<int>(200 * scale), height), GLFW_DONT_CARE, GLFW_DONT_CARE);
    glfwSetWindowSize(window_, width, height);
    glfwSetWindowPos(window_, x + (w - width - left - right) / 2 + left, y + (h - height - top - bottom) / 2 + top);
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
    return e.width == 0 || e.height == 0 || !glfwGetWindowAttrib(window_, GLFW_VISIBLE);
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

std::string Window::takeTyped() { return std::exchange(typed_, {}); }

void Window::typed(const std::string& text) {
    if (typed_.size() + text.size() <= 1000) typed_ += text;  // nobody may ask for it
}

void Window::onCharacter(GLFWwindow* window, unsigned int c) {
    std::string s;
    if (c < 0x80) s = {static_cast<char>(c)};
    else if (c < 0x800) s = {static_cast<char>(0xC0 | c >> 6), static_cast<char>(0x80 | (c & 63))};
    else if (c < 0x10000) s = {static_cast<char>(0xE0 | c >> 12), static_cast<char>(0x80 | (c >> 6 & 63)), static_cast<char>(0x80 | (c & 63))};
    else s = {static_cast<char>(0xF0 | c >> 18), static_cast<char>(0x80 | (c >> 12 & 63)), static_cast<char>(0x80 | (c >> 6 & 63)), static_cast<char>(0x80 | (c & 63))};
    static_cast<Window*>(glfwGetWindowUserPointer(window))->typed(s);
}

void Window::onKey(GLFWwindow* window, int key, int, int action, int mods) {
    if (action == GLFW_RELEASE) return;
    Window& w = *static_cast<Window*>(glfwGetWindowUserPointer(window));
    if (key == GLFW_KEY_BACKSPACE) w.typed("\b");
    else if (action != GLFW_PRESS) return;
    else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) w.typed("\n");
    else if (key == GLFW_KEY_ESCAPE) w.typed("\x1b");
    else if (key == GLFW_KEY_V && mods == GLFW_MOD_CONTROL) {
        std::string pasted = glfwGetClipboardString(window) ? glfwGetClipboardString(window) : "";
        std::erase_if(pasted, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
        w.typed(pasted);
    }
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
