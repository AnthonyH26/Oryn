#include "core/HdrScreen.h"

#include "core/Window.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <dxgi1_6.h>
#include <wrl/client.h>

#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <algorithm>
#include <cwchar>
#include <vector>

using Microsoft::WRL::ComPtr;

struct HdrScreens::State {
    ComPtr<IDXGIFactory1> factory;
};

namespace {

// The brightness of white in all programs that know nothing of HDR: a slider in the settings of Windows.
float whiteOf(const wchar_t* device) {
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return 200.0f;
    std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr) != ERROR_SUCCESS) return 200.0f;
    for (UINT32 i = 0; i < paths; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), path[i].sourceInfo.adapterId, path[i].sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS || std::wcscmp(name.viewGdiDeviceName, device) != 0) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL level{};
        level.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(level), path[i].targetInfo.adapterId, path[i].targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&level.header) == ERROR_SUCCESS && level.SDRWhiteLevel > 0) return static_cast<float>(level.SDRWhiteLevel) * 80.0f / 1000.0f;
    }
    return 200.0f;
}

}  // namespace

HdrScreens::HdrScreens() : state_(std::make_unique<State>()) {}
HdrScreens::~HdrScreens() = default;

std::optional<HdrScreen> HdrScreens::of(const Window& window) {
    const HMONITOR monitor = MonitorFromWindow(glfwGetWin32Window(window.handle()), MONITOR_DEFAULTTONEAREST);
    if (!state_->factory || !state_->factory->IsCurrent()) {
        state_->factory.Reset();
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&state_->factory)))) return std::nullopt;
    }
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; state_->factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf()) == S_OK; ++a) {
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) == S_OK; ++o) {
            ComPtr<IDXGIOutput6> screen;
            DXGI_OUTPUT_DESC1    d{};
            if (FAILED(output.As(&screen)) || FAILED(screen->GetDesc1(&d)) || d.Monitor != monitor) continue;
            if (d.ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) return std::nullopt;
            HdrScreen result{whiteOf(d.DeviceName), d.MaxLuminance > 0.0f ? d.MaxLuminance : 1000.0f};
            result.peak = std::max(result.peak, result.white);
            return result;
        }
    }
    return std::nullopt;
}

#else

struct HdrScreens::State {};
HdrScreens::HdrScreens()  = default;
HdrScreens::~HdrScreens() = default;
std::optional<HdrScreen> HdrScreens::of(const Window&) { return std::nullopt; }

#endif
