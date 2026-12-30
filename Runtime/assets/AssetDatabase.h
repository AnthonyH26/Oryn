#pragma once

#include "assets/Moved.h"
#include "assets/Preview.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

enum class AssetType { Model, Texture, Sound, Script, Prefab, Material, Font };

bool isScriptFile(const std::string& path);  // Python, or a graph that becomes that

struct AssetInfo {
    enum class State { Pending, Ready, Failed };

    std::string  path;  // absolute
    std::string  name;  // relative to the asset folder, with forward slashes
    AssetType    type  = AssetType::Model;
    State        state = State::Pending;  // of the preview
    AssetPreview preview;       // without the thumbnail; see AssetDatabase::thumbnail()
    std::string  error;         // why the preview failed
    uint64_t     revision = 0;  // changes with the preview
    uint64_t     fileSize = 0;
};

// Watches a folder and its subfolders for models, textures, sounds and scripts, and makes previews of them. The work is done by a
// background thread; everything here is called on the main thread and returns immediately.
class AssetDatabase {
public:
    AssetDatabase(const std::string& folder, const std::string& cacheFolder);
    ~AssetDatabase();

    AssetDatabase(const AssetDatabase&) = delete;
    AssetDatabase& operator=(const AssetDatabase&) = delete;

    // Call once per frame. Returns the files that have changed on disk since the last call, including buffers and
    // materials that belong to models.
    std::vector<std::string> update();

    const std::vector<AssetInfo>& assets() const { return assets_; }  // sorted by name
    const AssetInfo*              find(const std::string& pathOrName) const;
    // The picture itself, which is only kept in memory for some assets; otherwise read from the cache on disk.
    Image                         thumbnail(const AssetInfo& asset) const;
    int                           pending() const;  // previews still to be made
    bool                          scanned() const { return scanned_; }  // false until the folder has been read once
    bool                          truncated() const { return truncated_; }

    const std::string& folder() const { return folder_; }
    void               setFolder(const std::string& folder);
    void               moved(const Moved& m);  // so that it is not taken for a changed file, and is listed at once

private:
    struct Shared;
    static void work(Shared& shared);

    std::string             folder_;
    std::vector<AssetInfo>  assets_;
    bool                    scanned_   = false;
    bool                    truncated_ = false;
    std::unique_ptr<Shared> shared_;
    std::string             cacheFolder_;
    std::map<std::string, Image> thumbnails_;  // recent ones, by path
};
