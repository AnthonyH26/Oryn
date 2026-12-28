// Tests of sound: decoding, mixing and what a game sounds like. They need no sound card, as the result is measured.
#include "assets/Sound.h"
#include "audio/AudioMixer.h"
#include "audio/SoundLibrary.h"
#include "check.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/Snapshot.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>

using oryn::Event;

namespace {

std::filesystem::path folder() {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "audio";
    std::filesystem::create_directories(dir);
    return dir;
}

// A 16-bit .wav file with a tone. Frequencies are per channel.
std::string tone(const char* name, float seconds, float amplitude, std::vector<float> frequencies = {440.0f}, uint32_t rate = 48000) {
    const auto           channels = static_cast<uint16_t>(frequencies.size());
    std::vector<int16_t> samples;
    for (uint32_t i = 0; i < static_cast<uint32_t>(seconds * static_cast<float>(rate) + 0.5f); ++i)
        for (const float f : frequencies) samples.push_back(static_cast<int16_t>(std::lround(32767.0 * amplitude * std::sin(6.283185307 * f * i / rate))));
    const auto     bytes = static_cast<uint32_t>(samples.size() * 2);
    const auto     path  = (folder() / name).string();
    std::ofstream  file(path, std::ios::binary);
    auto           put   = [&](auto v) { file.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
    file.write("RIFF", 4); put(uint32_t(36 + bytes)); file.write("WAVEfmt ", 8);
    put(uint32_t(16)); put(uint16_t(1)); put(channels); put(rate); put(uint32_t(rate * channels * 2)); put(uint16_t(channels * 2)); put(uint16_t(16));
    file.write("data", 4); put(bytes);
    file.write(reinterpret_cast<const char*>(samples.data()), bytes);
    return path;
}

std::shared_ptr<const SoundData> data(const std::string& path) { return std::make_shared<const SoundData>(loadSound(path)); }

struct Loud {
    float left = 0.0f, right = 0.0f;
};
Loud loudness(const std::vector<float>& mix) {
    Loud l;
    for (size_t i = 0; i < mix.size(); i += 2) {
        l.left  = std::max(l.left, std::abs(mix[i]));
        l.right = std::max(l.right, std::abs(mix[i + 1]));
    }
    return l;
}
std::vector<float> render(AudioMixer& mixer, float seconds) {
    std::vector<float> out(static_cast<size_t>(seconds * kSoundRate + 0.5f) * 2, 0.0f);
    mixer.render(out.data(), out.size() / 2);
    return out;
}
float largestStep(const std::vector<float>& mix) {
    float step = 0.0f;
    for (size_t i = 2; i < mix.size(); ++i) step = std::max(step, std::abs(mix[i] - mix[i - 2]));
    return step;
}
bool near(float a, float b, float limit = 0.01f) { return std::abs(a - b) < limit; }

void testFiles() {
    const auto beep = data(tone("beep.wav", 0.5f, 0.5f));
    CHECK(beep->channels == 1 && beep->frames == 24000 && !beep->streamed() && beep->samples.size() == 24000 && beep->file.empty());
    const auto slow = data(tone("slow.wav", 0.5f, 0.5f, {440.0f, 220.0f}, 22050));  // converted
    CHECK(slow->channels == 2 && slow->fileRate == 22050 && near(slow->seconds(), 0.5f, 0.002f));
    const SoundSummary s = summarize(beep, 10);
    CHECK(near(s.peakDb, -6.0f, 0.1f) && near(s.averageDb, -9.0f, 0.1f) && s.peaks.size() == 10 && near(s.peaks[5], 0.5f));

    const auto song = data(tone("song.wav", 12.0f, 0.25f));
    CHECK(song->streamed() && near(song->seconds(), 12.0f, 0.001f) && near(summarize(song, 4).peaks[3], 0.25f));
    SoundStream        stream(song);
    std::vector<float> samples;
    stream.read(samples, 48000 * 30, true);
    CHECK(samples.size() == 48000 * 30 && near(samples[1000], samples[1000 + 48000 * 12], 1e-4f));
    samples.clear();
    SoundStream(song).read(samples, 48000 * 30, false);
    CHECK(samples.size() == 48000 * 12);

    std::ofstream(folder() / "broken.wav") << "this is no sound";
    std::string error;
    CHECK(SoundLibrary::load((folder() / "broken.wav").string(), error) == -1 && !error.empty());
    CHECK(SoundLibrary::load((folder() / "missing.wav").string(), error) == -1);
    CHECK(isSoundFile("a/B.OGG") && isSoundFile("x.mp3") && isSoundFile("x.flac") && !isSoundFile("x.png"));

    // The other formats, made from the samples of the project.
    const std::string examples = std::string(TEST_DATA_DIR) + "/../../assets/sounds/";
    const float       knock    = loadSound(examples + "knock.wav").seconds();
    for (const char* name : {"knock.mp3", "knock.flac"}) {
        const auto sound = data(std::string(TEST_DATA_DIR) + "/" + name);
        CHECK(near(sound->seconds(), knock, 0.06f) && summarize(sound, 4).peakDb > -4.0f && summarize(sound, 4).peaks[0] > 0.6f);
    }
    const auto calm = data(examples + "calm.ogg");
    CHECK(calm->streamed() && calm->channels == 2 && near(calm->seconds(), 24.0f, 0.001f) && near(summarize(calm, 4).peakDb, -6.0f, 1.0f));

    // Changed files are read again, but what is playing goes on.
    const std::string path = tone("changing.wav", 0.5f, 0.5f);
    const int         id   = SoundLibrary::load(path, error);
    const auto        old  = SoundLibrary::get(id).data;
    tone("changing.wav", 0.25f, 0.5f);
    CHECK(id >= 0 && SoundLibrary::reload(path, error) && SoundLibrary::get(id).data->frames == 12000 && old->frames == 24000);
    SoundLibrary::releaseUnused({});
    CHECK(!SoundLibrary::get(id).data && SoundLibrary::load(path, error) == id && SoundLibrary::get(id).data);
}

void testMixer() {
    const auto beep = data(tone("beep.wav", 0.5f, 0.5f)), song = data(tone("song.wav", 12.0f, 0.25f));
    AudioMixer mixer;
    CHECK(loudness(render(mixer, 0.1f)).left == 0.0f);

    const AudioMixer::Voice voice = mixer.play(beep, {.left = 1.0f, .right = 0.25f});
    Loud                    l     = loudness(render(mixer, 0.4f));
    CHECK(voice && near(l.left, 0.5f) && near(l.right, 0.125f) && mixer.playing() == 1);
    std::vector<AudioMixer::Playing> list{{voice, {.left = 1.0f, .right = 0.25f}}};
    mixer.update(list);
    CHECK(near(list[0].time, 0.4f, 0.001f) && !list[0].ended);
    l = loudness(render(mixer, 0.2f));
    mixer.update(list);
    CHECK(list[0].ended && mixer.playing() == 0 && loudness(render(mixer, 0.1f)).left == 0.0f);

    // Twice as fast, in loops, and long ones, which are decoded meanwhile.
    for (const auto& sound : {beep, song}) {
        AudioMixer m;
        list = {{m.play(sound, {.pitch = 2.0f}), {.pitch = 2.0f}}, {m.play(sound, {.loop = true}), {.loop = true}}};
        render(m, sound->seconds() * 0.4f);
        m.update(list);
        CHECK(near(list[0].time, sound->seconds() * 0.8f, 0.01f) && near(list[1].time, sound->seconds() * 0.4f, 0.01f));
        render(m, sound->seconds() * 0.8f);
        m.update(list);
        CHECK(list[0].ended && !list[1].ended && near(list[1].time, sound->seconds() * 0.2f, 0.01f));
        list.erase(list.begin());
        // Unheard, time goes on.
        list[0].control.audible = false;
        m.update(list);
        render(m, 0.02f);
        const Loud silent = loudness(render(m, 0.1f));
        m.update(list);
        CHECK(silent.left == 0.0f && near(list[0].time, sound->seconds() * 0.2f + 0.12f, 0.01f));
    }

    // Nothing clicks: when stopping, pausing and changing the volume, no step is larger than in the tone itself.
    AudioMixer         smooth;
    list                         = {{smooth.play(beep, {.loop = true}), {.loop = true}}};
    std::vector<float> mix       = render(smooth, 0.105f);
    auto               append    = [&](float seconds) { const auto more = render(smooth, seconds); mix.insert(mix.end(), more.begin(), more.end()); };
    const float        usual     = largestStep(mix);
    list[0].control.left = list[0].control.right = 0.2f;
    smooth.update(list);
    append(0.103f);
    smooth.setRunning(false);
    append(0.1f);
    CHECK(mix.back() == 0.0f);
    smooth.setRunning(true);
    append(0.1f);
    smooth.stop(list[0].voice, 0.02f);
    append(0.1f);
    smooth.update(list);
    CHECK(list[0].ended && mix.back() == 0.0f && largestStep(mix) < usual * 1.1f);

    // While paused, no time passes.
    list = {{smooth.play(beep, {}), {}}};
    smooth.setRunning(false);
    render(smooth, 3.0f);
    smooth.update(list);
    CHECK(!list[0].ended && list[0].time < 0.02f);

    // Many loud ones are turned down, not distorted.
    AudioMixer loud;
    for (int i = 0; i < 20; ++i) loud.play(beep, {});
    loud.startMeasuring();
    render(loud, 0.3f);
    CHECK(loud.measured().peak <= 1.0f && loud.measured().peak > 0.9f && near(loud.measured().average, 0.69f, 0.05f));
}

struct Play {
    Scene  scene;
    Camera camera;

    AudioSource& source(entt::entity e, const std::string& path) {
        AudioSource& s = scene.registry().get_or_emplace<AudioSource>(e);
        std::string  error;
        s.path    = path;
        s.soundId = SoundLibrary::load(path, error);
        return s;
    }
    static size_t count(const Runtime& r, Event::Type type) {
        return static_cast<size_t>(std::count_if(r.events().begin(), r.events().end(), [&](const Event& e) { return e.type == type; }));
    }
};

void testGame() {
    const std::string beep = tone("beep.wav", 0.5f, 0.5f), song = tone("song.wav", 12.0f, 0.25f);
    Play              p;
    const entt::entity ear = p.scene.addEmpty({0, 1, 0}), radio = p.scene.addSound(beep, -1, {4, 1, 0});
    p.scene.registry().emplace<AudioListener>(ear);
    CHECK(p.scene.name(radio) == "beep 1");
    AudioSource& s = p.source(radio, beep);
    s.loop         = true;
    s.fullDistance = 1.0f;
    s.range        = 10.0f;
    Runtime    runtime(p.scene, p.camera);
    GameAudio& audio = runtime.audio();
    runtime.step(0.2f, {});
    CHECK(audio.heard().size() == 1 && audio.listener() == p.scene.id(ear) && near(audio.heard()[0].distance, 4.0f) && near(audio.heard()[0].time, 0.2f, 0.02f));
    const float at4 = audio.heard()[0].volume;
    CHECK(at4 > 0.2f && at4 < 0.25f && audio.mixer().measured().peak > 0.1f && Play::count(runtime, Event::Type::SoundStart) == 1);

    // It gets quieter further away, and silent at the end of its range.
    auto volumeAt = [&](const glm::vec3& at) {
        p.scene.registry().get<Transform>(radio).position = at;
        runtime.step(0.1f, {});
        return audio.heard()[0].volume;
    };
    CHECK(near(volumeAt({0.5f, 1, 0}), 1.0f, 0.001f) && volumeAt({7, 1, 0}) < at4 * 0.5f && volumeAt({11, 1, 0}) == 0.0f);
    runtime.step(0.1f, {});
    CHECK(audio.mixer().measured().peak == 0.0f);
    volumeAt({0, 1, -3});

    // Volumes of groups, which can fade, and of everything.
    oryn::Game& game = runtime.game();
    const float full = audio.heard()[0].volume;
    CHECK(game.setVolume("Effects", 0.5f) && !game.setVolume("Nothing", 1.0f) && game.volume("Effects") == 0.5f);
    runtime.step(0.1f, {});
    CHECK(near(audio.heard()[0].volume, full * 0.5f, 0.001f));
    game.setVolume("Master", 0.0f, 1.0f);
    runtime.step(0.5f, {});
    CHECK(near(game.volume("Master"), 0.5f, 0.02f));
    runtime.step(0.6f, {});
    CHECK(game.volume("Master") == 0.0f && audio.heard()[0].volume == 0.0f);
    game.setVolume("Master", 1.0f);
    // The player's own volumes come on top of those.
    CHECK(game.setSetting("volume", 0.5) && game.setSetting("volume:Effects", 0.5) && game.setSetting("volume:Music", 0.0));
    runtime.step(0.1f, {});
    CHECK(near(audio.heard()[0].volume, full * 0.125f, 0.001f) && game.volume("Effects") == 0.5f);
    game.resetSettings();
    runtime.step(0.1f, {});
    CHECK(near(audio.heard()[0].volume, full * 0.5f, 0.001f));

    // From code.
    oryn::Entity entity = game.entity(p.scene.id(radio));
    CHECK(entity.soundPlaying());
    entity.stopSound();
    CHECK(!entity.soundPlaying());
    runtime.step(0.2f, {});
    CHECK(audio.count() == 0 && Play::count(runtime, Event::Type::SoundEnd) == 1);
    const oryn::SoundId music = game.playSound(song, {.loop = true, .group = "Music"});
    CHECK(music && !game.playSound("missing.wav") && entity.playSound());
    runtime.step(0.2f, {});
    CHECK(audio.count() == 2 && audio.heard()[0].file == "song.wav" && audio.heard()[0].distance < 0.0f && audio.heard()[0].entity == 0);
    game.stopSound(music, 0.1f);
    entity.destroy();  // it loops, so it ends too
    runtime.step(0.3f, {});
    CHECK(audio.count() == 0);
}

void testStarts() {
    const std::string  beep = tone("beep.wav", 0.5f, 0.5f), step = tone("step.wav", 0.1f, 0.5f);
    Play               p;
    const entt::entity ball = p.scene.add(PrimitiveType::Sphere, {0, 3, 0}), area = p.scene.addEmpty({0, 1, 0});
    p.source(ball, beep).start                                  = AudioSource::Start::Collision;
    p.scene.registry().emplace_or_replace<RigidBody>(area).type = RigidBody::Type::Trigger;
    // A sound of its own below the area.
    const entt::entity bell = p.scene.addSound(step, -1, {0, 1, 0});
    p.source(bell, step).start = AudioSource::Start::Enter;
    p.scene.setParent(bell, area);
    Runtime runtime(p.scene, p.camera);
    std::vector<std::string> started;
    runtime.game().on(Event::Type::SoundStart, [&](const Event& e) { started.push_back(e.text); });
    runtime.step(0.2f, {});
    CHECK(started.empty());
    runtime.step(2.0f, {});
    CHECK(started.size() >= 2 && started[0] == "step.wav" && std::find(started.begin(), started.end(), "beep.wav") != started.end());

    // Animation events, by name.
    GameAudio audio(nullptr);
    p.source(ball, step).start             = AudioSource::Start::Animation;
    p.scene.find<AudioSource>(ball)->event = "step";
    audio.happened(p.scene, p.scene.id(ball), AudioSource::Start::Animation, "jump", 1.0f);
    CHECK(audio.count() == 0);
    for (int i = 0; i < 30; ++i) audio.happened(p.scene, p.scene.id(ball), AudioSource::Start::Animation, "step", 1.0f);
    audio.update(p.scene, p.camera, 0.03f, [](bool, EntityId, const std::string&) {});
    CHECK(audio.count() == 8);  // no more overlap

    // Only the loudest are mixed; time goes on for the others.
    Play many;
    for (int i = 0; i < 100; ++i) many.source(many.scene.addSound(beep, -1, {float(i) * 0.2f, 0, 0}), beep);
    Runtime crowd(many.scene, many.camera);
    crowd.step(0.3f, {});
    CHECK(crowd.audio().count() == 100 && near(crowd.audio().heard().back().time, 0.3f, 0.02f));
    crowd.step(0.4f, {});
    CHECK(crowd.audio().count() == 0);
}

void testSaving() {
    Play               p;
    const entt::entity e = p.scene.addSound("", -1, {1, 2, 3}), ear = p.scene.addEmpty({0, 0, 0});
    AudioSource&       s = p.source(e, tone("beep.wav", 0.5f, 0.5f));
    s.start = AudioSource::Start::Animation;
    s.event = "step", s.volume = 0.5f, s.pitch = 1.5f, s.loop = true, s.group = "Ambience", s.fullDistance = 3.0f, s.range = 12.0f;
    const SceneSnapshot before(p.scene, {});
    p.scene.registry().emplace<AudioListener>(ear);
    p.scene.environment.audio = {0.8f, {{"Ambience", 0.25f}, {"Music", 0.5f}}};
    CHECK(!before.matches(p.scene));
    const std::string path = (folder() / "sound.scene").string();
    std::string       message;
    SceneState        state;
    CHECK(saveScene(path, p.scene.state(), p.camera, message) && loadScene(path, state, p.camera, message) && message.find("missing") == std::string::npos);
    Scene again;
    again.load(state);
    CHECK(again.matches(p.scene.state()));
    const entt::entity loaded = again.findById(p.scene.id(e));
    CHECK(loaded != entt::null && again.find<AudioSource>(loaded) && *again.find<AudioSource>(loaded) == s && again.environment.audio == p.scene.environment.audio);
    before.restore(p.scene, 0);
    CHECK(p.scene.environment.audio == AudioSettings{} && !p.scene.has<AudioListener>(p.scene.findById(again.id(again.entities()[1]))));
}

}  // namespace

std::string writeTone(const char* name, float seconds, float amplitude) { return tone(name, seconds, amplitude); }  // for agent_tests.cpp

void testAudio() {
    testFiles();
    testMixer();
    testGame();
    testStarts();
    testSaving();
}

// How long sound takes: engine_tests benchAudio. Not one of the automatic tests, as it depends on the computer.
void benchAudio() {
    using Clock = std::chrono::steady_clock;
    const std::string beep = tone("beep.wav", 0.5f, 0.05f), song = std::string(TEST_DATA_DIR) + "/../../assets/sounds/calm.ogg";
    for (const int sources : {10, 100, 1000}) {
        Play p;
        for (int i = 0; i < sources; ++i) {
            AudioSource& s = p.source(p.scene.addSound(beep, -1, {float(i % 40) - 20.0f, 0, float(i / 40)}), beep);
            s.loop         = true;
            s.range        = 100.0f;
        }
        GameAudio audio(nullptr);
        auto      nothing = [](bool, EntityId, const std::string&) {};
        audio.update(p.scene, p.camera, 0.01f, nothing);
        constexpr int kFrames = 500;
        double        control = 0.0;
        for (const float seconds : {0.0f, 0.01f}) {  // without and with mixing 10 ms
            const auto start = Clock::now();
            for (int i = 0; i < kFrames; ++i) audio.update(p.scene, p.camera, seconds, nothing);
            const double us = std::chrono::duration<double, std::micro>(Clock::now() - start).count() / kFrames;
            if (seconds == 0.0f) control = us;
            else std::cout << sources << " sources: " << control << " us per frame to control, " << us - control << " us to mix 10 ms\n";
        }
    }
    AudioMixer mixer;
    mixer.play(data(song), {.loop = true});
    const auto start = Clock::now();
    render(mixer, 20.0f);
    std::cout << "1 long sound: " << std::chrono::duration<double, std::micro>(Clock::now() - start).count() / 2000 << " us to decode and mix 10 ms\n";
}
