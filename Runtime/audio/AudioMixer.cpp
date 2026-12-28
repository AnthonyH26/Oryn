#include "audio/AudioMixer.h"

#include <algorithm>
#include <cmath>

struct AudioMixer::State {
    Voice                            id = 0;
    std::shared_ptr<const SoundData> sound;
    std::unique_ptr<SoundStream>     stream;  // of long sounds
    std::vector<float>               pending; // decoded, but not played yet
    Control                          control;
    double                           position = 0.0;  // in frames; for streams, within `pending`
    double                           time     = 0.0;  // in frames of the sound
    float                            left = 0.0f, right = 0.0f;
    float                            fade = 1.0f, fadeStep = 0.0f;  // per frame
    bool                             fresh = true, ended = false;
};

AudioMixer::AudioMixer()  = default;
AudioMixer::~AudioMixer() = default;

AudioMixer::Voice AudioMixer::play(std::shared_ptr<const SoundData> sound, const Control& control, float seconds) {
    if (!sound || sound->frames == 0) return 0;
    auto state     = std::make_unique<State>();
    state->sound   = std::move(sound);
    state->control = control;
    const double from = std::clamp(std::floor(static_cast<double>(seconds) * kSoundRate), 0.0, static_cast<double>(state->sound->frames - 1));
    state->time       = from;
    if (!state->sound->streamed()) state->position = from;
    else {
        state->stream = std::make_unique<SoundStream>(state->sound);
        if (from > 0.0) state->stream->seek(static_cast<uint64_t>(from));
        state->pending.reserve(kBlock * 8);
    }
    const std::lock_guard lock(mutex_);
    state->id = next_++;
    voices_.push_back(std::move(state));
    return voices_.back()->id;
}

namespace {
template <typename List>
auto* find(List& voices, AudioMixer::Voice id) {
    const auto it = std::lower_bound(voices.begin(), voices.end(), id, [](const auto& s, AudioMixer::Voice v) { return s->id < v; });
    return it != voices.end() && (*it)->id == id ? it->get() : nullptr;
}
}  // namespace

void AudioMixer::stop(Voice voice, float fadeSeconds) {
    const std::lock_guard lock(mutex_);
    if (State* s = find(voices_, voice)) s->fadeStep = std::min(s->fadeStep, -1.0f / (std::max(fadeSeconds, 0.005f) * kSoundRate));
}

void AudioMixer::update(std::vector<Playing>& voices) {
    std::vector<std::unique_ptr<State>> gone;  // freed without making the mixer wait
    const std::lock_guard               lock(mutex_);
    for (Playing& p : voices) {
        State* s = find(voices_, p.voice);
        p.ended  = !s || s->ended;
        if (!s) continue;
        s->control = p.control;
        p.time     = static_cast<float>(s->time / kSoundRate);
    }
    for (auto& s : voices_) if (s->ended) gone.push_back(std::move(s));
    if (!gone.empty()) std::erase(voices_, nullptr);
}

size_t AudioMixer::playing() const {
    const std::lock_guard lock(mutex_);
    return voices_.size();
}

void AudioMixer::cut() {
    const std::lock_guard lock(mutex_);
    master_ = 0.0f;
}

void AudioMixer::startMeasuring() {
    const std::lock_guard lock(mutex_);
    squares_ = 0.0;
    values_  = 0;
    peak_    = 0.0f;
}

AudioMixer::Level AudioMixer::measured() const {
    const std::lock_guard lock(mutex_);
    return {peak_, values_ ? static_cast<float>(std::sqrt(squares_ / static_cast<double>(values_))) : 0.0f};
}

void AudioMixer::render(float* out, size_t frames) {
    const std::lock_guard lock(mutex_);
    while (frames > 0) {
        const bool   running = running_;
        const size_t n       = std::min(frames, kBlock);
        if (running || master_ > 0.0f) block(out, n, running);
        out += n * 2;
        frames -= n;
    }
    if (!running_) recentPeak_ = recentAverage_ = 0.0f;
}

// Writes the next frames of the sound with its own channels, at its pitch. Returns false at the end; `got` tells how many there were.
bool AudioMixer::fill(State& s, float* out, size_t frames, size_t& got) {
    const auto   channels = static_cast<size_t>(s.sound->channels);
    const double pitch = std::clamp(static_cast<double>(s.control.pitch), 0.01, 16.0), length = static_cast<double>(s.sound->frames);
    got                = frames;
    bool more          = true;

    if (s.stream) {
        const double end    = s.position + pitch * static_cast<double>(frames);
        const size_t wanted = static_cast<size_t>(end) + 2, have = s.pending.size() / channels;
        if (wanted > have) s.stream->read(s.pending, wanted - have, s.control.loop);
        const size_t available = s.pending.size() / channels;
        for (size_t i = 0; i < frames; ++i) {
            const double at = s.position + pitch * static_cast<double>(i);
            const auto   a  = static_cast<size_t>(at);
            if (a >= available) {
                got  = i;
                more = false;
                break;
            }
            const size_t b = std::min(a + 1, available - 1);
            const auto   t = static_cast<float>(at - static_cast<double>(a));
            for (size_t c = 0; c < channels; ++c) out[i * channels + c] = s.pending[a * channels + c] * (1.0f - t) + s.pending[b * channels + c] * t;
        }
        const size_t used = std::min(static_cast<size_t>(end), available);
        s.pending.erase(s.pending.begin(), s.pending.begin() + static_cast<std::ptrdiff_t>(used * channels));
        s.position = end - static_cast<double>(used);
        s.time += pitch * static_cast<double>(got);
        if (s.control.loop) s.time = std::fmod(s.time, length);
        return more;
    }

    constexpr float kScale  = 1.0f / 32768.0f;
    const int16_t*  samples = s.sound->samples.data();
    const auto      total   = static_cast<size_t>(s.sound->frames);
    if (pitch == 1.0 && s.position == std::floor(s.position)) {  // the usual case
        size_t done = 0;
        while (done < frames) {
            const auto     at = static_cast<size_t>(s.position);
            const size_t   n  = std::min(frames - done, total - at);
            const int16_t* p  = samples + at * channels;
            float*         o  = out + done * channels;
            for (size_t i = 0; i < n * channels; ++i) o[i] = static_cast<float>(p[i]) * kScale;
            done += n;
            s.position += static_cast<double>(n);
            if (s.position < length) continue;
            s.position = 0.0;
            if (s.control.loop) continue;
            more = false;
            break;
        }
        got = done;
    } else {
        for (size_t i = 0; i < frames; ++i) {
            const auto   a = static_cast<size_t>(s.position);
            const size_t b = a + 1 < total ? a + 1 : s.control.loop ? 0 : a;
            const auto   t = static_cast<float>(s.position - static_cast<double>(a));
            for (size_t c = 0; c < channels; ++c) out[i * channels + c] = (static_cast<float>(samples[a * channels + c]) * (1.0f - t) + static_cast<float>(samples[b * channels + c]) * t) * kScale;
            s.position += pitch;
            if (s.position < length) continue;
            s.position = std::fmod(s.position, length);
            if (s.control.loop) continue;
            got  = i + 1;
            more = false;
            break;
        }
    }
    s.time = more ? s.position : length;
    return more;
}

void AudioMixer::block(float* out, size_t frames, bool running) {
    float       bus[kBlock * 2] = {}, sound[kBlock * 2];
    const float per = 1.0f / static_cast<float>(frames);
    for (const auto& voice : voices_) {
        State& s = *voice;
        if (s.ended) continue;
        const float fade = std::clamp(s.fade + s.fadeStep * static_cast<float>(frames), 0.0f, 1.0f);
        const float left = s.control.audible ? s.control.left * fade : 0.0f, right = s.control.audible ? s.control.right * fade : 0.0f;
        if (s.fresh) {  // starts at once, so that the attack of the sound is not lost
            s.left  = left;
            s.right = right;
            s.fresh = false;
        }
        s.fade     = fade;
        bool more  = fade > 0.0f || s.fadeStep >= 0.0f;
        if (left == 0.0f && right == 0.0f && s.left == 0.0f && s.right == 0.0f && !s.stream) {
            // Nothing to hear: only the time goes on.
            const double length = static_cast<double>(s.sound->frames);
            s.position += static_cast<double>(s.control.pitch) * static_cast<double>(frames);
            if (s.position >= length) {
                if (!s.control.loop) more = false;
                s.position = std::fmod(s.position, length);
            }
            s.time = s.position;
        } else {
            size_t got = 0;
            more &= fill(s, sound, frames, got);
            const float dl = (left - s.left) * per, dr = (right - s.right) * per;
            const float l0 = s.left, r0 = s.right;
            if (s.sound->channels == 1) {
                for (size_t i = 0; i < got; ++i) {
                    bus[i * 2] += sound[i] * (l0 + dl * static_cast<float>(i));
                    bus[i * 2 + 1] += sound[i] * (r0 + dr * static_cast<float>(i));
                }
            } else {
                for (size_t i = 0; i < got; ++i) {
                    bus[i * 2] += sound[i * 2] * (l0 + dl * static_cast<float>(i));
                    bus[i * 2 + 1] += sound[i * 2 + 1] * (r0 + dr * static_cast<float>(i));
                }
            }
            s.left  = left;
            s.right = right;
        }
        s.ended = !more;
    }

    // Many loud sounds together are turned down instead of being distorted.
    float peak = 0.0f;
    for (size_t i = 0; i < frames * 2; ++i) peak = std::max(peak, std::abs(bus[i]));
    const float limit  = peak * limiter_ > 0.98f ? 0.98f / peak : std::min(1.0f, limiter_ + 0.01f);
    const float target = running ? 1.0f : 0.0f;
    const float from = limiter_ * master_, by = (limit * target - from) * per;
    limiter_ = limit;
    master_  = target;
    double squares = 0.0;
    float  result  = 0.0f;
    for (size_t i = 0; i < frames; ++i) {
        const float gain = from + by * static_cast<float>(i);
        for (size_t c = 0; c < 2; ++c) {
            const float v = std::clamp(bus[i * 2 + c] * gain, -1.0f, 1.0f);
            out[i * 2 + c] += v;
            squares += static_cast<double>(v) * static_cast<double>(v);
            result = std::max(result, std::abs(v));
        }
    }
    squares_ += squares;
    values_ += frames * 2;
    peak_                = std::max(peak_, result);
    const float seconds  = static_cast<float>(frames) / kSoundRate;
    const float average  = static_cast<float>(std::sqrt(squares / static_cast<double>(frames * 2)));
    recentPeak_          = std::max(result, recentPeak_ * std::exp(-seconds * 4.0f));
    recentAverage_       = recentAverage_ + (average - recentAverage_) * std::min(seconds * 8.0f, 1.0f);
}
