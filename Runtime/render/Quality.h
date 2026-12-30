#pragma once

#include <cstdint>
#include <optional>
#include <string>

// How much work goes into the picture. What a scene asks for is decided by its environment; this only says how well it is done, so
// that the same game runs on weak and on strong computers.
class GameSettings;

struct Quality {
    enum class Level : int { Low, Medium, High, VeryHigh, Count };

    int   samples     = 4;     // anti-aliasing; fewer if the graphics card can't
    bool  steady      = true;  // mixes each picture with those before it, so that nothing shimmers. With a smaller scale, the result is still as large as the window
    bool  fsr         = false;  // that by FSR 2 of AMD instead of the engine's own way: sharper with a scale of about a half, but more work
    float scale       = 1.0f;  // resolution of the scene, compared with that of the window. Menus are always sharp
    int   sunShadows  = 2048;  // pixels along one side of each shadow map of the sun
    int   sunRanges   = 4;     // near ones have more detail; at most kMaxSunRanges
    float distance    = 1.0f;  // times the shadow distance of the scene
    float plants      = 1.0f;  // times the distances up to which the plants of terrains are seen
    int   lightShadows = 1024;  // the same for the other lights
    int   softShadows = 16;    // samples for shadows of lights with a size; 0 = all are equally soft
    int   fogSteps    = 64;    // into the distance, in which light in fog is worked out; 0 = none
    int   occlusion   = 3;     // directions in which ambient occlusion looks; 0 = none
    int   reflections = 24;    // steps in which reflected light is followed through the picture; 0 = none
    bool  fineOcclusion = false;  // for each pixel instead of every fourth
    bool  softParticles = true;
    float mirrors     = 0.75f;  // resolution of what mirrors show, compared with that of the scene
    int   mirrorCount = 3;      // different planes at once; the others only reflect the sky
    int   textures    = 4096;  // the longest side; for those that are loaded from then on

    bool operator==(const Quality&) const = default;

    static constexpr int kMaxSunRanges = 4;
    static Quality       of(Level level);
    Quality              withoutSteady() const;  // and with what takes its place
    Quality              scaled(double by, bool withFsr) const;
    static const char*   name(Level level);  // "Very high"
    static std::optional<Level> find(const std::string& name);
    // What the player has chosen. "Automatic" is what suits the graphics card, or the nearest that the project offers.
    static Quality chosen(const GameSettings& settings, Level suggested);
    // What suits a graphics card.
    static Level suggested(bool integrated, uint64_t videoMemory);
};
