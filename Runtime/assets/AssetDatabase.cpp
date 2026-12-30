#include "assets/AssetDatabase.h"

#include "assets/FontFile.h"
#include "assets/ModelImporter.h"
#include "assets/Sound.h"
#include "core/Jobs.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

constexpr auto   kScanInterval = std::chrono::milliseconds(1500);
constexpr auto   kSureInterval = std::chrono::seconds(30);  // also when the system has told of no changes
constexpr size_t kMaxFiles     = 20000;
constexpr int    kMaxDepth     = 16;
constexpr size_t kKeptThumbnails = 256;  // in memory, 100 KB each

struct Finished {
    std::string  path;
    AssetPreview preview;
    std::string  error;
};

// Whether anything within a folder may have changed. Looking at thousands of files all the time would keep a core busy.
class Watch {
public:
    Watch() = default;
    ~Watch() { close(); }
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;

    void open(const std::string& folder) {
        close();
#ifdef _WIN32
        handle_ = FindFirstChangeNotificationW(files::toPath(folder).c_str(), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
#else
        (void)folder;
#endif
    }
    // Since the last time. Always true where the system cannot tell. What changes from now on counts for the next time.
    bool changed() {
#ifdef _WIN32
        if (handle_ == INVALID_HANDLE_VALUE) return true;
        const DWORD state = WaitForSingleObject(handle_, 0);
        if (state == WAIT_TIMEOUT) return false;
        if (state != WAIT_OBJECT_0 || !FindNextChangeNotification(handle_)) close();
#endif
        return true;
    }

private:
    void close() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(handle_);
        handle_ = INVALID_HANDLE_VALUE;
#endif
    }
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#endif
};

// Files that belong to models without being assets themselves.
bool isCompanion(const std::string& path) {
    const std::string ext = files::extension(path);
    return ext == ".bin" || ext == ".mtl";
}

}  // namespace

bool isScriptFile(const std::string& path) {
    const std::string ext = files::extension(path);
    return ext == ".py" || ext == ".graph";
}

struct AssetDatabase::Shared {
    std::mutex              mutex;
    std::condition_variable changed;
    bool                    stop = false;
    uint64_t                generation = 0;  // increases with the folder
    std::string             folder, cacheFolder;
    std::vector<Moved>      moves;  // since the last look at the folder

    // Results, taken by update().
    std::optional<std::vector<files::Stamp>> listing;
    bool                                     truncated = false;
    std::vector<std::string>                 changedFiles;
    std::vector<Finished>                    finished;

    std::thread thread;
};

AssetDatabase::AssetDatabase(const std::string& folder, const std::string& cacheFolder)
    : folder_(files::normalized(folder)), shared_(std::make_unique<Shared>()), cacheFolder_(files::normalized(cacheFolder)) {
    shared_->folder      = folder_;
    shared_->cacheFolder = cacheFolder_;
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
    thumbnails_.clear();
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

void AssetDatabase::moved(const Moved& m) {
    {
        std::lock_guard lock(shared_->mutex);
        shared_->moves.push_back(m);
    }
    shared_->changed.notify_all();
}

const AssetInfo* AssetDatabase::find(const std::string& pathOrName) const {
    for (const AssetInfo& a : assets_) if (a.name == pathOrName) return &a;
    const std::string full = files::normalized(pathOrName);
    for (const AssetInfo& a : assets_) if (a.path == full) return &a;
    return nullptr;
}

Image AssetDatabase::thumbnail(const AssetInfo& asset) const {
    if (asset.state != AssetInfo::State::Ready) return {};
    if (const auto it = thumbnails_.find(asset.path); it != thumbnails_.end()) return it->second;
    AssetPreview preview;
    try {
        if (!PreviewCache(cacheFolder_).load(asset.path, preview)) preview = makePreview(asset.path);
    } catch (const std::exception&) {
        return {};  // the file was just deleted or changed; a new preview follows
    }
    return std::move(preview.thumbnail);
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
            a.type     = isModelFile(s.path) ? AssetType::Model : isSoundFile(s.path) ? AssetType::Sound : isScriptFile(s.path) ? AssetType::Script : isFontFile(s.path) ? AssetType::Font : files::extension(s.path) == ".prefab" ? AssetType::Prefab : files::extension(s.path) == ".material" ? AssetType::Material : AssetType::Texture;
            if (a.type == AssetType::Script) a.state = AssetInfo::State::Ready;  // have no preview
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
        thumbnails_.erase(f.path);
        if (thumbnails_.size() < kKeptThumbnails) thumbnails_[f.path] = std::move(it->preview.thumbnail);
        it->preview.thumbnail = {};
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
    Clock::time_point                               nextScan   = Clock::now(), nextSure = nextScan;
    Watch                                           watch;
    std::string                                     watched;
    std::set<std::string>                           renamed;  // have no preview under this name
    std::string                                     folder, cacheFolder;

    while (true) {
        {
            std::unique_lock lock(shared.mutex);
            if (todo.empty()) shared.changed.wait_until(lock, nextScan, [&] { return shared.stop || shared.generation != generation || !shared.moves.empty(); });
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
            if (!shared.moves.empty()) nextScan = Clock::now();
            for (const Moved& m : std::exchange(shared.moves, {})) {
                std::map<std::string, files::Stamp> there;
                for (auto& [path, stamp] : known) {
                    stamp.path = m.of(path);
                    if (m.within(path)) renamed.insert(stamp.path);
                    there[stamp.path] = stamp;
                }
                known = std::move(there);
            }
            folder      = shared.folder;
            cacheFolder = shared.cacheFolder;
        }

        if (Clock::now() >= nextScan) {
            if (watched != folder) watch.open(watched = folder);
            const bool changes = watch.changed();
            if (!first && !changes && renamed.empty() && Clock::now() < nextSure) nextScan = Clock::now() + kScanInterval;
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
                if (name[0] == '.' || !(isModelFile(path) || isTextureFile(path) || isSoundFile(path) || isScriptFile(path) || isFontFile(path) || files::extension(path) == ".prefab" || files::extension(path) == ".material" || isCompanion(path))) continue;
                if (now.size() >= kMaxFiles) { truncated = true; break; }
                now[path] = files::stamp(path);
            }

            std::vector<std::string> changed;
            bool                     different = first || now.size() != known.size();
            for (const auto& [path, stamp] : now) {
                const auto it = known.find(path);
                const bool same = it != known.end() && it->second == stamp;
                if (same && !renamed.contains(path)) continue;
                different = true;
                if (!first && !same) changed.push_back(path);
                if (!isCompanion(path) && !isScriptFile(path)) todo.insert(path);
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
            renamed.clear();
            first    = false;
            nextScan = Clock::now() + kScanInterval;
            nextSure = Clock::now() + kSureInterval;
        }

        if (todo.empty()) continue;
        // Several at a time, on half of the cores so that the editor stays responsive.
        std::vector<Finished> batch(std::min<size_t>(todo.size(), static_cast<size_t>(std::max(jobs::threads() / 2, 1))));
        for (Finished& f : batch) {
            f.path = *todo.begin();
            todo.erase(todo.begin());
        }
        const PreviewCache cache(cacheFolder);
        jobs::parallelFor(batch.size(), 1, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                Finished& f = batch[i];
                try {
                    if (cache.load(f.path, f.preview)) continue;
                    f.preview = makePreview(f.path);
                    cache.save(f.path, f.preview);
                } catch (const std::exception& e) {
                    f.error = *e.what() ? e.what() : "it could not be read";
                }
            }
        });
        for (Finished& done : batch) {
            if (!done.error.empty()) failed.insert(done.path);
            for (const files::Stamp& s : done.preview.sources) {
                auto& list = users[s.path];
                if (s.path != done.path && std::find(list.begin(), list.end(), done.path) == list.end()) list.push_back(done.path);
            }
        }
        std::lock_guard lock(shared.mutex);
        if (shared.generation == generation) shared.finished.insert(shared.finished.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
    }
}
