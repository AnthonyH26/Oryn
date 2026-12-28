#pragma once

// volk must be included before any other Vulkan/GLFW header.
#include <volk.h>

#include <stdexcept>
#include <string>

// The graphics driver has given up on this program, for example after an update of the driver or because something took too
// long. Nothing that was made with the device can be used any more; a new start of the program can.
struct DeviceLost : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] inline void vkFail(VkResult result, const std::string& what) {
    const std::string text = what + " (VkResult " + std::to_string(result) + ")";
    if (result == VK_ERROR_DEVICE_LOST || result == VK_ERROR_SURFACE_LOST_KHR) throw DeviceLost("The connection to the graphics card was lost: " + text);
    throw std::runtime_error(text);
}

#define VK_CHECK(expr)                                                              \
    do {                                                                            \
        VkResult vkCheckResult_ = (expr);                                           \
        if (vkCheckResult_ != VK_SUCCESS) vkFail(vkCheckResult_, "Vulkan call failed: " #expr); \
    } while (0)
