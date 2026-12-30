#include "game/GameSettings.h"

#include "assets/Files.h"
#include "render/Quality.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <stdexcept>

namespace {

using json = nlohmann::ordered_json;
using Kind = GameSetting::Kind;

constexpr const char* kGroup = "volume:";

GameSetting toggle(const char* name, const char* label, bool start) { return {name, label, Kind::Toggle, start}; }
GameSetting amount(const std::string& name, const std::string& label, double start, double min, double max) { return {name, label, Kind::Number, start, min, max}; }

std::string bindingOf(const InputAction& a, const InputBinding& b) { return a.name + "/" + inputSourceName(b.source); }
bool        isSecond(const std::string& binding) { return binding.ends_with(GameSettings::kSecond); }
std::string firstOf(const std::string& binding) { return isSecond(binding) ? binding.substr(0, binding.size() - std::string_view(GameSettings::kSecond).size()) : binding; }

}  // namespace

std::vector<GameSetting> GameSettings::builtIn() {
    return {toggle(kFullscreen, "Full screen", false),
            {kResolution, "Resolution", Kind::Choice, std::string(kAutomatic), 0.0, 1.0, {kAutomatic, "1280 x 720", "1600 x 900", "1920 x 1080", "2560 x 1440", "3840 x 2160"}},
            toggle(kVsync, "Vertical sync", true),
            {kFpsLimit, "Frame rate limit", Kind::Choice, std::string("None"), 0.0, 1.0, {"None", "30", "60", "75", "90", "120", "144", "165", "240"}},
            {kQuality, "Picture quality", Kind::Choice, std::string(kAutomatic), 0.0, 1.0, {kAutomatic, "Low", "Medium", "High", "Very high"}},
            amount(kRenderScale, "Resolution scale", 1.0, 0.5, 1.0),
            toggle(kSteady, "Steady picture", true),
            {kUpscaling, "Upscaling", Kind::Choice, std::string("Built in"), 0.0, 1.0, {"Built in", kFsr}},
            toggle(kHdr, "HDR", true),
            amount(kHdrBrightness, "HDR brightness", 1.0, 0.4, 2.0),
            amount(kVolume, "Volume", 1.0, 0.0, 1.0),
            *builtIn("volume:Music"),
            *builtIn("volume:Effects"),
            *builtIn("volume:Speech"),
            amount(kSensitivity, "Camera speed", 1.0, 0.1, 3.0),
            toggle(kInvertX, "Invert left and right", false),
            toggle(kInvertY, "Invert up and down", false),
            toggle(kVibration, "Vibration", true),
            {kLanguage, "Language", Kind::Choice, std::string(kAutomatic), 0.0, 1.0, {kAutomatic}},
            {kKeys, "Keys", Kind::Keys}};
}

std::optional<GameSetting> GameSettings::builtIn(const std::string& name) {
    if (name.starts_with(kGroup)) {
        const std::string group = name.substr(std::string(kGroup).size());
        return group.empty() ? std::nullopt : std::optional(amount(name, group, 1.0, 0.0, 1.0));
    }
    for (GameSetting& s : builtIn()) if (s.name == name) return s;
    return std::nullopt;
}

std::vector<GameSetting> GameSettings::complete(const std::vector<GameSetting>& project) {
    std::vector<GameSetting> all = builtIn();
    for (const GameSetting& s : project) {
        const auto it = std::find_if(all.begin(), all.end(), [&](const GameSetting& a) { return a.name == s.name; });
        if (it != all.end()) *it = s;
        else if (s.name.starts_with(kGroup)) all.insert(std::find_if(all.begin(), all.end(), [](const GameSetting& a) { return a.name == kSensitivity; }), s);  // with the others
        else all.push_back(s);
    }
    return all;
}

std::string GameSettings::problem(const GameSetting& s) {
    const std::string what = "the setting \"" + s.name + "\" ";
    if (s.name.empty()) return "a setting needs a name";
    if (s.name.find('/') != std::string::npos || s.name.starts_with("key:") || s.name == "defaults" || s.name == "close" || s.name == "loading") return what + "needs another name";
    if (const auto known = builtIn(s.name); known ? known->kind != s.kind : s.kind == Kind::Keys) return what + "is of another kind";
    switch (s.kind) {
        case Kind::Toggle: return std::holds_alternative<bool>(s.start) ? "" : what + "starts with true or false";
        case Kind::Number: {
            const double* start = std::get_if<double>(&s.start);
            if (!start || !std::isfinite(*start) || !std::isfinite(s.min) || !std::isfinite(s.max)) return what + "starts with a number";
            if (s.min >= s.max) return what + "needs a minimum that is smaller than its maximum";
            return *start >= s.min && *start <= s.max ? "" : what + "starts outside of its range";
        }
        case Kind::Choice: {
            const std::string* start = std::get_if<std::string>(&s.start);
            int                w, h;
            if (s.options.empty()) return what + "needs options to choose from";
            if (s.name == kQuality) for (const std::string& o : s.options) if (o != kAutomatic && !Quality::find(o)) return what + "can only have Automatic, Low, Medium, High and Very high as options";
            if (!start || (std::find(s.options.begin(), s.options.end(), *start) == s.options.end() && !(s.name == kResolution && readResolution(*start, w, h)))) return what + "starts with one of its options";
            return "";
        }
        default: return "";
    }
}

GameSettings::GameSettings(std::vector<GameSetting> all, std::string file) : all_(std::move(all)), file_(std::move(file)) {
    if (file_.empty()) return;
    std::ifstream in(files::toPath(file_), std::ios::binary);
    if (!in) return;
    // Written by an older version of the game, or by hand: what doesn't fit is left out.
    const json j = json::parse(in, nullptr, false);
    if (!j.is_object()) return;
    std::string ignored;
    if (const auto it = j.find("settings"); it != j.end() && it->is_object()) {
        for (const auto& [name, v] : it->items()) {
            if (v.is_boolean()) set(name, v.get<bool>(), ignored);
            else if (v.is_number()) set(name, v.get<double>(), ignored);
            else if (v.is_string()) set(name, v.get<std::string>(), ignored);
        }
    }
    const GameSetting* keys = find(kKeys);
    if (const auto it = j.find("keys"); it != j.end() && it->is_object() && keys && keys->players) {
        for (const auto& [binding, v] : it->items()) {
            InputSource key{};
            if (v.is_string() && findInputSource(v.get<std::string>(), key)) keys_[binding] = key;
        }
    }
    changes_.clear();
    unsaved_ = false;
}

const GameSetting* GameSettings::find(const std::string& name) const {
    const auto it = std::find_if(all_.begin(), all_.end(), [&](const GameSetting& s) { return s.name == name; });
    return it == all_.end() ? nullptr : &*it;
}

std::optional<ScriptValue> GameSettings::value(const std::string& name) const {
    const GameSetting* s = find(name);
    if (!s || s->kind == Kind::Keys) return std::nullopt;
    const auto it = values_.find(name);
    return it == values_.end() ? s->start : it->second;
}

double GameSettings::number(const std::string& name, double otherwise) const {
    const auto    v = value(name);
    const double* d = v ? std::get_if<double>(&*v) : nullptr;
    return d ? *d : otherwise;
}

bool GameSettings::on(const std::string& name) const {
    const auto  v = value(name);
    const bool* b = v ? std::get_if<bool>(&*v) : nullptr;
    return b && *b;
}

std::string GameSettings::text(const std::string& name) const {
    const auto v = value(name);
    if (!v) return "";
    if (const bool* b = std::get_if<bool>(&*v)) return *b ? "On" : "Off";
    if (const std::string* s = std::get_if<std::string>(&*v)) return *s;
    char text[32];
    if (name == kVolume || name == kRenderScale || name == kHdrBrightness || name.starts_with(kGroup)) std::snprintf(text, sizeof(text), "%.0f %%", std::get<double>(*v) * 100.0);
    else {  // two digits are enough, but no zeros at the end
        std::snprintf(text, sizeof(text), "%.2f", std::get<double>(*v));
        std::string t = text;
        while (t.back() == '0') t.pop_back();
        if (t.back() == '.') t.pop_back();
        return t == "-0" ? "0" : t;
    }
    return text;
}

bool GameSettings::set(const std::string& name, const ScriptValue& wanted, std::string& problem) {
    const GameSetting* s = find(name);
    if (!s || s->kind == Kind::Keys) return problem = "there is no setting \"" + name + "\"", false;
    if (!s->players) return problem = "players cannot change the setting \"" + name + "\" in this project", false;
    ScriptValue   value  = wanted;
    const double* number = std::get_if<double>(&wanted);
    switch (s->kind) {
        case Kind::Toggle:
            if (number) value = *number > 0.5;
            if (!std::holds_alternative<bool>(value)) return problem = "the setting \"" + name + "\" is on or off", false;
            break;
        case Kind::Number:
            if (!number || !std::isfinite(*number)) return problem = "the setting \"" + name + "\" is a number", false;
            value = std::clamp(*number, s->min, s->max);
            break;
        default: {
            if (number && *number == std::floor(*number) && std::abs(*number) < 1e9) value = std::to_string(static_cast<long long>(*number));
            const std::string* text = std::get_if<std::string>(&value);
            int                w, h;
            const bool         fits = text && (std::find(s->options.begin(), s->options.end(), *text) != s->options.end() || (name == kResolution && readResolution(*text, w, h)));
            if (!fits) {
                problem = "the setting \"" + name + "\" is one of ";
                for (size_t i = 0; i < s->options.size(); ++i) problem += (i ? ", " : "") + s->options[i];
                return false;
            }
        }
    }
    if (this->value(name) == value) return true;
    if (value == s->start) values_.erase(name);
    else values_[name] = value;
    changed(name);
    return true;
}

bool GameSettings::next(const std::string& name, std::string& problem) {
    const GameSetting* s = find(name);
    if (!s) return problem = "there is no setting \"" + name + "\"", false;
    if (s->kind == Kind::Toggle) return set(name, !on(name), problem);
    if (s->kind != Kind::Choice) return problem = "the setting \"" + name + "\" has no options", false;
    const auto it = std::find(s->options.begin(), s->options.end(), std::get<std::string>(*value(name)));
    return set(name, it == s->options.end() || it + 1 == s->options.end() ? s->options.front() : *(it + 1), problem);
}

void GameSettings::reset() {
    std::vector<std::string> names;
    for (const auto& [name, v] : values_) names.push_back(name);
    values_.clear();
    if (!keys_.empty()) names.push_back(kKeys);
    keys_.clear();
    for (const std::string& name : names) changed(name);
}

bool GameSettings::sameDevice(InputSource a, InputSource b) {
    const auto kind = [](InputSource s) {
        if (isMotion(s) || (s >= InputSource::PadLeftX && s <= InputSource::PadRightY)) return -1;  // cannot be replaced
        return s >= InputSource::PadA ? 1 : 0;
    };
    return kind(a) >= 0 && kind(a) == kind(b);
}

InputMap GameSettings::applied(const InputMap& map) const {
    InputMap m = map;
    if (keys_.empty()) return m;
    for (InputAction& a : m.actions) {
        std::vector<InputBinding> more;
        for (InputBinding& b : a.bindings) {
            const std::string name = bindingOf(a, b);
            const InputSource was  = b.source;
            if (const auto it = keys_.find(name); it != keys_.end() && sameDevice(was, it->second)) b.source = it->second;
            if (const auto it = keys_.find(name + kSecond); it != keys_.end() && sameDevice(was, it->second)) more.push_back(b), more.back().source = it->second;
        }
        a.bindings.insert(a.bindings.end(), more.begin(), more.end());
    }
    return m;
}

std::optional<InputSource> GameSettings::original(const std::string& binding, const InputMap& map) {
    const std::string first = firstOf(binding);
    for (const InputAction& a : map.actions) for (const InputBinding& b : a.bindings) if (bindingOf(a, b) == first) return b.source;
    return std::nullopt;
}

std::optional<InputSource> GameSettings::key(const std::string& binding, const InputMap& map) const {
    const auto was = original(binding, map);
    if (!was) return std::nullopt;
    const auto it = keys_.find(binding);
    if (it != keys_.end() && sameDevice(*was, it->second)) return it->second;
    return isSecond(binding) ? std::nullopt : was;
}

bool GameSettings::clearKey(const std::string& binding) {
    if (!isSecond(binding) || keys_.erase(binding) == 0) return false;
    changed(kKeys);
    return true;
}

bool GameSettings::setKey(const std::string& binding, InputSource wanted, const InputMap& map, std::string& problem) {
    const GameSetting* keys = find(kKeys);
    if (!keys || !keys->players) return problem = "players cannot change the keys in this project", false;
    const auto was = original(binding, map), now = key(binding, map);
    if (!was) return problem = "there is no key \"" + binding + "\" in the input mapping", false;
    if (!sameDevice(*was, wanted)) return problem = std::string(inputSourceName(wanted)) + " cannot take the place of " + inputSourceName(now.value_or(*was)), false;
    if (now == wanted) return true;
    const auto assign = [&](const std::string& name, InputSource first, std::optional<InputSource> key) {
        if (!key || (*key == first && !isSecond(name))) keys_.erase(name);
        else keys_[name] = *key;
    };
    std::vector<std::pair<std::string, InputSource>> others;  // that use it already
    for (const InputAction& a : map.actions) for (const InputBinding& b : a.bindings) for (const char* which : {"", kSecond}) {
        const std::string name = bindingOf(a, b) + which;
        if (name == binding || key(name, map) != wanted) continue;
        // A new second key has nothing to give for it.
        if (!now && !isSecond(name)) return problem = inputSourceLabel(wanted) + " is used for " + a.name + " already", false;
        others.emplace_back(name, b.source);
    }
    for (const auto& [name, first] : others) assign(name, first, now);
    assign(binding, *was, wanted);
    changed(kKeys);
    return true;
}

void GameSettings::changed(const std::string& name) {
    if (std::find(changes_.begin(), changes_.end(), name) == changes_.end()) changes_.push_back(name);
    ++revision_;
    unsaved_ = true;
}

std::vector<std::string> GameSettings::takeChanges() { return std::exchange(changes_, {}); }

bool GameSettings::save(std::string& problem) {
    if (!unsaved_) return true;
    unsaved_ = false;
    if (file_.empty()) return true;
    json j = {{"version", 1}, {"settings", json::object()}, {"keys", json::object()}};
    for (const auto& [name, value] : values_) {
        if (const bool* b = std::get_if<bool>(&value)) j["settings"][name] = *b;
        else if (const double* d = std::get_if<double>(&value)) j["settings"][name] = *d;
        else j["settings"][name] = std::get<std::string>(value);
    }
    for (const auto& [binding, key] : keys_) j["keys"][binding] = inputSourceName(key);
    try {
        std::error_code ec;
        std::filesystem::create_directories(files::toPath(file_).parent_path(), ec);
        files::write(file_, j.dump(2) + "\n");
        return true;
    } catch (const std::exception& e) {
        problem = std::string("The settings could not be saved: ") + e.what();
        return false;
    }
}

std::string inputSourceLabel(InputSource s) {
    switch (s) {
        case InputSource::PadA: case InputSource::PadB: case InputSource::PadX: case InputSource::PadY: return std::string("Gamepad ") + (inputSourceName(s) + 3);
        default: break;
    }
    std::string label;
    for (const char* c = inputSourceName(s); *c; ++c) {
        if (std::isupper(static_cast<unsigned char>(*c)) && !label.empty()) label += ' ';
        label += *c;
    }
    return label.starts_with("Pad ") ? "Gamepad" + label.substr(3) : label;
}

bool readResolution(const std::string& text, int& width, int& height) {
    const char* const end = text.data() + text.size();
    const auto        skip = [&](const char* c) { while (c < end && *c == ' ') ++c; return c; };
    int               w = 0, h = 0;
    const auto [x, wrong] = std::from_chars(text.data(), end, w);
    const char* const times = skip(x);
    if (wrong != std::errc() || times == end || *times != 'x') return false;
    const auto [last, wrongToo] = std::from_chars(skip(times + 1), end, h);
    if (wrongToo != std::errc() || last != end || w < 320 || h < 200 || w > 16384 || h > 16384) return false;
    width = w, height = h;
    return true;
}
