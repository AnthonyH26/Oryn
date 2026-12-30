#pragma once

#include "render/VulkanContext.h"

#include <glm/glm.hpp>

#include <memory>

// AMD FidelityFX Super Resolution 2: a large, steady picture out of several small ones that were drawn from slightly different places.
class Upscaler {
public:
    Upscaler(VulkanContext& ctx, VkExtent2D from, VkExtent2D to);  // throws if it doesn't work here
    ~Upscaler();

    Upscaler(const Upscaler&) = delete;
    Upscaler& operator=(const Upscaler&) = delete;

    struct Input {
        VkImage     color = VK_NULL_HANDLE, depth = VK_NULL_HANDLE, motion = VK_NULL_HANDLE, result = VK_NULL_HANDLE;
        VkImageView colorView = VK_NULL_HANDLE, depthView = VK_NULL_HANDLE;
        VkImageView motionView = VK_NULL_HANDLE, reactiveView = VK_NULL_HANDLE;  // both of `motion`
        VkImageView resultView = VK_NULL_HANDLE;
        glm::vec2   shift{0.0f};   // of what is seen, in pixels of the scene
        float       seconds = 0.0f, near_ = 0.1f, far_ = 1000.0f, angle = 1.0f;  // the vertical angle of the camera, in radians
        bool        anew = false;
    };
    // `color`, `motion` and `result` are in the general layout, `depth` is readable. Afterwards, `color` and `motion` are readable, too.
    void run(VkCommandBuffer cmd, const Input& in);

private:
    struct Data;
    std::unique_ptr<Data> d_;
};
