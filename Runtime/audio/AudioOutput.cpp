#include "audio/AudioOutput.h"

#include <miniaudio.h>

#include <algorithm>

namespace {
constexpr auto kKeepOpen = std::chrono::seconds(10);
constexpr auto kTryAgain = std::chrono::seconds(5);

bool ready(const auto& future) { return future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
}  // namespace

AudioOutput::AudioOutput() = default;

AudioOutput::~AudioOutput() {
    if (closing_.valid()) closing_.wait();
    if (opening_.valid() && opening_.get()) state_ = State::On;
    if (state_ == State::On) ma_device_uninit(device_.get());
}

void AudioOutput::attach(AudioMixer& mixer) {
    const std::lock_guard lock(mutex_);
    mixers_.push_back(&mixer);
}

void AudioOutput::detach(AudioMixer& mixer) {
    const std::lock_guard lock(mutex_);  // also waits until the device no longer uses it
    std::erase(mixers_, &mixer);
}

void AudioOutput::callback(ma_device* device, void* output, const void*, unsigned int frames) {
    AudioOutput& self = *static_cast<AudioOutput*>(device->pUserData);  // the buffer is silent
    {
        const std::lock_guard lock(self.mutex_);
        for (AudioMixer* mixer : self.mixers_) mixer->render(static_cast<float*>(output), frames);
    }
    if (self.muted_) std::fill_n(static_cast<float*>(output), size_t(frames) * 2, 0.0f);
}

bool AudioOutput::open() {
    ma_device_config config  = ma_device_config_init(ma_device_type_playback);
    config.playback.format   = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate        = kSoundRate;
    config.dataCallback      = callback;
    config.pUserData         = this;
    auto device              = std::make_unique<ma_device>();
    if (ma_device_init(nullptr, &config, device.get()) != MA_SUCCESS) return false;
    name_ = device->playback.name;
    if (ma_device_start(device.get()) != MA_SUCCESS) {
        ma_device_uninit(device.get());
        return false;
    }
    device_ = std::move(device);
    return true;
}

AudioOutput::State AudioOutput::update() {
    const Clock::time_point now = Clock::now();
    bool                    needed = false;
    {
        const std::lock_guard lock(mutex_);
        needed = std::any_of(mixers_.begin(), mixers_.end(), [](const AudioMixer* m) { return m->running() && m->playing() > 0; });
    }
    if (ready(opening_)) {
        state_  = opening_.get() ? State::On : State::Failed;
        needed_ = now;
    }
    if (ready(closing_)) closing_.get();
    if (state_ == State::On) {
        if (needed) needed_ = now;
        else if (now - needed_ > kKeepOpen) {
            state_   = State::Off;
            closing_ = std::async(std::launch::async, [this] {
                ma_device_uninit(device_.get());
                device_.reset();
            });
        }
    } else if (needed && !opening_.valid() && !closing_.valid() && (state_ == State::Off || now - needed_ > kTryAgain)) {
        // While trying again, the game goes on without sound.
        if (state_ == State::Off) state_ = State::Starting;
        opening_ = std::async(std::launch::async, [this] { return open(); });
    }
    return state_;
}
