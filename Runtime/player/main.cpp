// Plays games without the editor. A finished game is a copy of this program with the folder game/ beside it. Otherwise:
//     OrynPlayer.exe my.scene
//     OrynPlayer.exe MyGame.oryn
// With --server, also in finished games, it is a dedicated server for a multiplayer game, without a window. --port 7777 is optional.
// With --join 192.168.1.20 --name Ada, it joins such a game at once. --delay 50 and --loss 2 make the connection worse, to try that out.
#include "assets/Files.h"
#include "audio/AudioOutput.h"
#include "core/Display.h"
#include "core/InputDevices.h"
#include "core/Window.h"
#include "project/Project.h"
#include "render/Renderer.h"
#include "render/VkCommon.h"
#include "render/VulkanContext.h"
#include "runtime/Runtime.h"
#include "runtime/SavedGames.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "script/Scripting.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

// The program has no console window of its own, but writes to the one it was started from, if any.
bool useConsole() {
#ifdef _WIN32
    if (const HANDLE out = GetStdHandle(STD_ERROR_HANDLE); out && out != INVALID_HANDLE_VALUE && GetFileType(out) != FILE_TYPE_UNKNOWN) return true;  // redirected
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return false;
    FILE* file = nullptr;
    freopen_s(&file, "CONOUT$", "w", stdout);
    freopen_s(&file, "CONOUT$", "w", stderr);
    std::cout.clear();
    std::cerr.clear();
#endif
    return true;
}

void showError(const std::string& title, const std::string& text) {
#ifdef _WIN32
    MessageBoxW(nullptr, files::toPath(text).c_str(), files::toPath(title).c_str(), MB_OK | MB_ICONERROR);
#else
    (void)title;
    (void)text;
#endif
}

// Problems of a finished game, for whoever made it: in %LOCALAPPDATA%, because the game itself may be where nobody can write.
class ErrorLog {
public:
    explicit ErrorLog(std::string game) : game_(std::move(game)) {}

    void add(const std::string& text) {
        std::cerr << text << std::endl;
        if (game_.empty()) return;
        if (!file_.is_open()) {
#ifdef _WIN32
            file_.open(files::toPath(files::userFolder(game_)) / "errors.txt", std::ios::trunc);
#endif
        }
        if (lines_++ < 1000) file_ << text << std::endl;
    }

private:
    std::string   game_;
    std::ofstream file_;
    int           lines_ = 0;
};

struct Arguments {
    std::string file;
    bool        server = false, local = false, temporary = false, again = false;
    int         port   = 0;
    std::string join, name;  // the address of a game, and that of the player
    int         delay = 0;   // to see how it is with a slow connection: milliseconds for each message
    float       loss  = 0.0f;  // and percent that get lost
};
const char* const kUsage = "Usage: OrynPlayer <file.oryn or file.scene> [--server [--port 7777] [--local]] [--join address [--name player]] [--delay ms] [--loss percent] [--temporary]";
Arguments readArguments(const std::vector<std::string>& given) {
    Arguments  a;
    const auto number = [](const std::string& what, const std::string& text, int most) {
        const int n = text.size() <= 5 && !text.empty() && text.find_first_not_of("0123456789") == std::string::npos ? std::stoi(text) : -1;
        if (n < 0 || n > most) throw std::runtime_error(what + " must be from 0 to " + std::to_string(most) + ", not " + text);
        return n;
    };
    for (size_t i = 0; i < given.size(); ++i) {
        if (given[i] == "--server") a.server = true;
        else if (given[i] == "--join" && i + 1 < given.size()) a.join = given[++i];
        else if (given[i] == "--name" && i + 1 < given.size()) a.name = given[++i];
        else if (given[i] == "--delay" && i + 1 < given.size()) a.delay = number("The delay", given[++i], 2000);
        else if (given[i] == "--loss" && i + 1 < given.size()) a.loss = static_cast<float>(number("The loss", given[++i], 90));
        else if (given[i] == "--temporary") a.temporary = true;  // no saved games, and settings are not written
        else if (given[i] == "--again") a.again = true;  // see startAgain()
        else if (given[i] == "--local") a.local = true;  // nobody else can join, and the firewall has nothing to ask
        else if (given[i] == "--port" && i + 1 < given.size()) {
            const std::string& n = given[++i];
            a.port               = n.size() <= 5 && !n.empty() && n.find_first_not_of("0123456789") == std::string::npos ? std::stoi(n) : 0;
            if (a.port < 1 || a.port > 65535) throw std::runtime_error("The port must be from 1 to 65535, not " + n);
        } else if (a.file.empty() && !given[i].starts_with("--")) a.file = given[i];
        else throw std::runtime_error(kUsage);
    }
    return a;
}

// This program once more, with the same arguments. It goes on where this one has to end.
bool startAgain(std::vector<std::string> arguments) {
#ifdef _WIN32
    if (std::find(arguments.begin(), arguments.end(), "--again") == arguments.end()) arguments.push_back("--again");
    std::wstring program(32768, L'\0');
    program.resize(GetModuleFileNameW(nullptr, program.data(), static_cast<DWORD>(program.size())));
    std::wstring line = L"\"" + program + L"\"";
    for (const std::string& a : arguments) line += L" \"" + files::toPath(a).wstring() + L"\"";
    STARTUPINFOW        start{sizeof(start)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
#else
    (void)arguments;
    return false;
#endif
}

// What scripts print, and what goes wrong. `told`: how many events were reported before.
void tell(const Runtime& runtime, uint64_t& told, ErrorLog& log) {
    const auto&    events = runtime.events();
    const uint64_t first  = runtime.eventCount() - events.size();
    for (size_t i = static_cast<size_t>(std::max(told, first) - first); i < events.size(); ++i) {
        if (events[i].type == oryn::Event::Type::Log) std::cout << events[i].text << std::endl;
        else if (events[i].type == oryn::Event::Type::Error) log.add(events[i].text);
    }
    told = runtime.eventCount();
}

// Without a window, sound or graphics card, until the game or the user ends it.
void serve(const std::string& path, int port, bool local, bool console, ErrorLog& log) {
#ifdef _WIN32
    if (!console && AllocConsole()) {  // after a double-click: so that one can see it, and close it
        FILE* file = nullptr;
        freopen_s(&file, "CONOUT$", "w", stdout);
        freopen_s(&file, "CONOUT$", "w", stderr);
    }
#endif
    SceneState  state;
    Scene       scene;
    Camera      camera;
    std::string message;
    if (!loadScene(path, state, camera, message, true)) throw std::runtime_error("Could not open " + path + ": " + message);
    if (!message.empty()) log.add(message);
    scene.load(std::move(state));
    Runtime::startServer(port, local);
    Runtime runtime(scene, camera, nullptr, path);
    runtime.freeUnused = true;
    runtime.showsDrawings = false;
    std::cout << "The server runs on port " << runtime.session().port() << (local ? ", for this computer only" : "") << ". Ctrl+C ends it." << std::endl;
    using Clock              = std::chrono::steady_clock;
    constexpr auto kStep     = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / 60.0));
    uint64_t       told      = 0;
    auto           last      = Clock::now(), next = last;
    while (!runtime.quitRequested()) {
        const auto now     = Clock::now();
        const int  changes = runtime.sceneChanges();
        runtime.update(std::chrono::duration<float>(now - last).count(), {});
        last = runtime.sceneChanges() != changes ? Clock::now() : now;
        const auto&    events = runtime.events();
        const uint64_t first  = runtime.eventCount() - events.size();
        for (size_t i = static_cast<size_t>(std::max(told, first) - first); i < events.size(); ++i) {
            const oryn::Event& e = events[i];
            if (e.type == oryn::Event::Type::PlayerJoin || e.type == oryn::Event::Type::PlayerLeave) {
                std::cout << e.name << (e.type == oryn::Event::Type::PlayerJoin ? " has joined" : " has left") << ", " << runtime.session().players().size() << " here" << std::endl;
            }
        }
        tell(runtime, told, log);
        next = std::max(next + kStep, Clock::now() - kStep);  // doesn't catch up on what took too long
        std::this_thread::sleep_until(next);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const bool        console = useConsole();
    const std::string own     = files::toUtf8(files::toPath(files::programFolder()) / "game" / Project::kFinished);
    std::error_code   ec;
    const bool        packed   = std::filesystem::exists(files::toPath(own), ec);
    bool              finished = packed, quiet = false;
    std::string       title    = "Oryn Player";
    ErrorLog          log("");
    try {
        Arguments arguments       = readArguments(files::arguments(argc, argv));
        finished                  = packed && arguments.file.empty();
        const bool server         = arguments.server || (finished && std::filesystem::exists(files::toPath(own).parent_path() / Project::kServer, ec));
        quiet                     = server && console;  // nobody may be there to close a dialog
        if ((arguments.port || arguments.local) && !server) throw std::runtime_error("--port and --local are for --server");
        if (server && !arguments.join.empty()) throw std::runtime_error("A server cannot join another one");
        if (arguments.file.empty() && !finished) throw std::runtime_error(kUsage);
        const std::string argument = finished ? own : arguments.file;
        scripting::install();  // whoever starts a game with this wants its scripts to run
        Project     project;
        std::string path = argument;
        if (files::extension(argument) == ".scene") {
            title = files::toUtf8(files::toPath(argument).stem());
            if (const std::string file = findProject(argument); !file.empty()) project = loadProject(file);
        } else {
            project = loadProject(argument);
            title   = project.name;
            if (project.startScene.empty()) throw std::runtime_error("The project has no start scene");
            path = project.path(project.startScene);
        }
        if (finished) log = ErrorLog(server ? project.name + " Server" : project.name);
        project.use();
        Runtime::keepSaves(savedGamesFolder(project, path, finished), project.folder);
        Runtime::keepSettings(project.allSettings(), playerSettingsFile(project, path, finished));
        Runtime::keepLoadingScreen(project.loadingDesign());
        Runtime::keepTexts(project.texts.empty() ? "" : project.path(project.texts));
        Runtime::keepMultiplayer(project.multiplayer, project.name);
        if (arguments.delay || arguments.loss > 0.0f) network::Session::pretend(arguments.delay, arguments.loss);
        if (server) {
            serve(path, arguments.port, arguments.local, console, log);
            return 0;
        }
        const GameSettings wanted = Runtime::savedSettings();

        Window        window(project.window.width, project.window.height, title.c_str(), wanted.on(GameSettings::kFullscreen));
        VulkanContext context(window);
        Renderer      renderer(context, window);
        SceneState    state;
        Scene         scene;
        Camera        camera;
        std::string   message;
        if (!loadScene(path, state, camera, message, true)) throw std::runtime_error("Could not open " + path + ": " + message);
        if (!message.empty()) log.add(message);
        scene.load(std::move(state));

        std::vector<GameSetting> settings = project.allSettings();  // now with what this display can do
        for (GameSetting& s : settings) if (s.name == GameSettings::kResolution) s.options = displayResolutions(window);
        Runtime::keepSettings(std::move(settings), playerSettingsFile(project, path, finished));

        InputDevices devices(window);
        AudioOutput  output;
        Runtime      runtime(scene, camera, &output, path);
        Display      display(window, renderer, project.window.width, project.window.height);
        runtime.showsDrawings      = false;
        runtime.freeUnused         = true;
        runtime.loadsInBackground  = true;
        runtime.keepsNothing       = arguments.temporary;
        if (std::string problem; !arguments.join.empty() && !runtime.join(arguments.join, arguments.name, problem)) throw std::runtime_error(problem);
        renderer.settings.gameView = true;

        // Where a game waits that has to start again because the graphics card was lost.
        const std::string saves = savedGamesFolder(project, path, finished), waiting = files::toUtf8(files::toPath(saves) / "again");
        constexpr const char* kAgain = "again";
        if (arguments.again) {
            Runtime::keepSaves(waiting, project.folder);
            std::string problem;
            if (SavedGames(waiting).exists(kAgain) && !runtime.loadGame(kAgain, problem)) log.add(problem);
            std::filesystem::remove_all(files::toPath(waiting), ec);
            Runtime::keepSaves(saves, project.folder);
        }
        const auto began = std::chrono::steady_clock::now();

        bool     escape = false, clicked = true, free = false;  // free: the user wants the pointer
        uint64_t told   = 0;
        auto last = std::chrono::steady_clock::now();
        try {
        while (!window.shouldClose() && !runtime.quitRequested()) {
            window.pollEvents();
            display.apply(runtime.settings());
            if (window.isMinimized()) {
                devices.captureMouse(false);
                devices.vibrate(glm::vec2(0.0f));
                runtime.audio().setRunning(false);
                if (runtime.session().state() != network::Session::State::Off) {  // the others go on
                    const auto now = std::chrono::steady_clock::now();
                    runtime.update(std::chrono::duration<float>(now - last).count(), {});
                    last = now;
                    tell(runtime, told, log);
                    std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    continue;
                }
                window.waitEvents();
                last = std::chrono::steady_clock::now();  // nothing happens in the meantime
                continue;
            }
            // Esc frees the mouse, unless the game uses it, and a click catches it again. A menu needs the pointer, too.
            const bool escapeNow  = glfwGetKey(window.handle(), GLFW_KEY_ESCAPE) == GLFW_PRESS;
            const bool clickedNow = glfwGetMouseButton(window.handle(), GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
            if ((escapeNow && !escape && !scene.environment.input.uses(InputSource::Escape)) || !devices.focused()) free = true;
            else if (clickedNow && !clicked) free = false;
            devices.captureMouse(!free && !runtime.ui().interactive());
            escape  = escapeNow;
            clicked = clickedNow;

            const auto  now = std::chrono::steady_clock::now();
            const float dt  = std::chrono::duration<float>(now - last).count();
            last            = now;
            runtime.audio().setRunning(true);
            const int changes = runtime.sceneChanges();
            const VkExtent2D size = window.framebufferExtent();
            runtime.setScreen({size.width, size.height});
            runtime.type(window.takeTyped());
            runtime.update(dt, devices.read(), devices.mouseCaptured() ? std::nullopt : std::optional(devices.pointer()));
            devices.vibrate(runtime.vibration());
            if (runtime.sceneChanges() != changes) last = std::chrono::steady_clock::now();  // loading is not a part of the game's time

            tell(runtime, told, log);

            renderer.settings.hidden = runtime.cameras().hiddenNow(scene);
            renderer.drawFrame(scene, camera, runtime.particles(), {runtime.drawUi({0.0f, 0.0f}), {{0, 0}, size}}, nullptr);
            display.wait();
        }
        } catch (const DeviceLost& e) {
            // A new device needs everything on the graphics card anew, which is what a new start does. Not again and again, though.
            if (arguments.again && std::chrono::steady_clock::now() - began < std::chrono::minutes(1)) throw;
            log.add(std::string(e.what()) + "; the game starts again");
            std::string problem;
            if (runtime.session().state() == network::Session::State::Off) {  // others don't wait
                Runtime::keepSaves(waiting, project.folder);
                if (!runtime.saveGame(kAgain, problem)) log.add("It cannot go on where it was: " + problem);
            }
            if (!arguments.temporary) runtime.saveSettings();
            if (!startAgain(files::arguments(argc, argv))) throw;
            std::_Exit(1);  // without the usual clean-up, which could wait for the graphics card forever
        }
        vkDeviceWaitIdle(context.device);
    } catch (const std::exception& e) {
        log.add(std::string("Fatal error: ") + e.what());
        if (!quiet && (!console || finished)) showError(title, e.what());
        return 1;
    }
    return 0;
}
