#pragma once

#include "project/Project.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Makes a finished game from a project: a folder with the player under the name of the game, and in game/ the scenes with only
// what they use, prepared for loading quickly. It runs without the editor, and without anything having to be installed.
struct GameBuildOptions {
    Project     project;
    std::string output;          // the folder of the game. Has to be new, empty, or that of an earlier build, which is replaced
    std::string programFolder;   // with OrynPlayer.exe, its libraries, python/ and redist/
    std::string cacheFolder;     // keeps prepared files, so that only what has changed is done again
    bool        server = false;  // a dedicated server: "<name> Server.exe", without the textures and skies of scenes
};

struct GameBuildResult {
    std::string              folder, program;
    std::vector<std::string> scenes;          // relative to the project
    int                      assets = 0;      // models, textures, sounds, scripts and included files
    int                      prepared = 0;    // of them, how many were converted now instead of being taken from the cache
    uint64_t                 bytes = 0;       // of the whole folder
    float                    seconds = 0.0f;
    std::vector<std::string> notes;           // what may be a mistake, such as missing files
};

struct GameBuildProgress {
    std::atomic<float> fraction{0.0f};
    std::atomic<bool>  cancel{false};

    void        say(const std::string& text) { const std::lock_guard lock(mutex_); text_ = text; }
    std::string text() const { const std::lock_guard lock(mutex_); return text_; }

private:
    mutable std::mutex mutex_;
    std::string        text_;
};

// Takes seconds to minutes, on any thread. Only reads files, so unsaved changes are not in the game. Throws std::exception if
// there is no result.
GameBuildResult buildGame(const GameBuildOptions& options, GameBuildProgress& progress);
