#include "assets/AssetDatabase.h"

#include "assets/ModelImporter.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

namespace {

constexpr auto   kScanInterval = std::chrono::milliseconds(1500);
constexpr size_t kMaxFiles     = 20000;
constexpr int    kMaxDepth     = 16;

struct Finished {
    std::string  path;
    AssetPreview preview;
    std::string  error;
};

// Files that belong to models without being assets themselves.
bool isCompanion(const std::string& path) {
    const std::string ext = files::extension(path);
    return ext == ".bin" || ext == ".mtl";
}

}  // namespace

struct AssetDatabase::Shared {
    std::mutex              mutex;
    std::condition_variable changed;
    bool                    stop = false;
    uint64_t                generation = 0;  // increases with the folder
    std::string             folder, cacheFolder;

    // Results, taken by update().
    std::optional<std::vector<files::Stamp>> listing;
    bool                                     truncated = false;
    std::vector<std::string>                 changedFiles;
    std::vector<Finished>                    finished;

    std::thread thread;
};

AssetDatabase::AssetDatabase(const std::string& folder, const std::string& cacheFolder)
    : folder_(files::normalized(folder)), shared_(std::make_unique<Shared>()) {
    shared_->folder      = folder_;
    shared_->cacheFolder = files::normalized(cacheFolder);
    shared_->thread      = std::thread([s = shared_.get()] { work(*s); });
}

AssetDatabase::~AssetDatabase() {
    {
        std::lock_guard lock(shared_->mutex);
        shared_->stop = true;
    }
    shared_->changed.notify_all();
    shared_->thread.join();
}

void AssetDatabase::setFolder(const std::string& folder) {
    folder_ = files::normalized(folder);
    assets_.clear();
    scanned_ = truncated_ = false;
    {
        std::lock_guard lock(shared_->mutex);
        shared_->folder = folder_;
        ++shared_->generation;
        shared_->listing.reset();
        shared_->changedFiles.clear();
        shared_->finished.clear();
    }
    shared_->changed.notify_all();
}

const AssetInfo* AssetDatabase::find(const std::string& pathOrName) const {
    for (const AssetInfo& a : assets_) if (a.name == pathOrName) return &a;
    const std::string full = files::normalized(pathOrName);
    for (const AssetInfo& a : assets_) if (a.path == full) return &a;
    return nullptr;
}

int AssetDatabase::pending() const {
    return static_cast<int>(std::count_if(assets_.begin(), assets_.end(), [](const AssetInfo& a) { return a.state == AssetInfo::State::Pending; }));
}

std::vector<std::string> AssetDatabase::update() {
    std::optional<std::vector<files::Stamp>> listing;
    std::vector<std::string>                 changedFiles;
    std::vector<Finished>                    finished;
    {
        std::lock_guard lock(shared_->mutex);
        listing.swap(shared_->listing);
        changedFiles.swap(shared_->changedFiles);
        finished.swap(shared_->finished);
        if (listing) truncated_ = shared_->truncated;
    }

    if (listing) {
        scanned_ = true;
        std::map<std::string, AssetInfo> old;
        for (AssetInfo& a : assets_) old[a.path] = std::move(a);
        assets_.clear();
        const std::filesystem::path root = files::toPath(folder_);
        for (const files::Stamp& s : *listing) {
            if (isCompanion(s.path)) continue;
            AssetInfo a;
            if (const auto it = old.find(s.path); it != old.end()) a = std::move(it->second);  // keep the preview until there is a new one
            a.path     = s.path;
            const auto rel = files::toPath(s.path).lexically_relative(root).generic_u8string();
            a.name     = std::string(rel.begin(), rel.end());
            a.type     = isModelFile(s.path) ? AssetType::Model : AssetType::Texture;
            a.fileSize = s.size;
            assets_.push_back(std::move(a));
        }
        std::sort(assets_.begin(), assets_.end(), [](const AssetInfo& a, const AssetInfo& b) { return a.name < b.name; });
    }
    for (Finished& f : finished) {
        const auto it = std::find_if(assets_.begin(), assets_.end(), [&](const AssetInfo& a) { return a.path == f.path; });
        if (it == assets_.end()) continue;
        it->state   = f.error.empty() ? AssetInfo::State::Ready : AssetInfo::State::Failed;
        it->error   = f.error;
        it->preview = std::move(f.preview);
        ++it->revision;
    }
    return changedFiles;
}

void AssetDatabase::work(Shared& shared) {
    using Clock = std::chrono::steady_clock;
    std::map<std::string, files::Stamp>             known;
    std::map<std::string, std::vector<std::string>> users;  // file -> models that use it
    std::set<std::string>                           todo;
    std::set<std::string>                           failed;  // tried again whenever something changes, as a file may have been missing
    uint64_t                                        generation = 0;
    bool                                            first      = true;
    Clock::time_point                               nextScan   = Clock::now();
    std::string                                     folder, cacheFolder;

    while (true) {
        {
            std::unique_lock lock(shared.mutex);
            if (todo.empty()) shared.changed.wait_until(lock, nextScan, [&] { return shared.stop || shared.generation != generation; });
            if (shared.stop) return;
            if (first || shared.generation != generation) {
                known.clear();
                users.clear();
                todo.clear();
                failed.clear();
                generation = shared.generation;
                nextScan   = Clock::now();
                first      = true;
            }
            folder      = shared.folder;
            cacheFolder = shared.cacheFolder;
        }

        if (Clock::now() >= nextScan) {
            std::map<std::string, files::Stamp> now;
            bool                                truncated = false;
            std::error_code                     ec;
            const auto options = std::filesystem::directory_options::skip_permission_denied;
            for (std::filesystem::recursive_directory_iterator it(files::toPath(folder), options, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code   ignored;
                const std::string name = files::toUtf8(it->path().filename());
                if (it->is_directory(ignored)) {
                    if (name[0] == '.' || it.depth() >= kMaxDepth) it.disable_recursion_pending();
                    continue;
                }
                const std::string path = files::normalized(files::toUtf8(it->path()));
                if (name[0] == '.' || !(isModelFile(path) || isTextureFile(path) || isCompanion(path))) continue;
                if (now.size() >= kMaxFiles) { truncated = true; break; }
                now[path] = files::stamp(path);
            }

            std::vector<std::string> changed;
            bool                     different = first || now.size() != known.size();
            for (const auto& [path, stamp] : now) {
                const auto it = known.find(path);
                if (it != known.end() && it->second == stamp) continue;
                different = true;
                if (!first) changed.push_back(path);
                if (!isCompanion(path)) todo.insert(path);
                if (const auto u = users.find(path); u != users.end()) todo.insert(u->second.begin(), u->second.end());
            }
            for (const auto& [path, stamp] : known) {
                if (now.count(path)) continue;
                todo.erase(path);
                if (const auto u = users.find(path); u != users.end()) for (const std::string& m : u->second) if (now.count(m)) todo.insert(m);
            }
            if (different) {
                for (const std::string& path : failed) if (now.count(path)) todo.insert(path);
                failed.clear();
                std::vector<files::Stamp> listing;
                for (const auto& [path, stamp] : now) listing.push_back(stamp);
                std::lock_guard lock(shared.mutex);
                if (shared.generation != generation) continue;
                shared.listing   = std::move(listing);
                shared.truncated = truncated;
                shared.changedFiles.insert(shared.changedFiles.end(), changed.begin(), changed.end());
            }
            known    = std::move(now);
            first    = false;
            nextScan = Clock::now() + kScanInterval;
        }

        if (todo.empty()) continue;
        Finished done;
        done.path = *todo.begin();
        todo.erase(todo.begin());
        const PreviewCache cache(cacheFolder);
        try {
            if (!cache.load(done.path, done.preview)) {
                done.preview = makePreview(done.path);
                cache.save(done.path, done.preview);
            }
            for (const files::Stamp& s : done.preview.sources) {
                auto& list = users[s.path];
                if (s.path != done.path && std::find(list.begin(), list.end(), done.path) == list.end()) list.push_back(done.path);
            }
        } catch (const std::exception& e) {
            done.error = e.what();
            failed.insert(done.path);
        }
        std::lock_guard lock(shared.mutex);
        if (shared.generation == generation) shared.finished.push_back(std::move(done));
    }
}
