#include "assets/Sound.h"

#include "assets/Files.h"

#include <miniaudio.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {

constexpr float kLongSeconds = 10.0f;  // longer ones are decoded while they play

void open(ma_decoder& decoder, const std::vector<uint8_t>& file, ma_format format, int channels, int rate) {
    const ma_decoder_config config = ma_decoder_config_init(format, static_cast<ma_uint32>(channels), static_cast<ma_uint32>(rate));
    if (file.empty() || ma_decoder_init_memory(file.data(), file.size(), &config, &decoder) != MA_SUCCESS) {
        throw std::runtime_error("this is not a sound file that can be read (.wav, .ogg, .mp3 or .flac)");
    }
}

}  // namespace

bool isSoundFile(const std::string& path) {
    const std::string e = files::extension(path);
    return e == ".wav" || e == ".ogg" || e == ".mp3" || e == ".flac";
}

SoundData loadSound(const std::string& path) {
    SoundData  sound;
    sound.file = files::read(path);

    ma_decoder probe;
    open(probe, sound.file, ma_format_s16, 0, 0);
    sound.fileChannels = static_cast<int>(probe.outputChannels);
    sound.fileRate     = static_cast<int>(probe.outputSampleRate);
    ma_decoder_uninit(&probe);
    sound.channels = std::min(sound.fileChannels, 2);

    ma_decoder decoder;
    open(decoder, sound.file, ma_format_s16, sound.channels, kSoundRate);
    ma_uint64 length = 0;
    ma_decoder_get_length_in_pcm_frames(&decoder, &length);
    const auto channels = static_cast<size_t>(sound.channels);
    if (length > static_cast<ma_uint64>(kLongSeconds * kSoundRate)) {
        sound.frames = length;
        ma_decoder_uninit(&decoder);
        sound.file.shrink_to_fit();
        return sound;
    }
    // The length is only a hint: read until the end.
    constexpr size_t kPart = 16384;
    size_t           done  = 0;
    sound.samples.reserve((static_cast<size_t>(length) + kPart) * channels);
    while (true) {
        sound.samples.resize((done + kPart) * channels);
        ma_uint64 got = 0;
        ma_decoder_read_pcm_frames(&decoder, sound.samples.data() + done * channels, kPart, &got);
        done += static_cast<size_t>(got);
        if (got == 0) break;
    }
    ma_decoder_uninit(&decoder);
    sound.samples.resize(done * channels);
    sound.samples.shrink_to_fit();
    sound.file   = {};
    sound.frames = done;
    if (done == 0) throw std::runtime_error("the file contains no sound");
    return sound;
}

struct SoundStream::Decoder {
    ma_decoder decoder;
};

SoundStream::SoundStream(std::shared_ptr<const SoundData> sound) : sound_(std::move(sound)), decoder_(std::make_unique<Decoder>()) {
    open(decoder_->decoder, sound_->file, ma_format_f32, sound_->channels, kSoundRate);
}

SoundStream::~SoundStream() { ma_decoder_uninit(&decoder_->decoder); }

void SoundStream::seek(uint64_t frame) { ma_decoder_seek_to_pcm_frame(&decoder_->decoder, frame); }

void SoundStream::read(std::vector<float>& out, size_t frames, bool loop) {
    const auto channels = static_cast<size_t>(sound_->channels);
    bool       restarted = false;
    while (frames > 0) {
        const size_t before = out.size();
        out.resize(before + frames * channels);
        ma_uint64 got = 0;
        ma_decoder_read_pcm_frames(&decoder_->decoder, out.data() + before, frames, &got);
        out.resize(before + static_cast<size_t>(got) * channels);
        frames -= static_cast<size_t>(got);
        if (got > 0) {
            restarted = false;
            continue;
        }
        if (!loop || restarted || ma_decoder_seek_to_pcm_frame(&decoder_->decoder, 0) != MA_SUCCESS) return;
        restarted = true;
    }
}

float toDecibels(float amplitude) { return std::max(20.0f * std::log10(std::max(amplitude, 1e-5f)), -100.0f); }

SoundSummary summarize(const std::shared_ptr<const SoundData>& sound, size_t parts) {
    SoundSummary       s;
    const auto         channels = static_cast<size_t>(sound->channels);
    double             squares  = 0.0;
    float              peak     = 0.0f;
    size_t             frame    = 0, values = 0;
    s.peaks.assign(parts, 0.0f);
    auto add = [&](const float* p, size_t frames) {
        for (size_t i = 0; i < frames; ++i, ++frame) {
            float& part = s.peaks[std::min(static_cast<size_t>(static_cast<double>(frame) * static_cast<double>(parts) / static_cast<double>(sound->frames)), parts - 1)];
            for (size_t c = 0; c < channels; ++c) {
                const float v = std::min(std::abs(p[i * channels + c]), 1.0f);
                squares += static_cast<double>(v) * static_cast<double>(v);
                part = std::max(part, v);
                peak = std::max(peak, v);
            }
        }
        values += frames * channels;
    };
    std::vector<float> buffer;
    if (sound->streamed()) {
        SoundStream stream(sound);
        while (true) {
            buffer.clear();
            stream.read(buffer, 16384, false);
            if (buffer.empty()) break;
            add(buffer.data(), buffer.size() / channels);
        }
    } else {
        buffer.resize(sound->samples.size());
        std::transform(sound->samples.begin(), sound->samples.end(), buffer.begin(), [](int16_t v) { return static_cast<float>(v) / 32768.0f; });
        add(buffer.data(), buffer.size() / channels);
    }
    s.peakDb    = toDecibels(peak);
    s.averageDb = toDecibels(static_cast<float>(std::sqrt(squares / static_cast<double>(std::max<size_t>(values, 1)))));
    return s;
}
