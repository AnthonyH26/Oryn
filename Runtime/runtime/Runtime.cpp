#include "runtime/Runtime.h"

#include "audio/SoundLibrary.h"
#include "core/Profile.h"
#include "project/Project.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"
#include "scene/Prefabs.h"
#include "render/SkyLibrary.h"
#include "runtime/SavedGames.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"
#include "terrain/TerrainEdit.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <set>
#include <thread>
#include <unordered_set>
#include <utility>

namespace {

std::vector<std::function<void(oryn::Game&)>>& starters() {
    static std::vector<std::function<void(oryn::Game&)>> list;
    return list;
}

std::function<std::unique_ptr<ScriptRunner>(Runtime&)>& scriptMaker() {
    static std::function<std::unique_ptr<ScriptRunner>(Runtime&)> f;
    return f;
}

struct Saves {
    std::string folder, root;
};
Saves& saves() {
    static Saves s;
    return s;
}

struct SettingsPlace {
    std::vector<GameSetting> all = Project{}.allSettings();
    std::string              file;
};
std::string& loadingDesign() {
    static std::string design;
    return design;
}
std::string& textsFile() {
    static std::string file;
    return file;
}
SettingsPlace& settingsPlace() {
    static SettingsPlace s;
    return s;
}

struct Together {
    Project::Multiplayer settings;
    std::string          game;
    std::optional<int>   server;  // the port of the next game, which is a dedicated server
    bool                 local = false;
};
Together& together() {
    static Together t;
    return t;
}

// New entities get selected, which a running game should not do to the user.
struct KeepSelection {
    Scene&   scene;
    EntityId id = scene.selectedId();
    ~KeepSelection() { scene.selected = id ? scene.findById(id) : entt::entity{entt::null}; }
};

}  // namespace

bool oryn::onGameStart(std::function<void(Game&)> f) {
    starters().push_back(std::move(f));
    return true;
}

const char* oryn::eventTypeName(Event::Type type) {
    static const char* const kNames[] = {"collisionBegin", "collisionEnd", "triggerEnter", "triggerExit", "created", "destroyed", "animation", "soundStart", "soundEnd", "jointBreak", "arrive", "click", "change", "setting", "log", "error", "connected", "disconnected", "playerJoin", "playerLeave", "message"};
    return kNames[static_cast<int>(type)];
}

namespace {
struct Used {
    std::set<int>         models, textures;
    std::set<std::string> clips;
};
Used usedAssets(const Scene& scene) {
    Used u;
    auto& [models, textures, clips] = u;
    for (const auto [e, mesh] : scene.registry().view<const MeshRenderer>().each()) models.insert(mesh.modelId);
    for (const auto [e, surface] : scene.registry().view<const Surface>().each()) {
        for (const auto* map : surface.maps()) textures.insert(map->id);
    }
    for (const auto [e, ui] : scene.registry().view<const UiElement>().each()) textures.insert(ui.imageId);
    for (const auto [e, particles] : scene.registry().view<const ParticleEmitter>().each()) textures.insert(particles.textureId);
    for (const auto [e, animator] : scene.registry().view<const Animator>().each()) clips.insert(animator.clipFiles.begin(), animator.clipFiles.end());
    for (const auto [e, land] : scene.registry().view<const Terrain>().each()) {
        for (const TerrainPlant& p : land.plants) if (p.modelId >= 0) models.insert(p.modelId);
        for (const TerrainLayer& l : land.layers) for (const auto* map : {&l.colorMap, &l.normalMap, &l.metallicRoughnessMap}) textures.insert(map->id);
    }
    return u;
}
}  // namespace

void releaseUnusedAssets(const Scene& scene) {
    Used          used = usedAssets(scene);
    std::set<int> sounds;
    MeshLibrary::releaseUnused(used.models, std::move(used.textures), used.clips);
    for (const auto [e, source] : scene.registry().view<const AudioSource>().each()) sounds.insert(source.soundId);
    SoundLibrary::releaseUnused(sounds);
    SkyLibrary::releaseUnused(scene.environment.skyId);
}

void releaseAssets(const Scene& scene, const std::set<std::string>& models, const std::set<std::pair<std::string, bool>>& textures) {
    if (models.empty() && textures.empty()) return;
    const Used    used = usedAssets(scene);
    std::set<int> keep, keepTextures = used.textures;
    std::set<int> free;
    const auto    maps = [](const Material& m) { return std::array{m.baseColorMap, m.metallicRoughnessMap, m.normalMap, m.occlusionMap, m.emissiveMap}; };
    for (int id = 0; id < MeshLibrary::count(); ++id) {
        const MeshLibrary::Asset& a = MeshLibrary::get(id);
        if (used.models.count(id) || !models.count(a.path)) keep.insert(id);
        else for (const Material& m : a.materials) for (const int map : maps(m)) free.insert(map);
    }
    for (int id = 0; id < TextureLibrary::count(); ++id) {
        const TextureLibrary::Texture& t = TextureLibrary::get(id);
        if (!free.count(id) && !textures.count({t.path, t.srgb})) keepTextures.insert(id);
    }
    MeshLibrary::release(keep, std::move(keepTextures));
}

Runtime::Runtime(Scene& scene, Camera& camera, AudioOutput* output, const std::string& sceneFile)
    : scene_(scene), camera_(camera), output_(output), settings_(savedSettings()), game_(*this), sceneFile_(sceneFile.empty() ? "" : files::normalized(sceneFile)) {
    if (together().settings.kind != Project::Multiplayer::Kind::Off) shared_ = std::make_unique<SharedWorld>(*this);
    if (const auto port = std::exchange(together().server, std::nullopt)) {
        std::string problem;
        if (!host("", true, *port, together().local, problem)) throw std::runtime_error(problem);
    }
    begin();
}

void Runtime::begin(const nlohmann::ordered_json* saved) {
    restored_ = saved != nullptr;
    if (shared_) shared_->sceneStarted(!saved);
    {
        std::set<EntityId> there;
        if (saved && saved->contains("areas")) for (const auto& id : saved->at("areas")) there.insert(id.get<EntityId>());
        areas_.start(saved && saved->contains("areas") ? &there : nullptr);
    }
    physics_.emplace(scene_, saved ? &saved->at("physics") : nullptr);
    navigators_.emplace();
    if (!scene_.registry().view<Navigator>().empty()) navigators_->ground(scene_);  // while nobody waits for it
    if (saved) navigators_->restore(scene_, *physics_, saved->at("navigators"));
    audio_.emplace(output_);
    audio_->setSimulated(simulated_);
    settingsUsed_ = 0;
    useSettings();
    showSettings();
    if (saved) audio_->restore(saved->at("audio"), root());
    particles_.clear();
    if (saved && saved->contains("particles")) particles_.restore(saved->at("particles"));
    animation::start(scene_);
    if (saved) animation::restore(scene_, saved->at("animations"));
    animate(0.0f);
    if (saved) director_.restore(saved->at("cameras"), camera_);
    else director_.start(scene_, camera_);
    for (const auto& f : starters()) f(game_);
    if (scriptMaker()) {
        scripts_ = scriptMaker()(*this);
        scripts_->start(std::exchange(scriptData_, nullptr), saved ? &saved->at("scripts") : nullptr);
    }
    deliver();
}

void Runtime::endScene() {
    scripts_.reset();  // before what its functions are registered with
    timers_.clear();
    updates_.clear();
    steps_.clear();
    drawings_ = {};
    vibrations_.clear();
    listeners_.clear();
    pending_.clear();
    listening_ = 0;
    ui_ = {};
}

void Runtime::tell(const std::vector<std::string>& problems) {
    for (const std::string& p : problems) game_.log(p);
}

void Runtime::finishLoading() {
    if (std::exchange(loading_, nullptr)) changeScene();
}

const std::vector<UiQuad>& Runtime::drawUi(const glm::vec2& origin) {
    if (loading_ && loading_->shown()) return loading_->draw(screen_, origin, language_);
    return layoutUi().draw(scene_, origin);
}

// Between two frames, as game code asked for it. If the file cannot be read, the game goes on as it is.
void Runtime::changeScene() {
    const std::string path = std::exchange(nextScene_, "");
    SceneState        state;
    Camera            camera = camera_;
    std::string       message;
    if (!loadScene(path, state, camera, message, freeUnused)) {
        oryn::Event e;
        e.type = oryn::Event::Type::Error;
        e.text = "The scene " + files::fileName(path) + " could not be loaded: " + message;
        emit(std::move(e));
        if (shared_) shared_->sceneMissing();
        return deliver();
    }
    std::vector<std::string> problems;
    if (scripts_) scriptData_ = scripts_->data(problems);
    endScene();
    scene_.load(std::move(state));
    camera_.target   = camera.target;
    camera_.yaw      = camera.yaw;
    camera_.pitch    = camera.pitch;
    camera_.distance = camera.distance;
    camera_.arm      = Camera{}.arm;
    director_        = {};
    timeScale_       = 1.0f;
    sceneFile_       = path;
    ++sceneChanges_;
    if (freeUnused) releaseUnusedAssets(scene_);
    begin();
    if (!message.empty()) game_.log(message);
    tell(problems);
    updateView();
}

void Runtime::keepSaves(const std::string& folder, const std::string& root) { saves() = {folder, root}; }

void Runtime::keepSettings(std::vector<GameSetting> settings, const std::string& file) { settingsPlace() = {std::move(settings), file}; }
void         Runtime::keepLoadingScreen(const std::string& design) { loadingDesign() = design; }
void         Runtime::keepTexts(const std::string& file) { textsFile() = file; }
GameSettings Runtime::savedSettings() { return GameSettings(settingsPlace().all, settingsPlace().file); }

void Runtime::keepMultiplayer(const Project::Multiplayer& multiplayer, const std::string& game) { together().settings = multiplayer, together().game = game; }
const Project::Multiplayer& Runtime::multiplayer() { return together().settings; }
std::string Runtime::savesFolder() const { return keepsNothing ? "" : saves().folder; }
void Runtime::startServer(int port, bool local) {
    together().server = port;
    together().local  = local;
}

namespace {
network::Rules rules() { return {together().game, together().settings.version, together().settings.maxPlayers}; }
const char* const kNoMultiplayer = "Multiplayer is off in this project. It can be turned on in View > Project";
}  // namespace

bool Runtime::host(const std::string& player, bool dedicated, int port, bool local, std::string& problem) {
    const Project::Multiplayer& m = together().settings;
    if (m.kind == Project::Multiplayer::Kind::Off) return problem = kNoMultiplayer, false;
    if (dedicated ? !m.dedicated() : !m.peerToPeer()) {
        problem = dedicated ? "This project has no dedicated servers: one of the players hosts" : "Players of this project cannot host, only join dedicated servers";
        return false;
    }
    if (!shared_) shared_ = std::make_unique<SharedWorld>(*this);  // it was turned on just now
    return session_.host(rules(), player, dedicated, port ? port : m.port, local, problem);
}
bool Runtime::join(const std::string& address, const std::string& player, std::string& problem) {
    const Project::Multiplayer& m = together().settings;
    if (m.kind == Project::Multiplayer::Kind::Off) return problem = kNoMultiplayer, false;
    if (!shared_) shared_ = std::make_unique<SharedWorld>(*this);
    return session_.join(rules(), player, address, m.port, problem);
}
void Runtime::leave() { session_.leave(); }

void Runtime::serversTurn(const std::string& what) {
    oryn::Event e;
    e.type = oryn::Event::Type::Error;
    e.text = "Only the server can " + what;
    emit(std::move(e));
}

void Runtime::updateNetwork() {
    PROFILE("Network");
    for (network::Session::Happened& h : session_.update()) {
        using K = network::Session::Happened::Kind;
        using T = oryn::Event::Type;
        oryn::Event e;
        if (h.kind == K::State) {
            if (shared_) shared_->received(h.player, std::move(h.text));
            continue;
        }
        if (h.kind == K::Message) {
            if (!SceneJson::harmless(h.text)) continue;  // from a program that isn't this one
            e.type   = T::Message;
            e.player = h.player;
            e.name   = std::move(h.name);
            e.text   = std::move(h.text);
            emit(std::move(e));
            continue;
        }
        e.type   = h.kind == K::Connected ? T::Connected : h.kind == K::Disconnected ? T::Disconnected : h.kind == K::PlayerJoined ? T::PlayerJoin : T::PlayerLeave;
        e.player = h.player;
        e.name   = std::move(h.name);
        e.text   = std::move(h.text);
        if (shared_ && h.kind == K::Connected) shared_->connected();
        if (shared_ && h.kind == K::Disconnected) shared_->disconnected();
        if (shared_ && h.kind == K::PlayerJoined) shared_->joined(h.player);
        if (shared_ && h.kind == K::PlayerLeft) shared_->left(h.player);
        emit(std::move(e));
    }
    if (shared_) shared_->welcome();
}

bool Runtime::setSetting(const std::string& name, const ScriptValue& value, std::string& problem) {
    const bool ok = settings_.set(name, value, problem);
    useSettings();
    return ok;
}

bool Runtime::setKey(const std::string& binding, InputSource key, std::string& problem) {
    const bool ok = settings_.setKey(binding, key, scene_.environment.input, problem);
    useSettings();
    return ok;
}

bool Runtime::clearKey(const std::string& binding) {
    const bool ok = settings_.clearKey(binding);
    useSettings();
    return ok;
}

void Runtime::readTexts() {
    const auto        table  = texts::load(textsFile());
    const auto        chosen = settings_.value(GameSettings::kLanguage);
    const std::string name   = chosen && std::holds_alternative<std::string>(*chosen) ? std::get<std::string>(*chosen) : "";
    if (table != texts_ || name != languageName_) language_ = texts::Language(texts_ = table, languageName_ = name);
    ui_.language = &language_;
}

void Runtime::resetSettings() {
    settings_.reset();
    useSettings();
}

void Runtime::useSettings() {
    if (settingsUsed_ == settings_.revision()) return;
    settingsUsed_ = settings_.revision();
    settingsAge_  = 0.0f;
    std::map<std::string, float> volumes;
    for (const GameSetting& s : settings_.all()) {
        if (s.name == GameSettings::kVolume) volumes[""] = static_cast<float>(settings_.number(s.name, 1.0));
        else if (s.name.starts_with("volume:")) volumes[s.name.substr(7)] = static_cast<float>(settings_.number(s.name, 1.0));
    }
    std::erase_if(volumes, [](const auto& v) { return v.second == 1.0f; });
    audio_->setPlayerVolumes(std::move(volumes));
    readTexts();
    for (const std::string& name : settings_.takeChanges()) {
        oryn::Event e;
        e.type = oryn::Event::Type::Setting;
        e.name = name;
        e.text = settings_.text(name);
        emit(std::move(e));
    }
}

void Runtime::showSettings() {
    for (const auto [e, ui] : scene_.registry().view<UiElement>().each()) {
        if (ui.setting.empty() || ui.setting == "defaults" || ui.setting == "close" || ui.setting == LoadingScreen::kLink) continue;
        std::string text;
        bool        usable = false;
        if (ui.setting.starts_with("key:")) {
            const GameSetting* keys = settings_.find(GameSettings::kKeys);
            const auto         key  = settings_.key(ui.setting.substr(4), scene_.environment.input);
            usable                  = keys && keys->players && GameSettings::original(ui.setting.substr(4), scene_.environment.input);
            text                    = listening_ && listening_ == scene_.id(e) ? "Press a key" : key ? inputSourceLabel(*key) : usable ? "-" : "";
        } else if (const GameSetting* s = settings_.find(ui.setting)) {
            usable = s->players;
            text   = settings_.text(s->name);
            if (s->kind == GameSetting::Kind::Number) {
                ui.min = static_cast<float>(s->min), ui.max = static_cast<float>(s->max);
                ui.value = static_cast<float>(settings_.number(s->name, 0.0));
            } else if (s->kind == GameSetting::Kind::Toggle) ui.min = 0.0f, ui.max = 1.0f, ui.value = settings_.on(s->name) ? 1.0f : 0.0f;
        }
        // The text of a toggle says what it is for.
        if ((ui.kind == UiElement::Kind::Text || ui.kind == UiElement::Kind::Button) && ui.text != text) ui.text = text;
        if (!usable && GameUi::reacts(ui)) ui.enabled = false;
    }
}

void Runtime::operate(const GameUi::Action& action) {
    const entt::entity e       = scene_.findById(action.entity);
    const UiElement&   ui      = *scene_.find<UiElement>(e);
    const std::string  setting = ui.setting;
    std::string        problem;
    if (setting.empty()) return;
    if (setting == "defaults") resetSettings();
    else if (setting == "close") {
        entt::entity top = e;
        for (entt::entity x = e; x != entt::null; x = scene_.parent(x)) if (scene_.has<UiElement>(x)) top = x;
        scene_.find<UiElement>(top)->visible = false;
    } else if (setting.starts_with("key:")) {
        listening_ = action.entity;
        held_.fill(1.0f);  // until they are let go
    } else if (action.changed) {
        if (ui.kind == UiElement::Kind::Toggle) setSetting(setting, ui.value > 0.5f, problem);
        else setSetting(setting, static_cast<double>(ui.value), problem);
    } else {
        settings_.next(setting, problem);
        useSettings();
    }
    if (!problem.empty()) game_.log(problem);
    showSettings();
}

bool Runtime::listenForKey(const RawInput& raw) {
    if (!listening_) return false;
    const entt::entity e  = scene_.findById(listening_);
    const UiElement*   ui = e == entt::null ? nullptr : scene_.find<UiElement>(e);
    const GameUi::Item* shown = ui_.find(listening_);
    if (!ui || !shown) {
        listening_ = 0;
        return false;
    }
    const std::string binding = ui->setting.substr(4);
    const auto        now     = GameSettings::original(binding, scene_.environment.input);
    for (size_t i = 0; i < raw.size(); ++i) {
        const auto key  = static_cast<InputSource>(i);
        const bool down = std::abs(raw[i]) > 0.6f, before = held_[i] > 0.6f;
        held_[i]        = down ? 1.0f : 0.0f;
        if (!down || before || !now) continue;
        if (key == InputSource::Escape || GameSettings::sameDevice(*now, key)) {
            std::string problem;
            if (key == InputSource::Backspace && binding.ends_with(GameSettings::kSecond)) clearKey(binding);  // no second one any more
            else if (key != InputSource::Escape && !setKey(binding, key, problem)) game_.log(problem);
            listening_ = 0;
            showSettings();
            break;
        }
    }
    return true;
}

std::filesystem::path Runtime::root() const {
    return saves().root.empty() ? files::toPath(sceneFile_).parent_path() : files::toPath(files::normalized(saves().root));
}

std::optional<Runtime::TimerState> Runtime::timer(oryn::TimerId id) const {
    const auto it = timers_.find(id);
    return it == timers_.end() ? std::nullopt : std::optional(TimerState{it->second.due, it->second.interval});
}

bool Runtime::saveGame(const std::string& name, std::string& problem) {
    using SceneJson::json;
    finishLoading();
    try {
        std::vector<std::string>    problems;
        const std::filesystem::path base = root();
        json                        file = SceneJson::toJson(areas_.whole(), base), values = json::object();
        for (const auto& [key, value] : values_) values[key] = SceneJson::toJson(value);
        // A ground that is like in the file of a scene isn't kept again.
        const SavedGames        saved(savesFolder());
        std::vector<TerrainPtr> grounds;
        for (json& e : file["entities"]) {
            const auto it = e.find("terrain");
            if (it == e.end()) continue;
            const auto       id     = e["id"].get<EntityId>();
            const EntityData* away  = areas_.find(id);
            const TerrainPtr ground = away ? away->get<Terrain>()->ground : scene_.find<Terrain>(scene_.findById(id))->ground;
            const auto       known  = terrain::origin(ground);
            const auto       inside = known ? files::toPath(known->first).lexically_relative(base) : std::filesystem::path();
            if (known && !inside.empty()) {
                (*it)["data"] = files::toUtf8(inside);
                (*it)["part"] = known->second;
            } else {
                (*it)["saved"] = grounds.size();
                grounds.push_back(ground);
            }
        }
        std::string scene;
        if (!sceneFile_.empty()) {
            const std::filesystem::path path = files::toPath(sceneFile_), relative = path.lexically_relative(base);
            scene                            = files::toUtf8(relative.empty() ? path : relative);
            std::replace(scene.begin(), scene.end(), '\\', '/');
        }
        file["game"] = {{"scene", scene}, {"time", time_}, {"timeScale", timeScale_}, {"random", random_}, {"nextTimer", nextTimer_}, {"values", std::move(values)},
                        {"nextEntity", scene_.nextId()}, {"areas", areas_.there()}, {"physics", physics_->save(scene_)}, {"navigators", navigators_->save()}, {"audio", audio_->save(scene_, base)},
                        {"particles", particles_.save()}, {"animations", animation::save(scene_)}, {"cameras", director_.save(camera_)}, {"scripts", scripts_ ? scripts_->save(problems) : json()}};
        const double now = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()) / 1000.0;
        saved.write({name, game_.scene(), now, static_cast<float>(time_)}, file);
        saved.keepGrounds(name, grounds);
        problem.clear();
        for (const std::string& p : problems) problem += (problem.empty() ? "" : "\n") + p;
        return true;
    } catch (const std::exception& e) {
        problem = e.what();
        return false;
    }
}

bool Runtime::loadGame(const std::string& name, std::string& problem) {
    using SceneJson::json;
    json       file;
    SceneState state;
    problem.clear();
    std::string sceneFile;
    try {
        oryn::SavedGame about;
        file             = SavedGames(savesFolder()).read(name, about);
        const json& game = file.at("game");
        const std::filesystem::path base = root();
        if (const std::string scene = game.at("scene"); !scene.empty()) sceneFile = files::normalized(files::toUtf8(base / files::toPath(scene)));
        // Saved games get passed around, but only the scripts of the game itself may run.
        if (!saves().root.empty()) {
            SceneJson::forEachFile(file, [&](SceneJson::FileUse use, json& value, json&) {
                if (use != SceneJson::FileUse::Script) return;
                const auto inside = files::toPath(files::normalized(files::toUtf8(base / files::toPath(value.get<std::string>())))).lexically_relative(base);
                if (inside.empty() || *inside.begin() == "..") throw std::runtime_error("it wants to run a script that does not belong to the game: " + value.get<std::string>());
            });
        }
        for (json& e : file.at("entities")) {
            const auto it = e.find("terrain");
            if (it == e.end() || !it->is_object() || !it->contains("saved")) continue;
            (*it)["data"] = SavedGames(savesFolder()).groundFile(name);
            (*it)["part"] = (*it)["saved"];
        }
        SceneJson::read(file, state, base, problem, freeUnused);
        std::set<EntityId> ids;
        for (const EntityData& e : state.entities) if (e.id == 0 || !ids.insert(e.id).second) throw std::runtime_error("the file is damaged");
    } catch (const std::exception& e) {
        problem = "The game \"" + name + "\" could not be loaded: " + e.what();
        return false;
    }
    const json game = std::move(file["game"]);
    file            = nullptr;
    // If something in the rest of the file is wrong, the scene starts from there without it, rather than not at all.
    const auto apply = [&](const json* saved) {
        endScene();
        scene_.setState(state, 0);
        sceneFile_ = sceneFile;
        begin(saved);
    };
    try {
        time_      = game.at("time").get<double>();
        random_    = game.at("random").get<uint32_t>();
        nextTimer_ = game.at("nextTimer").get<oryn::TimerId>();
        timeScale_ = std::clamp(game.at("timeScale").get<float>(), 0.0f, 100.0f);
        scene_.reserveIds(game.at("nextEntity").get<EntityId>());
        values_.clear();
        for (const auto& [key, value] : game.at("values").items()) SceneJson::read(value, values_[key]);
        apply(&game);
    } catch (const std::exception& e) {
        problem    = std::string("The saved game is damaged: ") + e.what();
        timeScale_ = 1.0f;
        director_  = {};
        apply(nullptr);
    }
    ++sceneChanges_;
    if (freeUnused) releaseUnusedAssets(scene_);
    updateView();
    return true;
}

void Runtime::changeGame() {
    std::string problem;
    if (!nextSave_.empty()) {
        const std::string name = std::exchange(nextSave_, "");
        if (!saveGame(name, problem)) {
            oryn::Event e;
            e.type = oryn::Event::Type::Error;
            e.text = "The game could not be saved: " + problem;
            emit(std::move(e));
        } else if (!problem.empty()) game_.log(problem);
    }
    if (!nextGame_.empty()) {
        nextScene_.clear();
        if (!loadGame(std::exchange(nextGame_, ""), problem)) {
            oryn::Event e;
            e.type = oryn::Event::Type::Error;
            e.text = problem;
            emit(std::move(e));
        } else if (!problem.empty()) game_.log(problem);
    }
    deliver();
}

void Runtime::useScripts(std::function<std::unique_ptr<ScriptRunner>(Runtime&)> make) { scriptMaker() = std::move(make); }

Runtime::~Runtime() {
    camera_.arm = Camera{}.arm;
    std::string problem;
    if (!keepsNothing) settings_.save(problem);
}

void Runtime::updateView(float deltaSeconds) {
    CameraSurroundings around;
    around.clearance = [this](const glm::vec3& from, const glm::vec3& to, float radius) { return physics_->clearance(from, to, radius); };
    around.lowered   = [this](entt::entity e) { return physics_->lowered(scene_, e); };
    around.grounded  = [this](entt::entity e) { return physics_->grounded(scene_, e); };
    director_.update(scene_, deltaSeconds, camera_, around);
}

void Runtime::update(float deltaSeconds, const RawInput& input, const std::optional<glm::vec2>& pointer) {
    PROFILE("Game");
    if (loading_) {
        if (loading_->update(deltaSeconds)) finishLoading();
        return;
    }
    RawInput                    raw = input;
    std::vector<GameUi::Action> actions;
    if (!textsFile().empty() && (textsAge_ += deltaSeconds) > 1.0f) textsAge_ = 0.0f, readTexts();
    if (session_.dedicated()) raw.fill(0.0f);  // nobody sees or presses anything here
    else if (layoutUi(); listenForKey(raw)) {
        ui_.ignoreInput();
        raw.fill(0.0f);
    } else ui_.input(scene_, raw, pointer, deltaSeconds, actions);
    report(actions);
    if (settings_.keysChanged()) input_.update(settings_.applied(scene_.environment.input), raw);
    else input_.update(scene_.environment.input, raw);
    updating_ = true;
    advance(deltaSeconds, {});
    updating_ = false;
    if (!nextScene_.empty()) loading_ = std::make_unique<LoadingScreen>(nextScene_, loadingDesign(), freeUnused);
    // Not while a slider is being moved.
    if (!keepsNothing && settings_.unsaved() && (settingsAge_ += deltaSeconds) > 0.5f) {
        std::string problem;
        if (!settings_.save(problem)) game_.log(problem);
    }
}

GameUi& Runtime::layoutUi() {
    ui_.layout(scene_, screen_);
    return ui_;
}

void Runtime::type(const std::string& text) {
    if (text.empty() || !ui_.typing()) return;
    std::vector<GameUi::Action> actions;
    layoutUi().type(scene_, text, actions);
    report(actions);
}

bool Runtime::click(EntityId element, std::string& problem) {
    std::vector<GameUi::Action> actions;
    if (!layoutUi().press(scene_, element, actions, problem)) return false;
    report(actions);
    return true;
}

void Runtime::report(const std::vector<GameUi::Action>& actions) {
    for (const GameUi::Action& a : actions) {
        const entt::entity x = scene_.findById(a.entity);
        oryn::Event        e;
        e.type   = a.changed ? oryn::Event::Type::Change : oryn::Event::Type::Click;
        e.entity = a.entity;
        e.name   = scene_.name(x);
        if (a.changed) {
            const UiElement& el = *scene_.find<UiElement>(x);
            char             number[32];
            std::snprintf(number, sizeof(number), "%g", static_cast<double>(el.value));
            e.text = el.kind == UiElement::Kind::Field ? el.text : number;
        }
        emit(std::move(e));
        operate(a);
    }
}

glm::vec2 Runtime::vibration() const {
    glm::vec2 strongest(0.0f);
    for (const Vibration& v : vibrations_) strongest = glm::max(strongest, v.motors);
    return strongest;
}

void Runtime::play(float deltaSeconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove) {
    finishLoading();
    input_.update(scene_.environment.input, {}, actions);
    advance(deltaSeconds, worldMove);
}

void Runtime::step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove, const std::function<bool()>& done) {
    finishLoading();
    constexpr float kStep = 1.0f / 60.0f;
    const int       steps = std::max(1, static_cast<int>(seconds / kStep + 0.5f));
    audio_->setSimulated(simulated_ = true);
    auto next = std::chrono::steady_clock::now();
    for (int i = 0; i < steps; ++i) {
        play(kStep, actions, worldMove);
        if (done && done()) break;
        if (session_.state() == network::Session::State::Off) continue;
        next = std::max(next + std::chrono::microseconds(16667), std::chrono::steady_clock::now() - std::chrono::milliseconds(50));
        std::this_thread::sleep_until(next);
    }
    audio_->setSimulated(simulated_ = false);
    input_.update(scene_.environment.input, {});  // let go
}

void Runtime::advance(float realSeconds, const std::optional<glm::vec2>& worldMove) {
    const float deltaSeconds = realSeconds * timeScale_;
    delta_ = deltaSeconds;
    time_ += deltaSeconds;
    drawings_.expire(time_);
    std::erase_if(vibrations_, [&](Vibration& v) { return (v.left -= realSeconds) <= 0.0f; });
    if (Environment& env = scene_.environment; env.dayNight && env.dayLength > 0.0f) env.time = std::fmod(env.time + deltaSeconds * 24.0f / (env.dayLength * 60.0f), 24.0f);
    updateNetwork();
    if (shared_) shared_->receive(realSeconds);
    areas_.update();
    input_.lookAlong(camera_.rotation ? *camera_.rotation * glm::vec3(0.0f, 0.0f, -1.0f) : glm::normalize(camera_.target - camera_.position()));

    // Cameras that the user turns, and the view that circles the player without a camera.
    if (mouseLook() || director_.active() == 0) {
        glm::vec2 look = input_.motion("Look") * 0.4f + input_.value("Look") * deltaSeconds * 400.0f;
        if (const entt::entity e = scene_.findById(director_.active()); director_.active() && e != entt::null) {
            const GameCamera& c = *scene_.find<GameCamera>(e);
            look *= c.sensitivity * glm::vec2(c.invertX ? -1.0f : 1.0f, c.invertY ? -1.0f : 1.0f);
        }
        look *= static_cast<float>(settings_.number(GameSettings::kSensitivity, 1.0)) *
                glm::vec2(settings_.on(GameSettings::kInvertX) ? -1.0f : 1.0f, settings_.on(GameSettings::kInvertY) ? -1.0f : 1.0f);
        if (look != glm::vec2(0.0f)) camera_.orbit(look.x, look.y);
    }
    runTimers();
    for (size_t i = 0; i < updates_.size(); ++i) updates_[i]();
    if (scripts_) scripts_->update(deltaSeconds);

    PlayerInput player;
    if (worldMove) player.move = {worldMove->x, 0.0f, worldMove->y};
    else {  // relative to where the camera looks
        const glm::vec2 move    = input_.value("Move");
        const glm::vec3 forward = camera_.flatForward();
        player.move             = forward * move.y + glm::vec3(-forward.z, 0.0f, forward.x) * move.x;
    }
    if (glm::length(player.move) > 1.0f) player.move = glm::normalize(player.move);
    player.jump   = input_.pressed("Jump");
    player.sprint = input_.held("Sprint");
    player.crouch = input_.held("Crouch");
    player.walk   = input_.held("Walk");
    if (deltaSeconds > 0.0f) {
        navigate(deltaSeconds);
        if (shared_) shared_->drive(player, input_);
        std::function<void(float)> step;
        if (!steps_.empty() || (scripts_ && scripts_->steps())) step = [this](float seconds) {
            const float frame = std::exchange(delta_, seconds);
            for (size_t i = 0; i < steps_.size(); ++i) steps_[i]();
            if (scripts_) scripts_->step(seconds);
            delta_ = frame;
        };
        physics_->update(scene_, deltaSeconds, player, moves_, shared_ ? shared_->drivers() : nullptr, step);
        if (shared_) shared_->driven();
        reportPhysics();
    }
    animate(deltaSeconds);
    deliver();
    updateView(deltaSeconds);
    updateAudio(realSeconds);
    if (!session_.dedicated()) particles_.update(scene_, deltaSeconds, true);
    if (shared_) shared_->send(realSeconds);
    if (!nextSave_.empty() || !nextGame_.empty()) changeGame();
    if (!nextScene_.empty() && !(loadsInBackground && updating_)) changeScene();
    if (!session_.dedicated()) showSettings();
}

void Runtime::reportPhysics() {

    auto nameOf = [&](EntityId id) {
        const entt::entity e = id ? scene_.findById(id) : entt::entity{entt::null};
        return e == entt::null ? std::string() : scene_.name(e);
    };
    for (const Contact& c : physics_->contacts()) {
        using T = oryn::Event::Type;
        oryn::Event e;
        e.type      = c.trigger ? (c.begins ? T::TriggerEnter : T::TriggerExit) : c.begins ? T::CollisionBegin : T::CollisionEnd;
        e.entity    = c.a;
        e.other     = c.b;
        e.name      = nameOf(c.a);
        e.otherName = nameOf(c.b);
        e.point     = c.point;
        e.normal    = c.normal;
        e.speed     = c.speed;
        emit(std::move(e));
    }
    for (const EntityId id : physics_->brokenJoints()) {
        const entt::entity e = scene_.findById(id);
        const Joint*       j = e == entt::null ? nullptr : scene_.find<Joint>(e);
        if (!j) continue;
        oryn::Event event;
        event.type      = oryn::Event::Type::JointBreak;
        event.entity    = id;
        event.other     = j->target;
        event.name      = nameOf(id);
        event.otherName = nameOf(j->target);
        event.point     = scene_.world(e).position;
        scene_.registry().remove<Joint>(e);
        emit(std::move(event));
    }
}

void Runtime::navigate(float deltaSeconds) {
    std::vector<Navigators::Arrival> arrived;
    moves_.clear();
    navigators_->update(scene_, *physics_, deltaSeconds, moves_, arrived);
    for (const Navigators::Arrival& a : arrived) {
        oryn::Event e;
        e.type   = oryn::Event::Type::Arrive;
        e.entity = a.entity;
        e.text   = a.reached ? "" : "unreachable";
        if (const entt::entity x = scene_.findById(a.entity); x != entt::null) e.name = scene_.name(x), e.other = scene_.find<Navigator>(x)->target;
        if (const entt::entity x = e.other ? scene_.findById(e.other) : entt::entity{entt::null}; x != entt::null) e.otherName = scene_.name(x);
        emit(std::move(e));
    }
}

void Runtime::updateAudio(float deltaSeconds) {
    PROFILE("Sound");
    audio_->update(scene_, camera_, deltaSeconds, [this](bool started, EntityId entity, const std::string& file) {
        oryn::Event e;
        e.type               = started ? oryn::Event::Type::SoundStart : oryn::Event::Type::SoundEnd;
        e.entity             = entity;
        e.text               = file;
        const entt::entity x = entity ? scene_.findById(entity) : entt::entity{entt::null};
        if (x != entt::null) e.name = scene_.name(x);
        emit(std::move(e));
    });
    deliver();
}

void Runtime::animate(float deltaSeconds) {
    animation::Context context;
    context.velocity = [this](entt::entity e) { return physics_->velocity(scene_, e); };
    context.input    = [this](entt::entity e, const std::string& action) {
        const Input* other = shared_ ? shared_->input(e) : nullptr;
        return (other ? *other : input_).value(action);
    };
    context.ground   = [this](const glm::vec3& from, float distance, entt::entity ignored) -> std::optional<float> {
        const auto hit = physics_->raycast(scene_, from, {0.0f, -1.0f, 0.0f}, distance, ignored);
        return hit ? std::optional<float>(hit->point.y) : std::nullopt;
    };
    context.grounded = [this](entt::entity e) { return physics_->grounded(scene_, e); };
    context.crouching = [this](entt::entity e) { return physics_->crouching(scene_, e); };
    context.carried  = [this](entt::entity e) { return physics_->carried(e); };
    context.push     = [this](entt::entity e, const glm::vec3& by, float turn) { physics_->push(e, by, turn); };
    std::vector<animation::Fired> fired;
    std::vector<entt::entity>     moved;
    animation::update(scene_, deltaSeconds, context, fired, &moved);
    // Root motion without a moving body takes along what only stands there: static bodies and triggers.
    if (!moved.empty()) {
        const std::unordered_set<entt::entity> movers(moved.begin(), moved.end());
        std::vector<entt::entity>              dragging;
        for (const entt::entity body : scene_.registry().view<RigidBody>()) {
            for (entt::entity e = body; e != entt::null; e = scene_.parent(e)) if (movers.count(e)) dragging.push_back(e);
        }
        std::sort(dragging.begin(), dragging.end());
        dragging.erase(std::unique(dragging.begin(), dragging.end()), dragging.end());
        for (const entt::entity e : dragging) physics_->moved(scene_, e);
    }
    for (animation::Fired& f : fired) {
        oryn::Event e;
        e.type   = oryn::Event::Type::Animation;
        e.entity = scene_.id(f.entity);
        e.name   = scene_.name(f.entity);
        e.text   = std::move(f.event);
        emit(std::move(e));
    }
}

void Runtime::runTimers() {
    const double kTolerance = 1e-5;  // time is a sum of many small steps
    // Those that are due now, in order; not those that they start.
    std::vector<std::pair<double, oryn::TimerId>> due;
    for (const auto& [id, t] : timers_) if (t.due <= time_ + kTolerance) due.emplace_back(t.due, id);
    std::sort(due.begin(), due.end());
    for (const auto& [when, id] : due) {
        const auto it = timers_.find(id);
        if (it == timers_.end()) continue;  // cancelled by another one
        Timer&                      t = it->second;
        const std::function<void()> f = t.f;
        if (t.interval > 0.0f) t.due = std::max(t.due + t.interval, time_ - t.interval);  // don't pile up
        else timers_.erase(it);
        f();
    }
}

void Runtime::emit(oryn::Event event) {
    event.time = static_cast<float>(time_);
    pending_.push_back(std::move(event));
}

void Runtime::deliver() {
    // Listeners may cause further events, but not forever.
    for (int round = 0; round < 8 && !pending_.empty(); ++round) {
        std::vector<oryn::Event> now;
        now.swap(pending_);
        for (const oryn::Event& e : now) {
            using T = oryn::Event::Type;
            soundsOf(e);
            if (scripts_) scripts_->event(e);
            for (size_t i = 0; i < listeners_.size(); ++i) {
                const Listener& l = listeners_[i];
                if (!l.ended && l.type == e.type && (l.entity == 0 || l.entity == e.entity || l.entity == e.other)) l.f(e);
            }
        }
        std::erase_if(now, [](const oryn::Event& e) { return e.type == oryn::Event::Type::Message; });  // there are too many to list them
        eventCount_ += now.size();
        const size_t keep = std::min(now.size(), kMaxEvents);
        events_.insert(events_.end(), std::make_move_iterator(now.end() - static_cast<std::ptrdiff_t>(keep)), std::make_move_iterator(now.end()));
        while (events_.size() > kMaxEvents) events_.pop_front();
    }
    removeListeners();
}

void Runtime::soundsOf(const oryn::Event& e) {
    using T = oryn::Event::Type;
    if (e.type == T::Animation) return audio_->happened(scene_, e.entity, AudioSource::Start::Animation, e.text, 1.0f);  // plays everywhere by itself
    const bool hit = e.type == T::CollisionBegin && e.speed > 0.4f;  // not what only trembles; harder hits are louder
    if (!hit && e.type != T::TriggerEnter) return;
    const float volume = hit ? std::clamp(e.speed / 6.0f, 0.1f, 1.0f) : 1.0f;
    const auto  at     = [&](EntityId id) { return id ? scene_.findById(id) : entt::entity{entt::null}; };
    const entt::entity a = at(e.entity), b = at(e.other);
    // Elsewhere, bodies only move as they are told, so they don't notice that they touch each other. Whoever moves by themselves there does.
    uint32_t   except = 0;
    const bool told   = shared_ && session_.server();
    if (told) for (const entt::entity x : {a, b}) if (x != entt::null && scene_.foreign(x) && physics_->character(scene_, x)) except = shared_->owner(x);
    const auto play = [&](entt::entity x) {
        if (x == entt::null || (shared_ && shared_->following() && scene_.remote(x) && (a == entt::null || scene_.remote(a)) && (b == entt::null || scene_.remote(b)))) return;
        const auto start = hit ? AudioSource::Start::Collision : AudioSource::Start::Enter;
        audio_->happened(scene_, scene_.id(x), start, "", volume);
        if (!told) return;
        for (const entt::entity y : scene_.subtree(x)) {
            const AudioSource* s = y == x || scene_.parent(y) == x ? scene_.find<AudioSource>(y) : nullptr;
            if (s && s->start == start) shared_->sounds(scene_.id(y), volume, except);
        }
    };
    play(a);
    if (hit) play(b);
}

void Runtime::removeListeners() {
    if (listenersCheck_ > 0 && --listenersCheck_ == 0) {
        for (Listener& l : listeners_) if (l.entity && scene_.findById(l.entity) == entt::null) l.ended = listenersEnded_ = true;
    }
    if (std::exchange(listenersEnded_, false)) std::erase_if(listeners_, [](const Listener& l) { return l.ended; });
}

void Runtime::added(entt::entity e) {
    physics_->refresh(scene_, e);
    navigators_->sceneChanged();
    for (const entt::entity x : scene_.subtree(e)) {
        oryn::Event event;
        event.type   = oryn::Event::Type::Created;
        event.entity = scene_.id(x);
        event.name   = scene_.name(x);
        emit(std::move(event));
    }
}

void Runtime::changed(entt::entity e) {
    physics_->refresh(scene_, e);
    navigators_->sceneChanged();
    if (scripts_) scripts_->changed(scene_.id(e));
}

void Runtime::destroy(entt::entity e) {
    const entt::entity carrier = physics_->remove(scene_, e);
    for (const entt::entity x : scene_.subtree(e)) {
        oryn::Event event;
        event.type   = oryn::Event::Type::Destroyed;
        event.entity = scene_.id(x);
        event.name   = scene_.name(x);
        emit(std::move(event));
    }
    scene_.remove(e);
    listenersCheck_ = 2;
    navigators_->sceneChanged();
    if (carrier != entt::null) physics_->refresh(scene_, carrier);
}

// ---------------------------------------------------------------------------
// The game API
// ---------------------------------------------------------------------------

namespace oryn {

namespace {
glm::quat unit(const glm::quat& q) {
    const float length = glm::length(q);
    return length > 1e-6f ? q / length : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}
}  // namespace

// Defines `scene` and `e`, or returns the given default if the entity is gone.
#define ORYN_ENTITY(...)                                   \
    if (!runtime_) return __VA_ARGS__;                     \
    [[maybe_unused]] Scene& scene = runtime_->scene_;      \
    const entt::entity      e     = scene.findById(id_);   \
    if (e == entt::null) return __VA_ARGS__

bool Entity::exists() const { return runtime_ && runtime_->scene_.findById(id_) != entt::null; }

std::string Entity::name() const {
    ORYN_ENTITY({});
    return scene.name(e);
}
void Entity::setName(const std::string& name) {
    ORYN_ENTITY();
    scene.name(e) = name;
}
bool Entity::hasTag(const std::string& tag) const {
    const auto tags = get<Tags>();
    return tags && tags->has(tag);
}
void Entity::setTag(const std::string& tag, bool on) {
    Tags tags = get<Tags>().value_or(Tags{});
    if (on) tags.add(tag);
    else std::erase(tags.names, tag);
    if (tags.names.empty()) remove<Tags>();
    else set(tags);
}

glm::vec3 Entity::position() const {
    ORYN_ENTITY(glm::vec3(0.0f));
    return scene.world(e).position;
}
glm::quat Entity::rotation() const {
    ORYN_ENTITY(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    return scene.world(e).rotation;
}
glm::vec3 Entity::scale() const {
    ORYN_ENTITY(glm::vec3(1.0f));
    return scene.world(e).scale;
}
glm::vec3 Entity::forward() const {
    ORYN_ENTITY(glm::vec3(0.0f, 0.0f, -1.0f));
    return scene.world(e).forward();
}
void Entity::setPosition(const glm::vec3& p) {
    ORYN_ENTITY();
    const Transform before = scene.transform(e);
    WorldTransform  w      = scene.world(e);
    w.position             = p;
    scene.setWorld(e, w);
    scene.transform(e).rotation = before.rotation;  // no drift
    scene.transform(e).scale    = before.scale;
    runtime_->physics_->moved(scene, e);
    runtime_->navigators_->sceneChanged();
}
void Entity::setRotation(const glm::quat& r) {
    ORYN_ENTITY();
    const Transform before = scene.transform(e);
    WorldTransform  w      = scene.world(e);
    w.rotation             = unit(r);
    scene.setWorld(e, w);
    scene.transform(e).position = before.position;
    scene.transform(e).scale    = before.scale;
    runtime_->physics_->moved(scene, e);
    runtime_->navigators_->sceneChanged();
}
void Entity::setScale(const glm::vec3& s) {
    ORYN_ENTITY();
    const Transform before = scene.transform(e);
    WorldTransform  w      = scene.world(e);
    w.scale                = glm::max(s, glm::vec3(kMinScale));
    scene.setWorld(e, w);
    scene.transform(e).position = before.position;
    scene.transform(e).rotation = before.rotation;
    runtime_->navigators_->sceneChanged();
    runtime_->physics_->refresh(scene, e);
}
Transform Entity::localTransform() const {
    ORYN_ENTITY({});
    return scene.transform(e);
}
void Entity::setLocalTransform(const Transform& t) {
    ORYN_ENTITY();
    runtime_->navigators_->sceneChanged();
    const bool resized          = scene.transform(e).scale != t.scale;
    scene.transform(e)          = t;
    scene.transform(e).scale    = glm::max(t.scale, glm::vec3(kMinChildScale));
    if (resized) runtime_->physics_->refresh(scene, e);
    else runtime_->physics_->moved(scene, e);
}
Entity Entity::parent() const {
    ORYN_ENTITY({});
    const entt::entity p = scene.parent(e);
    return p == entt::null ? Entity() : Entity(runtime_, scene.id(p));
}
std::vector<Entity> Entity::children() const {
    std::vector<Entity> list;
    ORYN_ENTITY(list);
    for (const entt::entity x : scene.subtree(e)) if (scene.parent(x) == e) list.push_back(Entity(runtime_, scene.id(x)));
    return list;
}
bool Entity::setParent(const Entity& parent) {
    ORYN_ENTITY(false);
    const entt::entity p = parent.exists() ? scene.findById(parent.id_) : entt::entity{entt::null};
    if ((parent.id_ && p == entt::null) || scene.isWithin(p, e)) return false;
    const glm::vec3    v = velocity(), spin = angularVelocity();
    const entt::entity carrier = runtime_->physics_->remove(scene, e);
    scene.setParent(e, p);
    runtime_->navigators_->sceneChanged();
    if (carrier != entt::null) runtime_->physics_->refresh(scene, carrier);
    runtime_->physics_->refresh(scene, e);
    // Goes on as before if it is on its own now.
    if (p == entt::null) {
        setVelocity(v);
        setAngularVelocity(spin);
    }
    return true;
}

template <typename C>
std::optional<C> Entity::get() const {
    ORYN_ENTITY(std::nullopt);
    const C* c = scene.find<C>(e);
    return c ? std::optional<C>(*c) : std::nullopt;
}
// Which components decide about the body.
template <typename C>
constexpr bool kPhysical = std::is_same_v<C, RigidBody> || std::is_same_v<C, MeshRenderer> || std::is_same_v<C, Terrain> || std::is_same_v<C, PlayerController> || std::is_same_v<C, Navigator>;

template <typename C>
void Entity::set(const C& component) {
    ORYN_ENTITY();
    const C* old = scene.find<C>(e);
    if constexpr (std::is_same_v<C, AudioSource>) {
        std::string error;
        AudioSource source = component;
        if (!source.path.empty() && (!old || old->path != source.path)) {
            source.soundId = SoundLibrary::load(source.path, error);
            if (source.soundId < 0) runtime_->game_.log("Sound " + source.path + " cannot be played: " + error);
            else source.path = SoundLibrary::get(source.soundId).path;
        }
        scene.registry().emplace_or_replace<C>(e, source);
    } else {
        if (old && *old == component) return;
        [[maybe_unused]] const bool added = !old;
        scene.registry().emplace_or_replace<C>(e, component);
        if constexpr (kPhysical<C>) runtime_->navigators_->sceneChanged();
        // Speed and jump height are read in each step, so only a new player needs another body.
        if constexpr (std::is_same_v<C, PlayerController> || std::is_same_v<C, Navigator>) {
            if (added) runtime_->physics_->refresh(scene, e);
        } else if constexpr (kPhysical<C>) runtime_->physics_->refresh(scene, e);
        if constexpr (std::is_same_v<C, Joint>) runtime_->physics_->jointChanged(scene, e);
        if constexpr (std::is_same_v<C, Scripts>) if (runtime_->scripts_) runtime_->scripts_->changed(id_);
    }
}
template <typename C>
void Entity::remove() {
    ORYN_ENTITY();
    if (scene.registry().remove<C>(e) == 0) return;
    if constexpr (kPhysical<C>) {
        runtime_->navigators_->sceneChanged();
        runtime_->physics_->refresh(scene, e);
    }
    if constexpr (std::is_same_v<C, Joint>) runtime_->physics_->jointChanged(scene, e);
    if constexpr (std::is_same_v<C, Scripts>) if (runtime_->scripts_) runtime_->scripts_->changed(id_);
}
#define ORYN_COMPONENT(C)                                \
    template std::optional<C> Entity::get<C>() const;    \
    template void             Entity::set<C>(const C&);  \
    template void             Entity::remove<C>()
ORYN_COMPONENT(MeshRenderer);
ORYN_COMPONENT(Surface);
ORYN_COMPONENT(Light);
ORYN_COMPONENT(RigidBody);
ORYN_COMPONENT(Joint);
ORYN_COMPONENT(PlayerController);
ORYN_COMPONENT(Navigator);
ORYN_COMPONENT(GameCamera);
ORYN_COMPONENT(Animator);
ORYN_COMPONENT(BoneAttachment);
ORYN_COMPONENT(AudioSource);
ORYN_COMPONENT(AudioListener);
ORYN_COMPONENT(UiElement);
ORYN_COMPONENT(ParticleEmitter);
ORYN_COMPONENT(Terrain);
ORYN_COMPONENT(Scripts);
ORYN_COMPONENT(NetworkObject);
ORYN_COMPONENT(PrefabPart);
ORYN_COMPONENT(Area);
ORYN_COMPONENT(Decal);
ORYN_COMPONENT(Tags);
ORYN_COMPONENT(Locked);
ORYN_COMPONENT(Hidden);
#undef ORYN_COMPONENT

glm::vec3 Entity::velocity() const {
    ORYN_ENTITY(glm::vec3(0.0f));
    return runtime_->physics_->velocity(scene, e);
}
glm::vec3 Entity::angularVelocity() const {
    ORYN_ENTITY(glm::vec3(0.0f));
    return runtime_->physics_->angularVelocity(scene, e);
}
void Entity::setVelocity(const glm::vec3& v) {
    ORYN_ENTITY();
    runtime_->physics_->setVelocity(scene, e, v);
}
void Entity::setAngularVelocity(const glm::vec3& v) {
    ORYN_ENTITY();
    runtime_->physics_->setAngularVelocity(scene, e, v);
}
void Entity::applyForce(const glm::vec3& newtons) { applyImpulse(newtons * (runtime_ ? runtime_->delta_ : 0.0f)); }
void Entity::applyImpulse(const glm::vec3& newtonSeconds) {
    ORYN_ENTITY();
    runtime_->physics_->applyImpulse(scene, e, newtonSeconds, {});
}
void Entity::applyImpulse(const glm::vec3& newtonSeconds, const glm::vec3& point) {
    ORYN_ENTITY();
    runtime_->physics_->applyImpulse(scene, e, newtonSeconds, point);
}
float Entity::jointPosition() const {
    ORYN_ENTITY(0.0f);
    return runtime_->physics_->jointPosition(scene, e);
}
bool Entity::goTo(const glm::vec3& goal) {
    ORYN_ENTITY(false);
    return scene.has<Navigator>(e) && runtime_->navigators_->goTo(scene, *runtime_->physics_, e, goal);
}
void Entity::stop() {
    ORYN_ENTITY();
    runtime_->navigators_->stop(id_);
    if (Navigator* n = scene.find<Navigator>(e)) n->target = 0;
}
void Entity::burst(int count, bool everybody) {
    ORYN_ENTITY();
    if (!runtime_->session_.dedicated()) runtime_->particles_.burst(scene, e, count);
    if (everybody && runtime_->shared_) runtime_->shared_->burst(id_, count);
}
void Entity::shapeGround(const std::string& change, const std::string& folder, bool everybody) {
    ORYN_ENTITY();
    const Terrain* now = scene.find<Terrain>(e);
    if (!now) throw std::runtime_error("the entity has no terrain");
    Terrain land = *now;
    auto    j    = SceneJson::json::parse(change);
    terrain::edit(land, scene.world(e), j, files::toPath(folder));
    set(land);
    if (everybody && runtime_->shared_) runtime_->shared_->ground(id_, std::move(j), folder);
}
uint32_t Entity::owner() const {
    ORYN_ENTITY(0);
    return runtime_->shared_ ? runtime_->shared_->owner(e) : 0;
}
bool Entity::areaLoaded() const { return !runtime_ || runtime_->areas_.loaded(id_); }
bool Entity::mine() const {
    ORYN_ENTITY(false);
    return !runtime_->shared_ || runtime_->shared_->mine(e);
}
const Input& Entity::input() const {
    static const Input none;
    ORYN_ENTITY(none);
    const Input* other = runtime_->shared_ ? runtime_->shared_->input(e) : nullptr;
    return other ? *other : runtime_->input_;
}

bool Entity::navigating() const { return runtime_ && runtime_->navigators_->goal(id_); }
bool Entity::play(const std::string& state, float fadeSeconds, int layer) {
    ORYN_ENTITY(false);
    return layer >= 0 && ::animation::play(scene, e, state, fadeSeconds, static_cast<size_t>(layer));
}
std::string Entity::animation(int layer) const {
    ORYN_ENTITY({});
    return layer < 0 ? std::string() : ::animation::current(scene, e, static_cast<size_t>(layer));
}
bool Entity::setParameter(const std::string& name, float value) {
    ORYN_ENTITY(false);
    return ::animation::setParameter(scene, e, name, value);
}
float Entity::parameter(const std::string& name) const {
    ORYN_ENTITY(0.0f);
    return ::animation::parameter(scene, e, name);
}
bool Entity::grounded() const {
    ORYN_ENTITY(true);
    return runtime_->physics_->grounded(scene, e);
}
bool Entity::crouching() const {
    ORYN_ENTITY(false);
    return runtime_->physics_->crouching(scene, e);
}
bool Entity::playSound(bool everybody) {
    ORYN_ENTITY(false);
    if (everybody && runtime_->shared_) runtime_->shared_->sounds(id_, 1.0f);
    return runtime_->audio_->play(scene, e);
}
void Entity::stopSound(float fadeSeconds, bool everybody) {
    if (runtime_) runtime_->audio_->stop(id_, fadeSeconds);
    if (everybody && runtime_ && runtime_->shared_) runtime_->shared_->silent(id_, fadeSeconds);
}
bool Entity::soundPlaying() const { return runtime_ && runtime_->audio_->playing(id_); }
glm::vec3 Entity::bonePosition(const std::string& bone) const {
    ORYN_ENTITY(glm::vec3(0.0f));
    const auto at = ::animation::bone(scene, e, bone);
    return at ? at->position : scene.world(e).position;
}
void Entity::destroy() {
    ORYN_ENTITY();
    if (scene.has<RemoteEntity>(e)) return runtime_->serversTurn("remove \"" + scene.name(e) + "\"");
    runtime_->destroy(e);
}
#undef ORYN_ENTITY

Entity Game::find(const std::string& name) const {
    for (const entt::entity e : runtime_.scene_.entities()) if (runtime_.scene_.name(e) == name) return entity(runtime_.scene_.id(e));
    return {};
}
Entity Game::entity(EntityId id) const { return Entity(&runtime_, id); }
std::vector<Entity> Game::entities() const {
    std::vector<Entity> list;
    for (const entt::entity e : runtime_.scene_.entities()) list.push_back(entity(runtime_.scene_.id(e)));
    return list;
}

std::vector<Entity> Game::tagged(const std::string& tag) const {
    std::vector<EntityId> ids;
    for (const auto [e, tags] : runtime_.scene_.registry().view<const Tags>().each()) if (tags.has(tag)) ids.push_back(runtime_.scene_.id(e));
    std::sort(ids.begin(), ids.end());
    std::vector<Entity> list;
    for (const EntityId id : ids) list.push_back(entity(id));
    return list;
}
std::vector<Entity> Game::tagged(const std::string& tag, const glm::vec3& near, float radius) const {
    std::vector<std::pair<float, EntityId>> found;
    for (const auto [e, tags] : runtime_.scene_.registry().view<const Tags>().each()) {
        if (!tags.has(tag)) continue;
        const float distance = glm::distance(runtime_.scene_.world(e).position, near);
        if (distance <= radius) found.emplace_back(distance, runtime_.scene_.id(e));
    }
    std::sort(found.begin(), found.end());
    std::vector<Entity> list;
    for (const auto& [distance, id] : found) list.push_back(entity(id));
    return list;
}

Entity Game::spawn(EntityData data) {
    Scene&              scene = runtime_.scene_;
    const KeepSelection keep{scene};
    const entt::entity  parent = data.parent ? scene.findById(data.parent) : entt::entity{entt::null};
    data.id     = 0;
    data.parent = 0;
    if (data.name.empty()) data.name = "Entity";
    data.transform.scale = glm::max(data.transform.scale, glm::vec3(kMinChildScale));
    const entt::entity e = scene.add(std::move(data));
    if (parent != entt::null) scene.setParent(e, parent, entt::null, false);
    runtime_.added(e);
    return entity(scene.id(e));
}
Entity Game::spawn(PrimitiveType shape, const glm::vec3& position) {
    const KeepSelection keep{runtime_.scene_};
    const entt::entity  e = runtime_.scene_.add(shape, position);
    runtime_.scene_.find<RigidBody>(e)->type = RigidBody::Type::Dynamic;
    runtime_.added(e);
    return entity(runtime_.scene_.id(e));
}
Entity Game::place(const std::string& prefab, const glm::vec3& position) {
    Scene&              scene = runtime_.scene_;
    const KeepSelection keep{scene};
    std::string         problem;
    const entt::entity  e = prefabs::place(scene, prefab, position, problem);
    if (e == entt::null) {
        log(problem);
        return {};
    }
    // Copies made while the game runs don't follow the file.
    prefabs::unlink(scene, e);
    runtime_.added(e);
    return entity(scene.id(e));
}
Entity Game::clone(const Entity& original) {
    if (!original.exists()) return {};
    Scene&              scene = runtime_.scene_;
    const KeepSelection keep{scene};
    const entt::entity  from = scene.findById(original.id_), e = scene.duplicate(from);
    scene.transform(e) = scene.transform(from);  // duplicates are put beside the original
    runtime_.added(e);
    return entity(scene.id(e));
}

float Game::time() const { return static_cast<float>(runtime_.time_); }
float Game::deltaTime() const { return runtime_.delta_; }
void  Game::setTimeScale(float scale) { runtime_.timeScale_ = std::isfinite(scale) ? std::clamp(scale, 0.0f, 100.0f) : 1.0f; }
float Game::timeScale() const { return runtime_.timeScale_; }
bool  Game::click(const Entity& element) {
    std::string problem;
    return element.exists() && runtime_.click(element.id_, problem);
}
TimerId Game::after(float seconds, std::function<void()> f) {
    runtime_.addTimer(runtime_.nextTimer_, {runtime_.time_ + std::max(seconds, 0.0f), 0.0f}, std::move(f));
    return runtime_.nextTimer_++;
}
TimerId Game::every(float seconds, std::function<void()> f) {
    const float interval = std::max(seconds, 0.001f);
    runtime_.addTimer(runtime_.nextTimer_, {runtime_.time_ + interval, interval}, std::move(f));
    return runtime_.nextTimer_++;
}
void Game::cancel(TimerId timer) {
    runtime_.timers_.erase(timer);
}

const Input& Game::input() const { return runtime_.input_; }

std::optional<Hit> Game::raycast(const glm::vec3& origin, const glm::vec3& direction, float distance, const Entity& ignored,
                                  const std::vector<std::string>& layers) const {
    const auto hit = runtime_.physics_->raycast(runtime_.scene_, origin, direction, distance, ignored.exists() ? runtime_.scene_.findById(ignored.id_) : entt::entity{entt::null}, layers);
    if (!hit) return std::nullopt;
    return Hit{hit->entity == entt::null ? Entity() : entity(runtime_.scene_.id(hit->entity)), hit->point, hit->normal, hit->distance};
}

std::optional<Hit> Game::sweep(const Probe& probe, const glm::vec3& origin, const glm::vec3& direction, float distance, const Entity& ignored,
                               const std::vector<std::string>& layers) const {
    const auto hit = runtime_.physics_->sweep(runtime_.scene_, probe, origin, direction, distance, ignored.exists() ? runtime_.scene_.findById(ignored.id_) : entt::entity{entt::null}, layers);
    if (!hit) return std::nullopt;
    return Hit{hit->entity == entt::null ? Entity() : entity(runtime_.scene_.id(hit->entity)), hit->point, hit->normal, hit->distance};
}

std::vector<Entity> Game::overlap(const Probe& probe, const glm::vec3& at, const Entity& ignored, const std::vector<std::string>& layers) const {
    std::vector<Entity> list;
    for (const entt::entity e : runtime_.physics_->overlap(runtime_.scene_, probe, at, ignored.exists() ? runtime_.scene_.findById(ignored.id_) : entt::entity{entt::null}, layers)) list.push_back(entity(runtime_.scene_.id(e)));
    return list;
}

namespace {
uint32_t packed(const glm::vec3& c) {
    const glm::uvec3 v(glm::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
    return v.r | v.g << 8 | v.b << 16 | 0xff000000u;
}
}  // namespace

void Drawings::expire(double time) {
    const auto clear = [&](auto& things, std::vector<double>& until) {
        size_t kept = 0;
        for (size_t i = 0; i < things.size(); ++i) {
            if (until[i] <= time) continue;
            if (kept != i) things[kept] = std::move(things[i]), until[kept] = until[i];
            ++kept;
        }
        things.resize(kept);
        until.resize(kept);
    };
    if (!lines.empty()) clear(lines, linesUntil);
    if (!texts.empty()) clear(texts, textsUntil);
}

void Game::drawLine(const glm::vec3& from, const glm::vec3& to, const glm::vec3& color, float seconds) {
    Drawings& d = runtime_.drawings_;
    if (!runtime_.showsDrawings || d.lines.size() >= Drawings::kMostLines) return;
    d.lines.push_back({from, packed(color), to});
    d.linesUntil.push_back(seconds > 0.0f ? runtime_.time_ + seconds : -1.0);
}
void Game::drawProbe(const Probe& p, const glm::vec3& at, const glm::vec3& color, float seconds) {
    if (!runtime_.showsDrawings) return;
    if (p.isBox()) {
        const auto corner = [&](int i) { return at + p.rotation * (p.box * 0.5f * glm::vec3(i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1)); };
        for (int i = 0; i < 8; ++i) for (const int bit : {1, 2, 4}) if (!(i & bit)) drawLine(corner(i), corner(i | bit), color, seconds);
        return;
    }
    constexpr int kParts = 24;
    for (int axis = 0; axis < 3; ++axis) {
        const auto point = [&](int i) {
            const float a = 6.2831853f * static_cast<float>(i) / kParts;
            glm::vec3   v(0.0f);
            v[(axis + 1) % 3] = std::cos(a) * p.radius;
            v[(axis + 2) % 3] = std::sin(a) * p.radius;
            return at + v;
        };
        for (int i = 0; i < kParts; ++i) drawLine(point(i), point(i + 1), color, seconds);
    }
}
void Game::drawText(const glm::vec3& at, const std::string& text, const glm::vec3& color, float seconds) {
    Drawings& d = runtime_.drawings_;
    if (!runtime_.showsDrawings || text.empty() || d.texts.size() >= Drawings::kMostTexts) return;
    d.texts.push_back({at, text, packed(color)});
    d.textsUntil.push_back(seconds > 0.0f ? runtime_.time_ + seconds : -1.0);
}

void Game::vibrate(float strong, float weak, float seconds) {
    if (!(seconds > 0.0f) || !runtime_.settings_.on(GameSettings::kVibration) || runtime_.vibrations_.size() >= 100) return;
    runtime_.vibrations_.push_back({glm::clamp(glm::vec2(strong, weak), 0.0f, 1.0f), std::min(seconds, 60.0f)});
}

std::vector<glm::vec3> Game::findPath(const glm::vec3& from, const glm::vec3& to) const {
    NavMesh::Path path = runtime_.navigators_->ground(runtime_.scene_).path(from, to);
    return path.complete ? std::move(path.points) : std::vector<glm::vec3>{};
}
std::optional<glm::vec3> Game::nearestWalkable(const glm::vec3& point) const { return runtime_.navigators_->ground(runtime_.scene_).nearest(point); }
std::optional<glm::vec3> Game::randomWalkable(const glm::vec3& around, float radius) {
    return runtime_.navigators_->ground(runtime_.scene_).randomPlace(around, radius, [this] {
        runtime_.random_ = runtime_.random_ * 1664525u + 1013904223u;  // always the same course
        return static_cast<float>(runtime_.random_ >> 8) / 16777216.0f;
    });
}

void Game::viewCamera(const Entity& camera, float blendSeconds) { runtime_.director_.use(camera.id_, blendSeconds); }

void Game::turnView(const glm::vec3& direction) {
    const float flat = std::hypot(direction.x, direction.z);
    if (!(flat + std::abs(direction.y) > 1e-6f)) return;
    if (flat > 1e-6f) runtime_.camera_.yaw = std::atan2(-direction.x, -direction.z);
    runtime_.camera_.pitch = std::atan2(-direction.y, flat);
}

SoundId Game::playSound(const std::string& file, const SoundOptions& options) {
    AudioSource s;
    s.path           = file;
    s.volume         = options.volume;
    s.pitch          = options.pitch;
    s.loop           = options.loop;
    s.group          = options.group;
    s.fullDistance   = options.fullDistance;
    s.range          = options.range;
    const SoundId id = runtime_.audio_->play(s, options.position);
    if (!id) log("Sound " + file + " cannot be played");
    if (options.everybody && runtime_.shared_) runtime_.shared_->sound(id, s, options.position);
    return id;
}
void Game::stopSound(SoundId sound, float fadeSeconds) {
    runtime_.audio_->stopSound(sound, fadeSeconds);
    if (runtime_.shared_) runtime_.shared_->soundStops(sound, fadeSeconds);
}
bool Game::setVolume(const std::string& group, float volume, float fadeSeconds) { return runtime_.audio_->setVolume(runtime_.scene_, group, volume, fadeSeconds); }
float Game::volume(const std::string& group) const {
    const AudioSettings& audio = runtime_.scene_.environment.audio;
    for (const AudioGroup& g : audio.groups) if (g.name == group) return g.volume;
    return group == "Master" ? audio.volume : 0.0f;
}

void Game::onUpdate(std::function<void()> f) { runtime_.updates_.push_back(std::move(f)); }
void Game::onStep(std::function<void()> f) { runtime_.steps_.push_back(std::move(f)); }
ListenerId Game::on(Event::Type type, std::function<void(const Event&)> f) {
    runtime_.addListener(runtime_.nextTimer_, type, 0, std::move(f));
    return runtime_.nextTimer_++;
}
ListenerId Game::on(Event::Type type, const Entity& entity, std::function<void(const Event&)> f) {
    if (!entity.exists()) return 0;
    runtime_.addListener(runtime_.nextTimer_, type, entity.id_, std::move(f));
    return runtime_.nextTimer_++;
}
void Game::off(ListenerId listener) {
    for (Runtime::Listener& l : runtime_.listeners_) if (l.id == listener) l.ended = runtime_.listenersEnded_ = true;
}

bool Game::loadScene(const std::string& file) {
    std::filesystem::path path = files::toPath(file);
    if (path.extension() != ".scene") path += ".scene";
    if (path.is_relative()) {
        if (runtime_.sceneFile_.empty()) return false;
        path = files::toPath(runtime_.sceneFile_).parent_path() / path;
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return false;
    const std::string to = files::normalized(files::toUtf8(path));
    if (runtime_.shared_ && runtime_.shared_->following()) {
        if (to != runtime_.sceneFile_ && to != runtime_.nextScene_) runtime_.serversTurn("change the scene");
        return true;  // everybody is where the server is
    }
    runtime_.nextScene_ = to;
    return true;
}
const Environment& Game::environment() const { return runtime_.scene_.environment; }
void               Game::setEnvironment(const Environment& env) { runtime_.scene_.environment = env; }
std::string Game::scene() const { return files::toUtf8(files::toPath(runtime_.sceneFile_).stem()); }
void        Game::quit() { runtime_.quit_ = true; }

bool Game::saveGame(const std::string& name) {
    if (runtime_.savesFolder().empty() || !SavedGames::nameProblem(name).empty()) return false;
    if (runtime_.shared_ && runtime_.shared_->following()) runtime_.serversTurn("save the game");
    else runtime_.nextSave_ = name;
    return true;
}
bool Game::loadGame(const std::string& name) {
    // One that is saved in this frame exists soon.
    if (!SavedGames(runtime_.savesFolder()).exists(name) && (name.empty() || runtime_.nextSave_ != name)) return false;
    if (runtime_.shared_ && runtime_.shared_->following()) runtime_.serversTurn("load a game");
    else runtime_.nextGame_ = name;
    return true;
}
std::vector<SavedGame> Game::savedGames() const { return SavedGames(runtime_.savesFolder()).list(); }
bool                   Game::deleteSavedGame(const std::string& name) { return SavedGames(runtime_.savesFolder()).remove(name); }
bool                   Game::restored() const { return runtime_.restored_; }
void                   Game::setValue(const std::string& name, const ScriptValue& value) { runtime_.values_[name] = value; }
std::optional<ScriptValue> Game::value(const std::string& name) const {
    const auto it = runtime_.values_.find(name);
    return it == runtime_.values_.end() ? std::nullopt : std::optional(it->second);
}

const GameSettings&        Game::settings() const { return runtime_.settings_; }
const std::string&         Game::translate(const std::string& text) const { return runtime_.language_(text); }
const std::string&         Game::language() const { return runtime_.language_.name(); }
std::optional<ScriptValue> Game::setting(const std::string& name) const { return runtime_.settings_.value(name); }
bool                       Game::setSetting(const std::string& name, const ScriptValue& value) {
    std::string problem;
    return runtime_.setSetting(name, value, problem);
}
void Game::resetSettings() { runtime_.resetSettings(); }
bool Game::setKey(const std::string& binding, InputSource key) {
    std::string problem;
    return runtime_.setKey(binding, key, problem);
}

bool Game::host(const std::string& playerName, std::string& problem) { return runtime_.host(playerName, false, 0, false, problem); }
bool Game::join(const std::string& address, const std::string& playerName, std::string& problem) { return runtime_.join(address, playerName, problem); }
void Game::leave() { runtime_.leave(); }
void Game::setOpen(bool open) { runtime_.session_.setOpen(open); }
bool Game::send(const std::string& name, const std::string& json, uint32_t to, bool fast, std::string& problem) { return runtime_.session_.send(to, fast, name, json, problem); }
const network::Session& Game::session() const { return runtime_.session(); }
bool Game::server() const { return session().state() == network::Session::State::Off || session().server(); }

void Game::log(const std::string& text) {
    Event e;
    e.type = Event::Type::Log;
    e.text = text;
    runtime_.emit(std::move(e));
}

}  // namespace oryn
