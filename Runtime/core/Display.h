#pragma once

#include "core/HdrScreen.h"
#include "game/GameSettings.h"

#include <chrono>
#include <string>
#include <vector>

class Renderer;
class Window;

// Resolutions to offer for the display that the window is on, the smallest first after "Automatic".
std::vector<std::string> displayResolutions(const Window& window);

// Much more exact than std::this_thread::sleep_until(). `exactly` waits actively for the last half of a millisecond.
void sleepUntil(std::chrono::steady_clock::time_point when, bool exactly = true);

// Makes the window and the renderer do what the settings say: full screen, resolution, vertical sync and the limit of the frame rate,
// the quality of the picture and HDR.
class Display {
public:
    // The size at 100 % display scaling is for a window whose resolution is "Automatic".
    Display(Window& window, Renderer& renderer, int width, int height);

    // Cheap if nothing has changed. Also looks from time to time whether the screen shows HDR now, if the game supports it.
    void apply(const GameSettings& settings);
    void wait();                               // at the end of each frame, until the next one is due

private:
    Window&     window_;
    Renderer&   renderer_;
    int         width_, height_;
    uint64_t    revision_ = 0;
    bool        fullscreen_;
    std::string resolution_;
    void applyHdr(const GameSettings& settings);

    HdrScreens  screens_;
    std::chrono::steady_clock::time_point lookAgain_{};
    int         limit_ = 0;  // frames per second; 0 = none
    std::chrono::steady_clock::time_point next_{};
};
