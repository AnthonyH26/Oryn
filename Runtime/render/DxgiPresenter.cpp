#include "render/DxgiPresenter.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <vulkan/vulkan_win32.h>
#include <wrl/client.h>

#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

struct DxgiPresenter::State {
    struct Shared {
        ComPtr<ID3D11Texture2D> texture;
        VkImage                 image  = VK_NULL_HANDLE;
        VkDeviceMemory          memory = VK_NULL_HANDLE;
        uint64_t                free   = 0;  // the value of the fence from which on Direct3D no longer reads it
    };
    ComPtr<ID3D11Device5>        device;
    ComPtr<ID3D11DeviceContext4> context;
    ComPtr<IDXGISwapChain3>      swapchain;
    ComPtr<ID3D11Fence>          fence;
    std::array<Shared, kImages>  shared;
    uint64_t                     value = 0;
    uint32_t                     next  = 0;
    bool                         vsync = true, tearing = false;
};

namespace {

void check(HRESULT r, const char* what) {
    if (FAILED(r)) throw std::runtime_error(std::string(what) + " failed (" + std::to_string(static_cast<unsigned long>(r)) + ")");
}
void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(what) + " failed (" + std::to_string(static_cast<int>(r)) + ")");
}

struct Handle {
    HANDLE h = nullptr;
    ~Handle() { if (h) CloseHandle(h); }
};

}  // namespace

DxgiPresenter::DxgiPresenter(VulkanContext& ctx) : ctx_(ctx), state_(std::make_unique<State>()) {}

std::unique_ptr<DxgiPresenter> DxgiPresenter::create(VulkanContext& ctx, void* window, VkExtent2D extent, bool vsync) {
    if (!ctx.sharesWithDirect3D || !window) return nullptr;
    std::unique_ptr<DxgiPresenter> made(new DxgiPresenter(ctx));
    try {
        State& s = *made->state_;
        s.vsync  = vsync;

        // ---- Direct3D on the same graphics card ----
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2  props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props.pNext = &id;
        vkGetPhysicalDeviceProperties2(ctx.physicalDevice, &props);
        if (!id.deviceLUIDValid) return nullptr;
        LUID luid;
        static_assert(sizeof(luid) == VK_LUID_SIZE);
        std::memcpy(&luid, id.deviceLUID, sizeof(luid));
        ComPtr<IDXGIFactory5> factory;
        check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
        ComPtr<IDXGIAdapter> adapter;
        check(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)), "EnumAdapterByLuid");
        ComPtr<ID3D11Device>        device;
        ComPtr<ID3D11DeviceContext> context;
        const D3D_FEATURE_LEVEL     level = D3D_FEATURE_LEVEL_11_1;
        check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_SINGLETHREADED, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context), "D3D11CreateDevice");
        check(device.As(&s.device), "ID3D11Device5");
        check(context.As(&s.context), "ID3D11DeviceContext4");
        ComPtr<IDXGIDevice1> pacing;
        if (SUCCEEDED(device.As(&pacing))) pacing->SetMaximumFrameLatency(2);

        // ---- What the window shows ----
        BOOL tearing = FALSE;
        s.tearing    = !vsync && SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing;
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width       = extent.width;
        d.Height      = extent.height;
        d.Format      = DXGI_FORMAT_R10G10B10A2_UNORM;
        d.SampleDesc  = {1, 0};
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 3;
        d.Scaling     = DXGI_SCALING_NONE;
        d.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.AlphaMode   = DXGI_ALPHA_MODE_IGNORE;
        d.Flags       = s.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
        const HWND              hwnd = static_cast<HWND>(window);
        ComPtr<IDXGISwapChain1> swapchain;
        check(factory->CreateSwapChainForHwnd(s.device.Get(), hwnd, &d, nullptr, nullptr, &swapchain), "CreateSwapChainForHwnd");
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        check(swapchain.As(&s.swapchain), "IDXGISwapChain3");
        constexpr DXGI_COLOR_SPACE_TYPE kSpace = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        UINT                            support = 0;
        check(s.swapchain->CheckColorSpaceSupport(kSpace, &support), "CheckColorSpaceSupport");
        if (!(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)) return nullptr;
        check(s.swapchain->SetColorSpace1(kSpace), "SetColorSpace1");

        // ---- The fence ----
        check(s.device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&s.fence)), "CreateFence");
        Handle fence;
        check(s.fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fence.h), "CreateSharedHandle");
        VkSemaphoreTypeCreateInfo timeline{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        timeline.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        si.pNext = &timeline;
        check(vkCreateSemaphore(ctx.device, &si, nullptr, &made->semaphore_), "vkCreateSemaphore");
        const auto importSemaphore = reinterpret_cast<PFN_vkImportSemaphoreWin32HandleKHR>(vkGetDeviceProcAddr(ctx.device, "vkImportSemaphoreWin32HandleKHR"));
        const auto handleTypes     = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(vkGetDeviceProcAddr(ctx.device, "vkGetMemoryWin32HandlePropertiesKHR"));
        if (!importSemaphore || !handleTypes) return nullptr;
        VkImportSemaphoreWin32HandleInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        ii.semaphore  = made->semaphore_;
        ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
        ii.handle     = fence.h;
        check(importSemaphore(ctx.device, &ii), "vkImportSemaphoreWin32HandleKHR");

        // ---- The images ----
        constexpr auto kType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
        for (State::Shared& shared : s.shared) {
            D3D11_TEXTURE2D_DESC t{};
            t.Width      = extent.width;
            t.Height     = extent.height;
            t.MipLevels  = 1;
            t.ArraySize  = 1;
            t.Format     = d.Format;
            t.SampleDesc = {1, 0};
            t.Usage      = D3D11_USAGE_DEFAULT;
            t.BindFlags  = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            t.MiscFlags  = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            check(s.device->CreateTexture2D(&t, nullptr, &shared.texture), "CreateTexture2D");
            ComPtr<IDXGIResource1> resource;
            check(shared.texture.As(&resource), "IDXGIResource1");
            Handle memory;
            check(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &memory.h), "CreateSharedHandle");

            VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
            external.handleTypes = kType;
            VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ci.pNext       = &external;
            ci.imageType   = VK_IMAGE_TYPE_2D;
            ci.format      = kFormat;
            ci.extent      = {extent.width, extent.height, 1};
            ci.mipLevels   = 1;
            ci.arrayLayers = 1;
            ci.samples     = VK_SAMPLE_COUNT_1_BIT;
            ci.tiling      = VK_IMAGE_TILING_OPTIMAL;
            ci.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            check(vkCreateImage(ctx.device, &ci, nullptr, &shared.image), "vkCreateImage");
            VkMemoryRequirements needed;
            vkGetImageMemoryRequirements(ctx.device, shared.image, &needed);
            VkMemoryWin32HandlePropertiesKHR possible{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
            check(handleTypes(ctx.device, kType, memory.h, &possible), "vkGetMemoryWin32HandlePropertiesKHR");
            const uint32_t types = needed.memoryTypeBits & possible.memoryTypeBits;
            if (!types) return nullptr;
            VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
            dedicated.image = shared.image;
            VkImportMemoryWin32HandleInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
            import.pNext      = &dedicated;
            import.handleType = kType;
            import.handle     = memory.h;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.pNext          = &import;
            ai.allocationSize = needed.size;
            while (!(types >> ai.memoryTypeIndex & 1u)) ++ai.memoryTypeIndex;
            check(vkAllocateMemory(ctx.device, &ai, nullptr, &shared.memory), "vkAllocateMemory");
            check(vkBindImageMemory(ctx.device, shared.image, shared.memory, 0), "vkBindImageMemory");
        }
        return made;
    } catch (const std::exception& e) {
        std::cout << "HDR is not possible: " << e.what() << std::endl;
        return nullptr;
    }
}

DxgiPresenter::~DxgiPresenter() {
    for (State::Shared& s : state_->shared) {
        vkDestroyImage(ctx_.device, s.image, nullptr);
        vkFreeMemory(ctx_.device, s.memory, nullptr);
    }
    vkDestroySemaphore(ctx_.device, semaphore_, nullptr);
    // The window is only free for another swapchain once Direct3D has really let go of this one.
    state_->swapchain.Reset();
    if (state_->context) {
        state_->context->ClearState();
        state_->context->Flush();
    }
}

std::vector<VkImage> DxgiPresenter::images() const {
    std::vector<VkImage> out;
    for (const State::Shared& s : state_->shared) out.push_back(s.image);
    return out;
}

uint32_t DxgiPresenter::next() { return state_->next; }
uint64_t DxgiPresenter::free(uint32_t image) const { return state_->shared[image].free; }
uint64_t DxgiPresenter::drawn(uint32_t) const { return state_->value + 1; }

VkResult DxgiPresenter::present(uint32_t image) {
    State& s = *state_;
    s.context->Wait(s.fence.Get(), ++s.value);
    ComPtr<ID3D11Texture2D> screen;
    if (FAILED(s.swapchain->GetBuffer(0, IID_PPV_ARGS(&screen)))) return VK_ERROR_DEVICE_LOST;
    s.context->CopyResource(screen.Get(), s.shared[image].texture.Get());
    s.context->Signal(s.fence.Get(), ++s.value);
    s.shared[image].free = s.value;
    s.next               = (image + 1) % kImages;
    return FAILED(s.swapchain->Present(s.vsync ? 1u : 0u, s.tearing ? DXGI_PRESENT_ALLOW_TEARING : 0u)) ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

#else

struct DxgiPresenter::State {};
DxgiPresenter::DxgiPresenter(VulkanContext& ctx) : ctx_(ctx) {}
DxgiPresenter::~DxgiPresenter() = default;
std::unique_ptr<DxgiPresenter> DxgiPresenter::create(VulkanContext&, void*, VkExtent2D, bool) { return nullptr; }
std::vector<VkImage>           DxgiPresenter::images() const { return {}; }
uint32_t                       DxgiPresenter::next() { return 0; }
uint64_t                       DxgiPresenter::free(uint32_t) const { return 0; }
uint64_t                       DxgiPresenter::drawn(uint32_t) const { return 0; }
VkResult                       DxgiPresenter::present(uint32_t) { return VK_ERROR_DEVICE_LOST; }

#endif
