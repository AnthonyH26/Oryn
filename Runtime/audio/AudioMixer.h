#pragma once

#include "assets/Sound.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

// Plays sounds into one stereo signal at kSoundRate. Controlled by the main thread; render() is called by whoever wants the
// result: the sound card's thread, or the main thread if the game runs at another pace than real time.
class AudioMixer {
public:
    AudioMixer();
    ~AudioMixer();
    AudioMixer(const AudioMixer&) = delete;
    AudioMixer& operator=(const AudioMixer&) = delete;

    using Voice = uint32_t;  // one sound that is playing; 0 = none, never reused

    struct Control {
        float left = 1.0f, right = 1.0f;  // volume. Changes are smoothed
        float pitch   = 1.0f;             // 2 = an octave higher and twice as fast
        bool  loop    = false;
        bool  audible = true;             // otherwise time passes, but nothing is mixed
    };
    struct Playing {
        Voice   voice = 0;
        Control control;       // to be applied
        float   time  = 0.0f;  // returned: seconds from the start of the sound
        bool    ended = false; // returned: it is gone
    };

    Voice play(std::shared_ptr<const SoundData> sound, const Control& control, float seconds = 0.0f);  // from there on
    void  stop(Voice voice, float fadeSeconds);  // it ends once the fade is over
    void  update(std::vector<Playing>& voices);  // all at once, as the mixer waits meanwhile
    size_t playing() const;

    // Adds the next frames to `out`, left and right after another.
    void render(float* out, size_t frames);

    // While not running, nothing is rendered and no time passes. Fades in and out within a few milliseconds.
    void setRunning(bool running) { running_ = running; }
    bool running() const { return running_; }
    void cut();  // silent at once; when it goes on, it fades in

    // Loudness of the result, 0 to 1 and more.
    struct Level {
        float peak = 0.0f, average = 0.0f;
    };
    Level recent() const { return {recentPeak_, recentAverage_}; }  // falls slowly, to be shown
    void  startMeasuring();
    Level measured() const;  // since startMeasuring()

private:
    struct State;

    static constexpr size_t kBlock = 480;  // frames that are mixed at a time: 10 ms
    static bool fill(State& s, float* out, size_t frames, size_t& got);
    void        block(float* out, size_t frames, bool running);

    mutable std::mutex                  mutex_;
    std::vector<std::unique_ptr<State>> voices_;  // by number
    Voice                               next_ = 1;
    std::atomic<bool>                   running_{true};
    float                               master_  = 0.0f;  // follows running_
    float                               limiter_ = 1.0f;
    std::atomic<float>                  recentPeak_{0.0f}, recentAverage_{0.0f};
    double                              squares_ = 0.0;
    uint64_t                            values_  = 0;
    float                               peak_    = 0.0f;
};
