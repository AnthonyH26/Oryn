#include "editor/Recovery.h"

#include "assets/Files.h"
#include "scene/SceneIO.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <random>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace {

constexpr const char* kScene = "unsaved.scene";
constexpr const char* kGround = "unsaved.terrain";
constexpr const char* kAbout = "about.json";
constexpr const char* kLock  = "in_use";

std::string within(const std::string& folder, const char* name) { return folder + "/" + name; }

// Only what is known to be ours; a folder with anything else in it stays.
void removeFolder(const std::string& folder) {
    std::error_code ec;
    for (const char* name : {kAbout, kScene, kGround, kLock}) {
        std::filesystem::path file = files::toPath(within(folder, name));
        std::filesystem::remove(file, ec);
        file += ".tmp";
        std::filesystem::remove(file, ec);
    }
    std::filesystem::remove(files::toPath(folder), ec);
}

}  // namespace

// Held for as long as the program runs. The system lets go of it however the program ends.
class Recovery::Lock {
public:
    explicit Lock(const std::string& file) {
#ifdef _WIN32
        handle_ = CreateFileW(files::toPath(file).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
        handle_ = open(file.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (handle_ >= 0 && flock(handle_, LOCK_EX | LOCK_NB) != 0) close(std::exchange(handle_, -1));
#endif
    }
    ~Lock() {
#ifdef _WIN32
        if (held()) CloseHandle(handle_);
#else
        if (held()) close(handle_);
#endif
    }
    Lock(const Lock&)            = delete;
    Lock& operator=(const Lock&) = delete;

#ifdef _WIN32
    bool held() const { return handle_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    bool held() const { return handle_ >= 0; }

private:
    int handle_ = -1;
#endif
};

Recovery::Recovery(std::string root) : root_(std::move(root)) {}

Recovery::~Recovery() { finish(); }

void Recovery::finish() {
    if (!writing_.valid()) return;
    const std::string problem = writing_.get();
    if (!problem.empty()) problem_ = problem;
}

std::string Recovery::takeProblem() {
    if (writing_.valid() && writing_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) finish();
    return std::exchange(problem_, "");
}

bool Recovery::save(const SceneSnapshot& state, const Camera& camera, const std::string& scene, const std::string& project) {
    if (writing_.valid()) {
        if (writing_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        finish();
    }
    if (!lock_) {
        std::random_device random;
        folder_ = root_ + "/" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + "-" + std::to_string(random() % 1000000);
        std::error_code ec;
        std::filesystem::create_directories(files::toPath(folder_), ec);
        auto lock = std::make_unique<Lock>(within(folder_, kLock));
        if (!lock->held()) {
            problem_ = "the folder " + folder_ + " cannot be written to";
            return true;
        }
        lock_ = std::move(lock);
    }
    kept_    = true;
    writing_ = std::async(std::launch::async, [this, state, camera, scene, project, folder = folder_]() -> std::string {
        const auto start = std::chrono::steady_clock::now();
        try {
            std::string message;
            if (!saveScene(within(folder, kScene), state.state(), camera, message)) return message;
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            files::write(within(folder, kAbout), nlohmann::json{{"scene", scene}, {"project", project}, {"time", now}}.dump(2) + "\n");
            seconds_ = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
            return "";
        } catch (const std::exception& e) {
            return e.what();
        }
    });
    return true;
}

void Recovery::clear() {
    finish();
    kept_ = false;
    if (!lock_) return;
    lock_.reset();
    removeFolder(folder_);
}

std::vector<RecoveredScene> Recovery::found() const {
    std::vector<RecoveredScene> list;
    std::error_code             ec;
    for (std::filesystem::directory_iterator it(files::toPath(root_), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (!it->is_directory(ignored)) continue;
        RecoveredScene r;
        r.folder = files::toUtf8(it->path());
        if (r.folder == folder_ && lock_) continue;
        if (!std::filesystem::exists(files::toPath(within(r.folder, kLock)), ignored)) continue;  // not one of ours
        if (!Lock(within(r.folder, kLock)).held()) continue;                                      // another editor, which is running
        try {
            const auto data  = files::read(within(r.folder, kAbout));
            const auto about = nlohmann::json::parse(data.begin(), data.end());
            r.scene          = about.at("scene").get<std::string>();
            r.project        = about.at("project").get<std::string>();
            r.time           = about.at("time").get<int64_t>();
            if (std::filesystem::exists(files::toPath(within(r.folder, kScene)), ignored)) list.push_back(std::move(r));
        } catch (const std::exception&) {
            // Ended before anything was complete.
        }
    }
    std::sort(list.begin(), list.end(), [](const RecoveredScene& a, const RecoveredScene& b) { return a.time > b.time; });
    return list;
}

bool Recovery::load(const RecoveredScene& r, SceneState& state, Camera& camera, std::string& message) { return loadScene(within(r.folder, kScene), state, camera, message); }

void Recovery::discard(const RecoveredScene& r) { removeFolder(r.folder); }
