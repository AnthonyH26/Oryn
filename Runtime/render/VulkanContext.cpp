#include "render/VulkanContext.h"

#include "assets/Files.h"
#include "core/Window.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <vector>

namespace {

#ifdef NDEBUG
constexpr bool kWantValidation = false;
#else
constexpr bool kWantValidation = true;
#endif

const char* const kValidationLayer = "VK_LAYER_KHRONOS_validation";

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                             VkDebugUtilsMessageTypeFlagsEXT,
                                             const VkDebugUtilsMessengerCallbackDataEXT* data,
                                             void*) {
    const char* tag = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ? "ERROR" : "WARN";
    std::cerr << "[Vulkan " << tag << "] " << data->pMessage << "\n";
    return VK_FALSE;
}

bool instanceLayerAvailable(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (const auto& l : layers) {
        if (std::strcmp(l.layerName, name) == 0) return true;
    }
    return false;
}

bool instanceExtensionAvailable(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> exts(count);
    vkEnumerateInstanceExtensionProperties(nullptr, &count, exts.data());
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
}

bool deviceExtensionAvailable(VkPhysicalDevice device, const char* name) {
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> exts(count);
    vkEnumerateDeviceExtensionProperties(device, nullptr, &count, exts.data());
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
}

}  // namespace

VulkanContext::VulkanContext(Window& window) {
    VK_CHECK(volkInitialize());
    createInstance();
    VK_CHECK(glfwCreateWindowSurface(instance, window.handle(), nullptr, &surface));
    pickPhysicalDevice();
    createDevice();
    createAllocator();
    openPipelineCache();
}

VulkanContext::~VulkanContext() {
    keepPipelineCache();
    if (pipelineCache) vkDestroyPipelineCache(device, pipelineCache, nullptr);
    destroyAllocator();
    if (device) vkDestroyDevice(device, nullptr);
    if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
    if (debugMessenger_) vkDestroyDebugUtilsMessengerEXT(instance, debugMessenger_, nullptr);
    if (instance) vkDestroyInstance(instance, nullptr);
}

// Editor and finished games have the same shaders, and share the file. Each graphics card has its own.
namespace {
constexpr size_t kMostCache = size_t(64) << 20;

std::string cacheFile(VkPhysicalDevice device) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(device, &p);
    char name[48];
    std::snprintf(name, sizeof(name), "pipelines-%08x-%08x.cache", p.vendorID, p.deviceID);
    return files::toUtf8(files::toPath(files::userFolder("Oryn")) / name);
}
uint64_t sumOf(const uint8_t* data, size_t size) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 1099511628211ull;
    return h;
}
}  // namespace

void VulkanContext::openPipelineCache() {
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    std::vector<uint8_t>      data;
    try {
        const std::string file = cacheFile(physicalDevice);
        std::error_code   ec;
        if (std::filesystem::exists(files::toPath(file), ec)) data = files::read(file);
        // Drivers check from which version of them it is, but not all of them whether it is damaged.
        uint64_t sum = 0;
        if (data.size() > sizeof(sum) && data.size() < kMostCache) std::memcpy(&sum, data.data(), sizeof(sum));
        if (sum != 0 && sum == sumOf(data.data() + sizeof(sum), data.size() - sizeof(sum))) {
            ci.pInitialData    = data.data() + sizeof(sum);
            ci.initialDataSize = data.size() - sizeof(sum);
        }
    } catch (const std::exception&) {  // it is only made again
    }
    if (vkCreatePipelineCache(device, &ci, nullptr, &pipelineCache) == VK_SUCCESS) return;
    ci.pInitialData    = nullptr;
    ci.initialDataSize = 0;
    if (vkCreatePipelineCache(device, &ci, nullptr, &pipelineCache) != VK_SUCCESS) pipelineCache = VK_NULL_HANDLE;
}

void VulkanContext::keepPipelineCache() const {
    size_t size = 0;
    if (!pipelineCache || vkGetPipelineCacheData(device, pipelineCache, &size, nullptr) != VK_SUCCESS || size == 0 || size >= kMostCache) return;
    std::string  data(sizeof(uint64_t) + size, '\0');
    if (vkGetPipelineCacheData(device, pipelineCache, &size, data.data() + sizeof(uint64_t)) != VK_SUCCESS) return;
    data.resize(sizeof(uint64_t) + size);
    const uint64_t sum = sumOf(reinterpret_cast<const uint8_t*>(data.data()) + sizeof(sum), size);
    std::memcpy(data.data(), &sum, sizeof(sum));
    try {
        const std::string file = cacheFile(physicalDevice);
        std::error_code   ec;
        if (std::filesystem::file_size(files::toPath(file), ec) == data.size() && !ec) {  // most of the time there is nothing new
            const std::vector<uint8_t> was = files::read(file);
            if (std::memcmp(was.data(), data.data(), data.size()) == 0) return;
        }
        files::write(file, data);
    } catch (const std::exception&) {
    }
}

void VulkanContext::createInstance() {
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3) {
        throw std::runtime_error("A Vulkan 1.3 capable loader/driver is required. Try updating your GPU driver.");
    }

    validationEnabled_ = kWantValidation && instanceLayerAvailable(kValidationLayer);
    if (kWantValidation && !validationEnabled_) {
        std::cerr << "Note: validation layer not found (install the Vulkan SDK to enable it). Continuing without it.\n";
    }

    uint32_t glfwExtCount = 0;
    const char** glfwExts = glfwGetRequiredInstanceExtensions(&glfwExtCount);
    if (!glfwExts) throw std::runtime_error("GLFW could not determine required Vulkan instance extensions");

    std::vector<const char*> extensions(glfwExts, glfwExts + glfwExtCount);
    if (validationEnabled_) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    moreColorSpaces = instanceExtensionAvailable(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    if (moreColorSpaces) extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);

    VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    appInfo.pApplicationName   = "Oryn";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.pEngineName        = "Oryn";
    appInfo.engineVersion      = VK_MAKE_VERSION(0, 1, 0);
    appInfo.apiVersion         = VK_API_VERSION_1_3;

    VkDebugUtilsMessengerCreateInfoEXT debugInfo{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    debugInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    debugInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debugInfo.pfnUserCallback = debugCallback;

    VkInstanceCreateInfo createInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    createInfo.pApplicationInfo        = &appInfo;
    createInfo.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
    createInfo.ppEnabledExtensionNames = extensions.data();
    if (validationEnabled_) {
        createInfo.enabledLayerCount   = 1;
        createInfo.ppEnabledLayerNames = &kValidationLayer;
        createInfo.pNext               = &debugInfo;  // also catch messages from vkCreate/DestroyInstance
    }

    VK_CHECK(vkCreateInstance(&createInfo, nullptr, &instance));
    volkLoadInstance(instance);

    if (validationEnabled_) {
        VK_CHECK(vkCreateDebugUtilsMessengerEXT(instance, &debugInfo, nullptr, &debugMessenger_));
    }
}

void VulkanContext::pickPhysicalDevice() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    if (count == 0) throw std::runtime_error("No Vulkan-capable GPU found");
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());

    int bestScore = -1;
    for (VkPhysicalDevice pd : devices) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(pd, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) continue;
        if (!deviceExtensionAvailable(pd, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;

        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        f13.pNext = &f12;
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &f13;
        vkGetPhysicalDeviceFeatures2(pd, &f2);
        if (!f13.dynamicRendering || !f13.synchronization2) continue;
        // For letting the GPU decide what to draw, and for reaching all textures from one shader.
        if (!f2.features.multiDrawIndirect || !f2.features.drawIndirectFirstInstance || !f2.features.shaderClipDistance) continue;
        if (!f12.descriptorIndexing || !f12.runtimeDescriptorArray || !f12.shaderSampledImageArrayNonUniformIndexing || !f12.descriptorBindingPartiallyBound ||
            !f12.descriptorBindingSampledImageUpdateAfterBind || !f12.descriptorBindingUpdateUnusedWhilePending) continue;

        uint32_t qfCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(qfCount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, families.data());

        int family = -1;
        for (uint32_t i = 0; i < qfCount; ++i) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &present);
            if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
                family = static_cast<int>(i);
                break;
            }
        }
        if (family < 0) continue;

        int score = 0;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 2;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 1;

        if (score > bestScore) {
            bestScore      = score;
            physicalDevice = pd;
            queueFamily    = static_cast<uint32_t>(family);
        }
    }

    if (!physicalDevice) {
        throw std::runtime_error("No GPU supports Vulkan 1.3 with dynamic rendering, synchronization2, indirect drawing, descriptor indexing and presentation");
    }

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physicalDevice, &props);
    deviceName = props.deviceName;

    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceFeatures(physicalDevice, &features);
    wireframeSupported = features.fillModeNonSolid == VK_TRUE;
    bc7Supported       = features.textureCompressionBC == VK_TRUE;
    dualBlendSupported = features.dualSrcBlend == VK_TRUE;
    VkFormatProperties3 format{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
    VkFormatProperties2 about{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
    about.pNext = &format;
    vkGetPhysicalDeviceFormatProperties2(physicalDevice, VK_FORMAT_B10G11R11_UFLOAT_PACK32, &about);
    constexpr VkFormatFeatureFlags2 needed = VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    smallLight = (format.optimalTilingFeatures & needed) == needed;
    if (features.samplerAnisotropy) {
        VkPhysicalDeviceProperties limits;
        vkGetPhysicalDeviceProperties(physicalDevice, &limits);
        maxAnisotropy = std::min(limits.limits.maxSamplerAnisotropy, 8.0f);
    }

    sampleCounts = props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts & props.limits.sampledImageColorSampleCounts;
    integrated   = props.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memory);
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) videoMemory = std::max<uint64_t>(videoMemory, memory.memoryHeaps[i].size);

    std::cout << "Using GPU: " << props.deviceName << " (Vulkan " << VK_API_VERSION_MAJOR(props.apiVersion) << "."
              << VK_API_VERSION_MINOR(props.apiVersion) << "." << VK_API_VERSION_PATCH(props.apiVersion) << ")\n";
}

VkSampleCountFlagBits VulkanContext::samplesFor(int wanted) const {
    for (int n = wanted; n > 1; --n) if ((n & (n - 1)) == 0 && (sampleCounts & static_cast<VkSampleCountFlags>(n))) return static_cast<VkSampleCountFlagBits>(n);
    return VK_SAMPLE_COUNT_1_BIT;
}

void VulkanContext::createDevice() {
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queueInfo.queueFamilyIndex = queueFamily;
    queueInfo.queueCount       = 1;
    queueInfo.pQueuePriorities = &priority;

    // Modern Vulkan: no render pass/framebuffer objects, simpler barriers.
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    f13.shaderDemoteToHelperInvocation = VK_TRUE;  // "discard"; always supported by Vulkan 1.3
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.timelineSemaphore                             = VK_TRUE;  // always supported since Vulkan 1.2
    f12.descriptorIndexing                            = VK_TRUE;
    f12.runtimeDescriptorArray                        = VK_TRUE;
    f12.shaderSampledImageArrayNonUniformIndexing     = VK_TRUE;
    f12.descriptorBindingPartiallyBound               = VK_TRUE;
    f12.descriptorBindingSampledImageUpdateAfterBind  = VK_TRUE;
    f12.descriptorBindingUpdateUnusedWhilePending     = VK_TRUE;
    f13.pNext = &f12;
    // FSR 2 uses short numbers if the graphics card can.
    VkPhysicalDeviceVulkan12Features can12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2        can{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    can.pNext = &can12;
    vkGetPhysicalDeviceFeatures2(physicalDevice, &can);
    f12.shaderFloat16 = can12.shaderFloat16;
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.features.shaderInt16      = can.features.shaderInt16;
    f2.pNext                     = &f13;
    f2.features.multiDrawIndirect         = VK_TRUE;
    f2.features.drawIndirectFirstInstance = VK_TRUE;
    f2.features.shaderClipDistance        = VK_TRUE;  // what is behind a mirror isn't in it
    f2.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;  // graphics cards of computers all can
    f2.features.fillModeNonSolid  = wireframeSupported ? VK_TRUE : VK_FALSE;
    f2.features.textureCompressionBC = bc7Supported ? VK_TRUE : VK_FALSE;
    f2.features.dualSrcBlend         = dualBlendSupported ? VK_TRUE : VK_FALSE;
    f2.features.samplerAnisotropy = maxAnisotropy > 1.0f ? VK_TRUE : VK_FALSE;

    std::vector<const char*> extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    const char*              sharing[]  = {"VK_KHR_external_memory_win32", "VK_KHR_external_semaphore_win32"};
    sharesWithDirect3D                  = std::all_of(std::begin(sharing), std::end(sharing), [&](const char* e) { return deviceExtensionAvailable(physicalDevice, e); });
    if (sharesWithDirect3D) extensions.insert(extensions.end(), std::begin(sharing), std::end(sharing));

    VkPhysicalDevicePresentIdFeaturesKHR   ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR waits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    if (deviceExtensionAvailable(physicalDevice, VK_KHR_PRESENT_ID_EXTENSION_NAME) && deviceExtensionAvailable(physicalDevice, VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
        ids.pNext = &waits;
        VkPhysicalDeviceFeatures2 offered{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        offered.pNext = &ids;
        vkGetPhysicalDeviceFeatures2(physicalDevice, &offered);
        waitsForPictures = ids.presentId && waits.presentWait;
    }
    if (waitsForPictures) {
        extensions.insert(extensions.end(), {VK_KHR_PRESENT_ID_EXTENSION_NAME, VK_KHR_PRESENT_WAIT_EXTENSION_NAME});
        f12.pNext = &ids;
    }

    VkDeviceCreateInfo createInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    createInfo.pNext                   = &f2;
    createInfo.queueCreateInfoCount    = 1;
    createInfo.pQueueCreateInfos       = &queueInfo;
    createInfo.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
    createInfo.ppEnabledExtensionNames = extensions.data();

    VK_CHECK(vkCreateDevice(physicalDevice, &createInfo, nullptr, &device));
    volkLoadDevice(device);
    vkGetDeviceQueue(device, queueFamily, 0, &queue);
}
