#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

constexpr int kSoundRate = 48000;  // samples per second of everything that is mixed

// A sound file in memory. Short ones are decoded once; long ones, such as music, stay compressed and are decoded while
// they play. Never changes, so all threads can read it.
struct SoundData {
    int                  channels = 1;  // 1 or 2
    uint64_t             frames   = 0;  // at kSoundRate
    std::vector<int16_t> samples;       // channels after another; empty for long ones
    std::vector<uint8_t> file;          // of long ones
    int                  fileChannels = 0, fileRate = 0;

    float seconds() const { return static_cast<float>(static_cast<double>(frames) / kSoundRate); }
    bool  streamed() const { return samples.empty(); }
};

bool      isSoundFile(const std::string& path);  // .wav, .ogg, .mp3, .flac
SoundData loadSound(const std::string& path);    // throws std::runtime_error; for any thread

// Decodes a long sound piece by piece.
class SoundStream {
public:
    explicit SoundStream(std::shared_ptr<const SoundData> sound);
    ~SoundStream();
    SoundStream(const SoundStream&) = delete;
    SoundStream& operator=(const SoundStream&) = delete;

    // Appends up to so many frames; fewer only at the end, which a loop doesn't have.
    void read(std::vector<float>& out, size_t frames, bool loop);
    void seek(uint64_t frame);

private:
    struct Decoder;
    std::shared_ptr<const SoundData> sound_;
    std::unique_ptr<Decoder>         decoder_;
};

// Loudness and shape, for people to see and for agents, which cannot hear.
struct SoundSummary {
    float              peakDb = -100.0f, averageDb = -100.0f;  // 0 = as loud as possible
    std::vector<float> peaks;  // 0 to 1, of equal parts of the sound
};
SoundSummary summarize(const std::shared_ptr<const SoundData>& sound, size_t parts);
float        toDecibels(float amplitude);  // at least -100
