#pragma once

#include <memory>
#include <optional>

class Window;

// What an HDR screen can show, in nits.
struct HdrScreen {
    float white = 200.0f;   // paper, as set in Windows for everything that is not HDR
    float peak  = 1000.0f;  // the brightest

    bool operator==(const HdrScreen&) const = default;
};

// Looks whether the screen that a window is on shows HDR at the moment, which can change at any time: by moving the window, and in
// the settings of Windows.
class HdrScreens {
public:
    HdrScreens();
    ~HdrScreens();
    std::optional<HdrScreen> of(const Window& window);  // none if it is off or not possible. Takes well below a millisecond

private:
    struct State;
    std::unique_ptr<State> state_;
};
