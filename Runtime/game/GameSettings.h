#pragma once

// What the players of a game can set for themselves: volumes, full screen, keys and whatever else the project wants. The project
// decides which ones they can change and what they are at first. What a player has changed is kept in a file of its own, apart from
// scenes and saved games.

#include "game/Input.h"
#include "scene/Components.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct GameSetting {
    enum class Kind : int { Toggle, Number, Choice, Keys, Count };  // Keys: whether players can change the input mapping; no value

    std::string              name;
    std::string              label;  // for people
    Kind                     kind  = Kind::Toggle;
    ScriptValue              start = false;  // a bool, a number, or one of the options
    double                   min = 0.0, max = 1.0;
    std::vector<std::string> options;  // Choice
    bool                     players = false;  // whether they can change it

    bool operator==(const GameSetting&) const = default;
};

class GameSettings {
public:
    // Those that the engine knows and sees to. Volumes multiply those of the scene; "volume:" goes with the name of any AudioGroup.
    static constexpr const char* kFullscreen  = "fullscreen";
    static constexpr const char* kResolution  = "resolution";  // "Automatic", or such as "1920 x 1080"
    static constexpr const char* kVsync       = "vsync";
    static constexpr const char* kFpsLimit    = "fps_limit";  // "None", or a number
    static constexpr const char* kQuality     = "quality";  // "Automatic", or the name of a level; see Quality
    static constexpr const char* kSteady      = "steady_picture";  // mixes several pictures, so that edges are smooth and nothing shimmers
    static constexpr const char* kRenderScale = "render_scale";  // resolution of the scene, compared with that of the screen
    static constexpr const char* kUpscaling   = "upscaling";     // how that becomes as large as the screen, while the picture is steady: "Built in" or kFsr
    static constexpr const char* kFsr         = "AMD FSR 2";
    static constexpr const char* kHdr         = "hdr";             // these two only in projects that support HDR
    static constexpr const char* kHdrBrightness = "hdr_brightness";  // 1 = like everything else on the screen
    static constexpr const char* kVolume      = "volume";
    static constexpr const char* kSensitivity = "sensitivity";  // multiplies that of the camera
    static constexpr const char* kInvertX     = "invert_x";
    static constexpr const char* kInvertY     = "invert_y";
    static constexpr const char* kVibration   = "vibration";  // of gamepads
    static constexpr const char* kKeys        = "keys";
    static constexpr const char* kLanguage    = "language";  // only in projects with a table of texts; "Automatic" = that of Windows
    static constexpr const char* kAutomatic   = "Automatic";
    static constexpr const char* kSecond      = "#2";  // see key()
    static std::vector<GameSetting>   builtIn();                         // which players cannot change
    static std::optional<GameSetting> builtIn(const std::string& name);  // also for other groups of sounds
    // Everything that a game has, if its project says this. Without a project, players can change all that the engine knows.
    static std::vector<GameSetting> complete(const std::vector<GameSetting>& project);
    static bool                     forHdr(const std::string& name) { return name == kHdr || name == kHdrBrightness; }
    static std::string              problem(const GameSetting& s);  // "" if it makes sense

    GameSettings() = default;
    // Reads what the player has changed from the file; "" = nothing is kept.
    GameSettings(std::vector<GameSetting> all, std::string file);

    const std::vector<GameSetting>& all() const { return all_; }
    const GameSetting*              find(const std::string& name) const;
    std::optional<ScriptValue>      value(const std::string& name) const;  // none for Keys, and if there is no such setting
    double                          number(const std::string& name, double otherwise) const;
    bool                            on(const std::string& name) const;
    std::string                     text(const std::string& name) const;  // for people: "On", "80 %"
    // False with the reason if players cannot change it, or not to this. Numbers are brought into their range.
    bool set(const std::string& name, const ScriptValue& value, std::string& problem);
    bool next(const std::string& name, std::string& problem);  // the next one of the options, or the other of on and off
    void reset();                                              // everything, also the keys

    // Keys are named by the action and the key that belongs to it in the input mapping, such as "Jump/Space". "Jump/Space#2" is a second key
    // that does the same. There is none at first.
    std::optional<InputSource> key(const std::string& binding, const InputMap& map) const;
    // The key in the input mapping that this is about, also for a second one that isn't there yet.
    static std::optional<InputSource> original(const std::string& binding, const InputMap& map);
    // If another action uses it already, that one gets the old key instead.
    bool     setKey(const std::string& binding, InputSource key, const InputMap& map, std::string& problem);
    bool     clearKey(const std::string& binding);  // only second keys; false if there is none
    bool     keysChanged() const { return !keys_.empty(); }
    InputMap applied(const InputMap& map) const;
    static bool sameDevice(InputSource a, InputSource b);  // whether one can take the place of the other

    uint64_t                 revision() const { return revision_; }  // goes up with each change
    std::vector<std::string> takeChanges();                          // names of those that have changed since the last call; "keys" for all keys
    bool                     unsaved() const { return unsaved_; }
    bool                     save(std::string& problem);  // if something has changed

private:
    void changed(const std::string& name);

    std::vector<GameSetting>           all_;
    std::map<std::string, ScriptValue> values_;  // that differ from the start
    std::map<std::string, InputSource> keys_;    // by binding
    std::string                        file_;
    std::vector<std::string>           changes_;
    uint64_t                           revision_ = 1;
    bool                               unsaved_  = false;
};

// "Left Shift" for LeftShift.
std::string inputSourceLabel(InputSource s);
// "1920 x 1080", also without spaces. False if it is something else.
bool readResolution(const std::string& text, int& width, int& height);
