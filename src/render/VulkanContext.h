#pragma once

#include "render/VkCommon.h"

#include <string>

class Window;

// Owns the core Vulkan objects: instance, surface, physical/logical device, queue.
class VulkanContext {
public:
    explicit VulkanContext(Window& window);
    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags properties) const;

    VkInstance       instance       = VK_NULL_HANDLE;
    VkSurfaceKHR     surface        = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice         device         = VK_NULL_HANDLE;
    VkQueue          queue          = VK_NULL_HANDLE;  // graphics + present
    uint32_t         queueFamily    = 0;

    std::string           deviceName;
    VkSampleCountFlagBits msaaSamples        = VK_SAMPLE_COUNT_1_BIT;
    float                 maxAnisotropy      = 1.0f;   // 1 = not supported
    bool                  wireframeSupported = false;  // fillModeNonSolid (selection outline)

private:
    void createInstance();
    void pickPhysicalDevice();
    void createDevice();

    bool validationEnabled_ = false;
    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
};
