#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// What it took to draw a frame.
struct RenderStats {
    float    cpuMs = 0.0f;      // preparing and recording
    float    gpuMs = 0.0f;      // everything, including:
    float    gpuCullMs = 0.0f, gpuShadowMs = 0.0f;
    float    gpuPicturesMs = 0.0f;  // what cameras of the scene draw into textures
    float    gpuSceneMs = 0.0f, gpuEffectsMs = 0.0f;  // objects and particles; ambient occlusion, glow and everything after the scene
    uint32_t objects = 0;       // in the scene; each material of a model counts
    uint32_t drawn = 0;         // of them, in the picture
    uint32_t drawCalls = 0;     // for the picture
    uint32_t lights = 0;        // that reach into the picture
    uint32_t decals = 0;        // of them, the same
    uint32_t mirrors = 0;       // that show the scene
    uint32_t pictures = 0;      // that cameras of the scene have drawn into textures
    uint32_t shadowMaps = 0;    // that had to be drawn again
    uint32_t particles = 0;     // that may be alive
    uint64_t triangles = 0;
    uint64_t gpuMemoryUsed = 0, gpuMemoryReserved = 0;
    uint32_t gpuAllocations = 0;
    uint64_t textureMemory = 0, textureMemoryWhole = 0;  // on the GPU, and if all of them were there in full size
};

struct CapturedImage {
    int                  width = 0, height = 0;
    std::vector<uint8_t> rgb;
};
using CaptureCallback = std::function<void(const CapturedImage& image, const std::string& error)>;
