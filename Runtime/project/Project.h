#pragma once

#include "game/GameSettings.h"
#include "game/Input.h"
#include "game/Texts.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

// A game: the file <name>.oryn, which is what one opens, and beside it assets/ and scenes/. Finished games contain one, too.
// All paths in it are relative to the folder and use forward slashes, so that the folder can be moved.
struct Project {
    static constexpr const char* kExtension = ".oryn";
    static constexpr const char* kFinished  = "game.oryn";  // in finished games, whatever their name is
    static constexpr const char* kServer    = "server.txt"; // beside it, if the finished game is only a server
    static constexpr const char* kScenes    = "scenes";

    std::string folder;  // absolute; "" = no project
    std::string file;    // name of the project file in it
    std::string name;    // of the finished program and its window. The file keeps its name when this changes
    std::string startScene;
    std::string assets = "assets";  // folder that the asset browser shows

    // Shown by Windows about the finished program. The version is only text, and has nothing to do with that of Multiplayer.
    std::string version, author;
    std::string icon;  // a picture, relative; "" = the usual one of Windows

    struct Window {
        int  width = 1280, height = 720;  // at 100 % display scaling
        bool fullscreen = false;

        bool operator==(const Window&) const = default;
    } window;

    std::string loadingScreen;  // between scenes: a prefab with parts of menus, relative; "" = a simple one, "none" = the last picture stays

    std::string texts;  // a table with the texts in several languages, relative; see TextTable. "" = only one language

    bool hdr = false;  // whether the game can use HDR screens. Players without one see the usual picture

    // Players of the same version of the game can play together, if this is on. Games without it open no connection.
    struct Multiplayer {
        // PeerToPeer: the players connect directly, and one of them hosts. Dedicated: to a server on which nobody plays.
        enum class Kind : int { Off, PeerToPeer, Dedicated, Both, Count };
        Kind        kind       = Kind::Off;
        int         maxPlayers = 8;     // 2 to 16
        int         port       = 7777;
        std::string version    = "1";  // of the game; who has another one cannot join

        bool peerToPeer() const { return kind == Kind::PeerToPeer || kind == Kind::Both; }
        bool dedicated() const { return kind == Kind::Dedicated || kind == Kind::Both; }

        bool operator==(const Multiplayer&) const = default;
    } multiplayer;
    static const char* multiplayerName(Multiplayer::Kind kind);  // as in the file: off, peerToPeer, dedicated or both

    std::vector<std::string>                include;   // files and folders for the finished game that nothing refers to
    std::vector<std::string>                leaveOut;  // scenes that are not for the finished game
    std::optional<std::vector<InputAction>> input;     // of all scenes that have none of their own
    // What its players can change, and settings of its own. The others stay at what they are. `window` says how the game starts, so
    // the start of full screen and of the resolution doesn't count.
    std::vector<GameSetting>                settings;

    bool operator==(const Project&) const = default;
    explicit operator bool() const { return !folder.empty(); }

    std::string              path(const std::string& relative) const;  // absolute
    std::string              filePath() const { return folder.empty() ? "" : path(file); }
    std::string              relative(const std::string& path) const;  // "" if it is not inside of the folder
    std::vector<std::string> scenes() const;                           // all .scene files in scenes/, and the start scene

    std::string              loadingDesign() const;                    // for Runtime::keepLoadingScreen()
    std::shared_ptr<const TextTable> textTable(std::string* problem = nullptr) const;  // null without one, or if it cannot be read

    std::vector<GameSetting> allSettings() const;  // those of the engine, too, and as the game starts with them. Without a project, players can change all

    bool letPlayersChooseAll();  // makes everything that the engine knows changeable if nothing is so far; false if something was

    void use() const;  // makes its input mapping the default; Project{}.use() goes back to that of the engine
};

// Both throw std::exception with a readable message. `path` is the .oryn file.
Project loadProject(const std::string& path);
void    saveProject(const Project& project);

// The project file that a scene belongs to: in its folder or one above it. "" if there is none. Among several in the same
// folder, the one with the name of the folder comes first, then by the alphabet.
std::string findProject(const std::string& path);

// Makes the folder `parent`/`name` with `name`.oryn and no scenes. Throws if there is something in it already.
Project createProject(const std::string& parent, const std::string& name);

// Where the games of a project are saved, or those of a scene without one. Finished games have a folder of their own.
std::string savedGamesFolder(const Project& project, const std::string& scene, bool finished);

// The file in which the settings of the player are kept; the same rules.
std::string playerSettingsFile(const Project& project, const std::string& scene, bool finished);

// "" if it can be used as the name of a project, and so of a file; otherwise why not.
std::string projectNameProblem(const std::string& name);
// "" if the settings make sense; otherwise what is wrong.
std::string projectProblem(const Project& project);
