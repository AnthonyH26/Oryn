#include "CommandLine.h"

#include "assets/Files.h"
#include "build/GameBuilder.h"
#include "check/GameTest.h"
#include "measure/TestPictures.h"
#include "editor/ScriptTrust.h"
#include "measure/Measure.h"
#include "project/Project.h"
#include "script/Scripting.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace commandLine {
namespace {

constexpr const char* kUsage = "Usage:\n"
                               "  VulkanEngine [\"My Game.oryn\" or \"My.scene\"] [--mcp [port]] [--hidden]\n"
                               "  VulkanEngine --build \"My Game.oryn\" [--server] [--output folder]\n"
                               "  VulkanEngine --test \"My Game.oryn\" [tests/One.test ...] [--pictures folder] [--only-trusted]\n"
                               "  VulkanEngine --measure \"My Game.oryn\" [scenes/One.scene ...] [--output now.json] [--compare before.json] [--quality High] [--only-trusted]\n";

Project open(const std::string& path) {
    std::error_code   ec;
    const std::string file = files::extension(path) == Project::kExtension ? path : findProject(std::filesystem::is_directory(files::toPath(path), ec) ? path + "/x" : path);
    if (file.empty()) throw std::runtime_error("There is no project in " + path);
    return loadProject(file);
}

int build(const std::string& path, const std::string& output, bool server) {
    GameBuildOptions options;
    options.project       = open(path);
    options.server        = server;
    options.output        = output.empty() ? options.project.path("build/" + options.project.name + (server ? " Server" : "")) : files::normalized(output);
    options.programFolder = playerFolder();
    options.cacheFolder   = files::toUtf8(files::settingsFile("editor_cache") / "game");
    if (options.project.startScene.empty()) throw std::runtime_error("The project has no start scene");
    if (server && !options.project.multiplayer.dedicated()) throw std::runtime_error("The project doesn't use dedicated servers; see Multiplayer in its settings");

    GameBuildProgress progress;
    std::atomic<bool> done{false};
    std::thread       teller([&] {
        std::string last;
        while (!done) {
            if (std::string now = progress.text(); now != last) std::cout << std::to_string(static_cast<int>(progress.fraction * 100.0f)) + " % " + now << std::endl, last = std::move(now);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
    GameBuildResult    r;
    std::exception_ptr error;
    try {
        r = buildGame(options, progress);
    } catch (...) {
        error = std::current_exception();
    }
    done = true;
    teller.join();
    if (error) std::rethrow_exception(error);
    for (const std::string& note : r.notes) std::cout << "Note: " << note << std::endl;
    char numbers[96];
    std::snprintf(numbers, sizeof(numbers), "%.1f MB, %d %s, %d %s, %.1f s", static_cast<double>(r.bytes) / 1048576.0, static_cast<int>(r.scenes.size()), r.scenes.size() == 1 ? "scene" : "scenes", r.assets, r.assets == 1 ? "file" : "files", static_cast<double>(r.seconds));
    std::cout << "Made " << r.program << " (" << numbers << ")" << std::endl;
    return 0;
}

void allowScripts(bool onlyTrusted) {
    if (onlyTrusted) scripting::setTrust([folders = scriptTrust::read()](const std::string& p) { return scriptTrust::allows(folders, p); });
    scripting::install();
}

// Relative to the project; from a terminal, one may also have the whole path.
std::vector<std::string> within(const Project& project, const std::vector<std::string>& wanted) {
    std::vector<std::string> list;
    for (const std::string& w : wanted) {
        const std::string own = project.relative(files::toPath(w).is_absolute() ? files::normalized(w) : project.path(w));
        if (own.empty()) throw std::runtime_error(w + " is not in the folder of the project");
        list.push_back(own);
    }
    return list;
}

int test(const std::string& path, const std::vector<std::string>& wanted, const std::string& reportFile, bool onlyTrusted, const std::string& pictures) {
    const Project project = open(path);
    allowScripts(onlyTrusted);
    project.use();
    std::vector<std::string> list = within(project, wanted);
    if (list.empty()) list = gametest::find(project);
    if (list.empty()) throw std::runtime_error("The project has no tests; they are .test files in the folder tests/");

    std::ofstream report;
    const auto    tell = [&](const gametest::json& j) { if (report.is_open()) report << j.dump(-1, ' ', false, gametest::json::error_handler_t::replace) << std::endl; };
    if (!reportFile.empty()) report.open(files::toPath(reportFile), std::ios::binary | std::ios::trunc);
    tell({{"total", list.size()}});
    int        failed = 0;
    const auto all    = gametest::run(project, list, [&](const gametest::Result& r) {
        failed += !r.problem.empty();
        char time[48];
        std::snprintf(time, sizeof(time), "%.1f s of the game in %.2f s", static_cast<double>(r.gameSeconds), static_cast<double>(r.seconds));
        std::cout << (r.problem.empty() ? "passed  " : "FAILED  ") << r.file << " (" << time << ")" << std::endl;
        for (const std::string& file : r.pictures) std::cout << "        picture " << file << std::endl;
        if (!r.problem.empty()) {
            std::cout << "        " << r.problem << std::endl;
            for (const std::string& line : r.log) std::cout << "        | " << line << std::endl;
        }
        tell(gametest::toJson(r));
    }, {pictures.empty() ? "" : files::normalized(files::toUtf8(std::filesystem::absolute(files::toPath(pictures)))), makeTestPictures});
    tell({{"done", true}});
    std::cout << all.size() << (all.size() == 1 ? " test, " : " tests, ") << (failed ? std::to_string(failed) + " failed" : std::string("all passed")) << std::endl;
    return failed ? 1 : 0;
}

}  // namespace

std::string playerFolder() {
    const std::string own = files::programFolder();
#ifdef _DEBUG
    return files::normalized(own + "/../Release");
#else
    return own;
#endif
}

std::optional<int> run(const std::vector<std::string>& arguments) {
    std::string              path, output, report, compare, quality, pictures;
    std::vector<std::string> rest;
    bool                     builds = false, tests = false, measures = false, server = false, trusted = false, help = false;
    for (const std::string& a : arguments) {
        builds |= a == "--build";
        tests |= a == "--test";
        measures |= a == "--measure";
        help |= a == "--help";
    }
    if (help) {
        std::cout << kUsage;
        return 0;
    }
    if (!builds && !tests && !measures) {  // the editor, which reads the rest itself
        for (const std::string& a : arguments) {
            if (!a.starts_with("--") || a == "--mcp" || a == "--hidden" || a == "--recover") continue;
            std::cerr << "There is no " << a << "\n" << kUsage;
            return 2;
        }
        return std::nullopt;
    }
    try {
        if (builds + tests + measures > 1) throw std::invalid_argument("--build, --test and --measure are separate");
        for (size_t i = 0; i < arguments.size(); ++i) {
            const std::string& a    = arguments[i];
            const auto         next = [&] { return i + 1 < arguments.size() ? arguments[++i] : throw std::invalid_argument(a + " needs something behind it"); };
            if (a == "--build" || a == "--test" || a == "--measure") continue;
            if (builds && a == "--server") server = true;
            else if ((builds || measures) && a == "--output") output = next();
            else if (tests && a == kReport) report = next();
            else if (tests && a == kPictures) pictures = next();
            else if (measures && a == "--compare") compare = next();
            else if (measures && a == "--quality") quality = next();
            else if (!builds && a == kTrusted) trusted = true;
            else if (a.starts_with("--")) throw std::invalid_argument("There is no " + a);
            else if (path.empty()) path = a;
            else if (!builds) rest.push_back(a);
            else throw std::invalid_argument("What is " + a + "?");
        }
        if (path.empty()) throw std::invalid_argument("Which project?");
        if (measures) {
            const Project project = open(path);
            allowScripts(trusted);
            return measure::run({project, within(project, rest), quality, output, compare}) ? 0 : 1;
        }
        return builds ? build(path, output, server) : test(path, rest, report, trusted, pictures);
    } catch (const std::invalid_argument& e) {
        std::cerr << e.what() << "\n" << kUsage;
        return 2;
    } catch (const std::exception& e) {
        std::cerr << e.what() << std::endl;
        return builds ? 1 : 2;
    }
}

}  // namespace commandLine
