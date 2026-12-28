#pragma once

#include "audio/AudioMixer.h"

#include <chrono>
#include <future>
#include <string>

struct ma_device;

// The sound card. Opened in the background when there is something to hear, and released again after a while of silence, as
// an open one keeps the computer from sleeping.
class AudioOutput {
public:
    AudioOutput();
    ~AudioOutput();
    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // The mixer is heard until it is detached.
    void attach(AudioMixer& mixer);
    void detach(AudioMixer& mixer);

    enum class State { Off, Starting, On, Failed };
    State       update();  // call regularly; starts and stops the device as needed
    State       state() const { return state_; }
    std::string device() const { return state_ == State::On ? name_ : ""; }

    void setMuted(bool muted) { muted_ = muted; }  // time goes on for the sounds
    bool muted() const { return muted_; }

private:
    using Clock = std::chrono::steady_clock;
    static void callback(ma_device* device, void* output, const void* input, unsigned int frames);
    bool        open();

    std::unique_ptr<ma_device> device_;
    std::string                name_;
    State                      state_ = State::Off;
    std::future<bool>          opening_;
    std::future<void>          closing_;
    Clock::time_point          needed_{};  // when there last was something to hear
    std::mutex                 mutex_;     // for mixers_
    std::vector<AudioMixer*>   mixers_;
    std::atomic<bool>          muted_{false};
};
