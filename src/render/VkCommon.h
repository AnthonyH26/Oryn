#pragma once

// volk must be included before any other Vulkan/GLFW header.
#include <volk.h>

#include <stdexcept>
#include <string>

#define VK_CHECK(expr)                                                              \
    do {                                                                            \
        VkResult vkCheckResult_ = (expr);                                           \
        if (vkCheckResult_ != VK_SUCCESS) {                                         \
            throw std::runtime_error("Vulkan call failed (VkResult " +              \
                                     std::to_string(vkCheckResult_) + "): " #expr); \
        }                                                                           \
    } while (0)
