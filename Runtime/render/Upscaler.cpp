#include "render/Upscaler.h"

#include <ffx_fsr2.h>
#include <vk/ffx_fsr2_vk.h>

#include <stdexcept>
#include <vector>

struct Upscaler::Data {
    FfxFsr2Context       context{};
    std::vector<uint8_t> memory;
    VkExtent2D           from{}, to{};
};

Upscaler::Upscaler(VulkanContext& ctx, VkExtent2D from, VkExtent2D to) : d_(std::make_unique<Data>()) {
    d_->from = from, d_->to = to;
    d_->memory.resize(ffxFsr2GetScratchMemorySizeVK(ctx.physicalDevice));
    FfxFsr2ContextDescription about{};
    if (ffxFsr2GetInterfaceVK(&about.callbacks, d_->memory.data(), d_->memory.size(), ctx.physicalDevice, vkGetDeviceProcAddr) != FFX_OK) throw std::runtime_error("FSR 2 does not work with this graphics card");
    about.flags         = FFX_FSR2_ENABLE_HIGH_DYNAMIC_RANGE | FFX_FSR2_ENABLE_AUTO_EXPOSURE;
    about.maxRenderSize = {from.width, from.height};
    about.displaySize   = {to.width, to.height};
    about.device        = ffxGetDeviceVK(ctx.device);
    if (ffxFsr2ContextCreate(&d_->context, &about) != FFX_OK) throw std::runtime_error("FSR 2 could not be started");
}

Upscaler::~Upscaler() { ffxFsr2ContextDestroy(&d_->context); }

void Upscaler::run(VkCommandBuffer cmd, const Input& in) {
    const auto picture = [&](VkImage image, VkImageView view, VkExtent2D size, VkFormat format, FfxResourceStates state) {
        return ffxGetTextureResourceVK(&d_->context, image, view, size.width, size.height, format, L"", state);
    };
    constexpr VkFormat         kLight = VK_FORMAT_R16G16B16A16_SFLOAT;
    FfxFsr2DispatchDescription what{};
    what.commandList            = ffxGetCommandListVK(cmd);
    what.color                  = picture(in.color, in.colorView, d_->from, kLight, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    what.depth                  = picture(in.depth, in.depthView, d_->from, VK_FORMAT_D32_SFLOAT, FFX_RESOURCE_STATE_COMPUTE_READ);
    what.motionVectors          = picture(in.motion, in.motionView, d_->from, kLight, FFX_RESOURCE_STATE_COMPUTE_READ);
    what.reactive               = picture(in.motion, in.reactiveView, d_->from, kLight, FFX_RESOURCE_STATE_COMPUTE_READ);
    what.output                 = picture(in.result, in.resultView, d_->to, kLight, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    what.jitterOffset           = {in.shift.x, in.shift.y};
    what.motionVectorScale      = {static_cast<float>(d_->from.width), static_cast<float>(d_->from.height)};
    what.renderSize             = {d_->from.width, d_->from.height};
    what.frameTimeDelta         = in.seconds * 1000.0f;
    what.preExposure            = 1.0f;
    what.reset                  = in.anew;
    what.cameraNear             = in.near_;
    what.cameraFar              = in.far_;
    what.cameraFovAngleVertical = in.angle;
    what.viewSpaceToMetersFactor = 1.0f;
    ffxFsr2ContextDispatch(&d_->context, &what);
}
