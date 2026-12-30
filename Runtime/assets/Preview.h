#pragma once

#include "assets/Files.h"
#include "assets/Image.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

struct ImportedModel;

constexpr int kThumbnailSize = 160;

// What the asset browser shows without loading an asset.
struct AssetPreview {
    Image                     thumbnail;  // kThumbnailSize square, transparent background
    int                       width = 0, height = 0;               // textures
    float                     seconds = 0.0f, peakDb = 0.0f, averageDb = 0.0f;  // sounds; the picture shows their loudness over time
    int                       channels = 0, sampleRate = 0;
    uint32_t                  triangles = 0;                        // models, from here on
    int                       materials = 0, textures = 0;
    int                       entities = 0;  // prefabs, which also have what models have
    glm::vec3                 size{0.0f};  // in the file's units, normally metres
    std::vector<std::string>  notes;
    std::vector<std::string>  clips;  // animations
    std::vector<files::Stamp> sources;

    bool visible() const { return triangles > 0; }  // whether a model or prefab has anything to look at
    bool onlyClips() const { return triangles == 0 && !clips.empty(); }  // a file with animations for other models
};

// These throw std::exception, use no shared state and can run on any thread.
AssetPreview makePreview(const std::string& path);  // by importing the file
extern AssetPreview (*prefabPreview)(const std::string& path);  // is set by Prefabs.cpp, as this knows nothing of scenes
Image        renderThumbnail(const ImportedModel& model, bool shiny = false);  // shiny: with highlights, for materials

// Previews kept on disk. An entry is valid only as long as none of the files it was made from has changed.
class PreviewCache {
public:
    explicit PreviewCache(std::string folder) : folder_(std::move(folder)) {}

    bool load(const std::string& path, AssetPreview& preview) const;
    void save(const std::string& path, const AssetPreview& preview) const;  // failing is harmless and ignored

private:
    std::string entry(const std::string& path, const char* extension) const;

    std::string folder_;
};
