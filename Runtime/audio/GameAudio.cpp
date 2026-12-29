#include "audio/GameAudio.h"

#include "assets/Files.h"
#include "audio/AudioOutput.h"
#include "audio/SoundLibrary.h"
#include "scene/Camera.h"
#include "scene/Scene.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr size_t kMaxPerEntity = 8;     // that overlap, such as fast footsteps
constexpr float  kAudible      = 1e-4f;  // -80 dB
constexpr float  kCut          = 0.02f;  // seconds, so that stopping doesn't click

float* volumeOf(AudioSettings& settings, const std::string& group) {
    if (group.empty() || group == "Master") return &settings.volume;
    for (AudioGroup& g : settings.groups) if (g.name == group) return &g.volume;
    return nullptr;
}

// Like sound in the open, but reaching zero at the end of the range.
float falloff(float distance, float full, float range) {
    if (distance >= range) return 0.0f;
    const float x = distance / range, window = 1.0f - x * x * x * x;
    return std::min(full / std::max(distance, 1e-3f), 1.0f) * window * window;
}

}  // namespace

GameAudio::GameAudio(AudioOutput* output) : output_(output) {
    if (output_) output_->attach(mixer_);
}

GameAudio::~GameAudio() {
    if (output_) output_->detach(mixer_);
}

void GameAudio::setSimulated(bool simulated) {
    if (simulated == simulated_) return;
    simulated_ = simulated;
    if (simulated) mixer_.startMeasuring();
    else if (output_) mixer_.cut();
    if (!output_) return;
    if (simulated) output_->detach(mixer_);
    else output_->attach(mixer_);
}

SceneJson::json GameAudio::save(const Scene& scene, const std::filesystem::path& folder) const {
    using SceneJson::json;
    json sounds = json::array(), started = json::array(), fades = json::object();
    for (const Sound& s : sounds_) {
        if (s.stopping) continue;
        EntityData d;
        d.get<AudioSource>() = s.settings;
        json j = {{"id", s.id}, {"entity", s.entity}, {"sound", SceneJson::toJson(d, folder).at("sound")}, {"time", s.time}, {"scale", s.scale}};
        if (s.position) j["position"] = SceneJson::toJson(*s.position);
        sounds.push_back(std::move(j));
    }
    std::vector<EntityId> ids;
    for (const EntityId id : started_) if (scene.findById(id) != entt::null) ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    for (const EntityId id : ids) started.push_back(id);
    for (const auto& [group, f] : fades_) fades[group] = {f.target, f.speed};
    return {{"sounds", std::move(sounds)}, {"started", std::move(started)}, {"fades", std::move(fades)}, {"next", nextId_}};
}

void GameAudio::restore(const SceneJson::json& saved, const std::filesystem::path& folder) {
    for (const auto& id : saved.at("started")) started_.insert(id.get<EntityId>());
    for (const auto& [group, f] : saved.at("fades").items()) fades_[group] = {f.at(0).get<float>(), f.at(1).get<float>()};
    for (const auto& j : saved.at("sounds")) {
        EntityData  d;
        std::string missing;
        SceneJson::read({{"sound", j.at("sound")}}, d, folder, missing);
        Sound s;
        s.entity   = j.at("entity").get<EntityId>();
        s.settings = *d.get<AudioSource>();
        s.scale    = j.at("scale").get<float>();
        s.time     = j.at("time").get<float>();
        s.reported = true;  // it started long ago
        if (j.contains("position")) SceneJson::read(j, "position", s.position.emplace());
        if (begin(std::move(s))) sounds_.back().id = j.at("id").get<uint32_t>();
    }
    nextId_ = saved.at("next").get<uint32_t>();
}

uint32_t GameAudio::begin(Sound sound) {
    const int id = sound.settings.soundId;
    if (id < 0) return 0;
    std::string error;
    if (!SoundLibrary::get(id).data && SoundLibrary::load(sound.settings.path, error) < 0) return 0;
    sound.id     = nextId_++;
    sound.file   = files::fileName(SoundLibrary::get(id).path);
    sound.length = SoundLibrary::get(id).data->seconds();
    sounds_.push_back(std::move(sound));
    return sounds_.back().id;  // the mixer gets it in update(), when it is known how loud it is
}

bool GameAudio::play(const Scene& scene, entt::entity e, float volume, bool restart) {
    const AudioSource* source = scene.find<AudioSource>(e);
    if (!source) return false;
    const EntityId entity = scene.id(e);
    if (restart || source->loop) stop(entity, kCut);
    else {
        size_t count = 0;
        for (auto s = sounds_.rbegin(); s != sounds_.rend(); ++s) if (s->entity == entity && !s->stopping && ++count >= kMaxPerEntity) stop(*s, kCut);
    }
    Sound sound;
    sound.entity   = entity;
    sound.settings = *source;
    sound.scale    = volume;
    return begin(std::move(sound)) != 0;
}

uint32_t GameAudio::play(const AudioSource& settings, const std::optional<glm::vec3>& position) {
    Sound       sound;
    std::string error;
    sound.settings         = settings;
    sound.settings.spatial = position.has_value();
    sound.settings.soundId = SoundLibrary::load(settings.path, error);
    sound.position         = position;
    return begin(std::move(sound));
}

void GameAudio::stop(Sound& sound, float fadeSeconds) {
    sound.stopping = true;
    if (sound.voice) mixer_.stop(sound.voice, fadeSeconds);
}

void GameAudio::stop(EntityId entity, float fadeSeconds) {
    for (Sound& s : sounds_) if (s.entity == entity) stop(s, fadeSeconds);
}

void GameAudio::stopSound(uint32_t id, float fadeSeconds) {
    for (Sound& s : sounds_) if (s.id == id) stop(s, fadeSeconds);
}

bool GameAudio::playing(EntityId entity) const {
    return std::any_of(sounds_.begin(), sounds_.end(), [&](const Sound& s) { return s.entity == entity && !s.stopping; });
}

bool GameAudio::setVolume(Scene& scene, const std::string& group, float volume, float fadeSeconds) {
    float* now = volumeOf(scene.environment.audio, group);
    if (!now) return false;
    volume = std::clamp(volume, 0.0f, 10.0f);
    fades_.erase(group);
    if (fadeSeconds <= 0.0f) *now = volume;
    else fades_[group] = {volume, std::abs(volume - *now) / fadeSeconds};
    return true;
}

void GameAudio::happened(const Scene& scene, EntityId entity, AudioSource::Start what, const std::string& event, float volume) {
    const entt::entity e = entity ? scene.findById(entity) : entt::entity{entt::null};
    if (e == entt::null || scene.registry().view<const AudioSource>().empty()) return;
    for (const entt::entity x : scene.subtree(e)) {
        if (x != e && scene.parent(x) != e) continue;
        const AudioSource* source = scene.find<AudioSource>(x);
        if (source && source->start == what && (source->event.empty() || source->event == event)) play(scene, x, volume, false);
    }
}

// How the listener hears it.
AudioMixer::Control GameAudio::hear(const Scene& scene, Sound& s) const {
    const AudioSource& a = s.settings;
    float              volume = a.volume * s.scale * scene.environment.audio.volume;
    for (const AudioGroup& g : scene.environment.audio.groups) if (g.name == a.group) volume *= g.volume;
    for (const auto& [group, v] : playerVolumes_) if (group.empty() || group == a.group) volume *= v;
    float left = 1.0f, right = 1.0f;
    s.distance = -1.0f;
    if (a.spatial && s.position) {
        const glm::vec3 to = glm::conjugate(ear_.rotation) * (*s.position - ear_.position);
        s.distance         = glm::length(to);
        volume *= falloff(s.distance, a.fullDistance, a.range);
        // From one ear to the other, but never quite silent on the far side, and in both when very close.
        const float side  = s.distance > 1e-3f ? to.x / s.distance * std::min(s.distance / 0.5f, 1.0f) * 0.85f : 0.0f;
        const float angle = (side + 1.0f) * 0.785398f;
        left              = std::min(1.41421f * std::cos(angle), 1.0f);
        right             = std::min(1.41421f * std::sin(angle), 1.0f);
    }
    s.volume = volume;
    return {volume * left, volume * right, a.pitch, a.loop, volume > kAudible};
}

void GameAudio::update(Scene& scene, const Camera& camera, float deltaSeconds, const Report& report) {
    // Volumes that fade.
    for (auto it = fades_.begin(); it != fades_.end();) {
        float*      now  = volumeOf(scene.environment.audio, it->first);
        const float step = it->second.speed * deltaSeconds;
        if (now) *now += std::clamp(it->second.target - *now, -step, step);
        if (!now || *now == it->second.target) it = fades_.erase(it);
        else ++it;
    }

    entt::registry& registry = scene.registry();
    for (const auto [e, source] : registry.view<const AudioSource>().each()) {
        if (source.start == AudioSource::Start::Game && started_.insert(scene.id(e)).second) play(scene, e);
    }
    if (sounds_.empty()) return;

    entt::entity ear = entt::null;
    for (const entt::entity e : registry.view<const AudioListener>()) if (!scene.foreign(e) && (ear == entt::null || scene.id(e) < scene.id(ear))) ear = e;
    listener_ = ear == entt::null ? 0 : scene.id(ear);
    if (listener_) {
        ear_ = scene.world(ear);
    } else {
        ear_.position = camera.position();
        ear_.rotation = glm::normalize(glm::conjugate(glm::quat_cast(glm::mat3(camera.view()))));
    }

    std::vector<AudioMixer::Control> controls(sounds_.size());
    for (size_t i = 0; i < sounds_.size(); ++i) {
        Sound& s = sounds_[i];
        if (s.entity) {
            const entt::entity e = scene.findById(s.entity);
            const AudioSource* a = e == entt::null ? nullptr : scene.find<AudioSource>(e);
            if (a && a->soundId == s.settings.soundId) {
                s.settings = *a;
                s.position = scene.world(e).position;
            } else if (!s.stopping && (s.settings.loop || e != entt::null)) {
                stop(s, kCut);  // short sounds of an entity that is gone go on, such as that of a coin that was picked up
            }
        }
        controls[i] = hear(scene, s);
    }
    if (sounds_.size() > kMaxMixed) {
        std::vector<size_t> order(sounds_.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::nth_element(order.begin(), order.begin() + kMaxMixed, order.end(), [&](size_t a, size_t b) { return sounds_[a].volume != sounds_[b].volume ? sounds_[a].volume > sounds_[b].volume : a < b; });
        for (size_t i = kMaxMixed; i < order.size(); ++i) controls[order[i]].audible = false;
    }

    std::vector<AudioMixer::Playing> voices(sounds_.size());
    for (size_t i = 0; i < sounds_.size(); ++i) {
        Sound& s = sounds_[i];
        if (!s.voice && !s.stopping) s.voice = mixer_.play(SoundLibrary::get(s.settings.soundId).data, controls[i], s.time);
        if (!s.reported && s.voice) {
            s.reported = true;
            report(true, s.entity, s.file);
        }
        voices[i] = {s.voice, controls[i]};
    }
    const AudioOutput::State state = output_ && !simulated_ ? output_->update() : AudioOutput::State::Failed;
    if (state == AudioOutput::State::Failed) {  // nobody else does it. While the device is starting, the sounds wait
        static thread_local std::vector<float> unheard;
        mixer_.update(voices);
        unheard.assign(static_cast<size_t>(deltaSeconds * kSoundRate + 0.5f) * 2, 0.0f);
        const bool running = mixer_.running();
        mixer_.setRunning(true);
        mixer_.render(unheard.data(), unheard.size() / 2);
        mixer_.setRunning(running);
    }
    mixer_.update(voices);
    for (size_t i = 0; i < sounds_.size(); ++i) {
        sounds_[i].time = voices[i].time;
        if (voices[i].ended && sounds_[i].reported) report(false, sounds_[i].entity, sounds_[i].file);
    }
    size_t i = 0;
    std::erase_if(sounds_, [&](const Sound&) { return voices[i++].ended; });
}

std::vector<GameAudio::Heard> GameAudio::heard() const {
    std::vector<Heard> list;
    for (const Sound& s : sounds_) list.push_back({s.entity, s.id, s.file, s.settings.group, s.volume, s.distance, s.time, s.length, s.settings.loop});
    std::stable_sort(list.begin(), list.end(), [](const Heard& a, const Heard& b) { return a.volume > b.volume; });
    return list;
}
