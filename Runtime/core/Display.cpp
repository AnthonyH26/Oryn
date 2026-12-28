#include "core/Display.h"

#include "core/Window.h"
#include "render/Renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

// Windows only looks at the clock about 64 times per second unless one asks for more.
void sleepUntil(std::chrono::steady_clock::time_point when) {
    using namespace std::chrono;
    const auto margin = microseconds(500);  // the rest is spent waiting actively, to be exact
#ifdef _WIN32
    static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const auto          left  = duration_cast<nanoseconds>(when - margin - steady_clock::now()).count() / 100;
    if (timer && left > 0) {
        LARGE_INTEGER due;
        due.QuadPart = -left;
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
    }
#else
    std::this_thread::sleep_until(when - margin);
#endif
    while (steady_clock::now() < when) std::this_thread::yield();
}

}  // namespace

std::vector<std::string> displayResolutions(const Window& window) {
    std::vector<std::string> list{GameSettings::kAutomatic};
    const auto               sizes = window.displaySizes();
    if (sizes.empty()) return list;
    // Those that fill the screen without bars; if there are hardly any, all of them.
    const glm::ivec2        full = window.displaySize();
    std::vector<glm::ivec2> fitting;
    for (const glm::ivec2& s : sizes) if (std::abs(static_cast<float>(s.x) / static_cast<float>(s.y) - static_cast<float>(full.x) / static_cast<float>(full.y)) < 0.02f) fitting.push_back(s);
    for (const glm::ivec2& s : fitting.size() >= 3 ? fitting : sizes) list.push_back(std::to_string(s.x) + " x " + std::to_string(s.y));
    return list;
}

Display::Display(Window& window, Renderer& renderer, int width, int height)
    : window_(window), renderer_(renderer), width_(width), height_(height), fullscreen_(window.fullscreen()), resolution_(GameSettings::kAutomatic) {}

void Display::applyHdr(const GameSettings& settings) {
    const auto now = std::chrono::steady_clock::now();
    if (!settings.find(GameSettings::kHdr) || (revision_ == settings.revision() && now < lookAgain_)) return;
    lookAgain_ = now + std::chrono::seconds(1);
    const auto screen = settings.on(GameSettings::kHdr) ? screens_.of(window_) : std::nullopt;
    if (!screen) return renderer_.setHdr(std::nullopt);
    const float white = std::min(screen->white * static_cast<float>(settings.number(GameSettings::kHdrBrightness, 1.0)), screen->peak);
    renderer_.setHdr(Renderer::Hdr{white, screen->peak});
}

void Display::apply(const GameSettings& settings) {
    applyHdr(settings);
    if (revision_ == settings.revision()) return;
    revision_ = settings.revision();
    const bool        fullscreen = settings.on(GameSettings::kFullscreen);
    const auto        value      = settings.value(GameSettings::kResolution);
    const std::string resolution = value ? std::get<std::string>(*value) : GameSettings::kAutomatic;
    if (fullscreen != fullscreen_ || resolution != resolution_) {
        int        w = width_, h = height_;
        const bool exact = readResolution(resolution, w, h);
        window_.setMode(fullscreen, w, h, exact);
        fullscreen_ = fullscreen, resolution_ = resolution;
    }
    renderer_.setQuality(Quality::chosen(settings, renderer_.suggestedQuality()));
    renderer_.setVsync(settings.on(GameSettings::kVsync));
    const std::string limit = settings.text(GameSettings::kFpsLimit);
    limit_                  = std::max(std::atoi(limit.c_str()), 0);
}

void Display::wait() {
    if (limit_ <= 0) return;
    using namespace std::chrono;
    const auto now  = steady_clock::now();
    const auto step = nanoseconds(1'000'000'000 / limit_);
    next_ += step;
    if (next_ < now - step || next_ > now + 2 * step) next_ = now;  // far too late: don't hurry to catch up
    else sleepUntil(next_);
}
