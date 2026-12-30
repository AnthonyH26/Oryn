#include "render/Quality.h"

#include "game/GameSettings.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

Quality Quality::of(Level level) {
    switch (level) {
        case Level::Low: return {.samples = 1, .scale = 0.75f, .sunShadows = 1024, .sunRanges = 2, .distance = 0.5f, .plants = 0.5f, .lightShadows = 512, .softShadows = 0, .fogSteps = 0, .occlusion = 0, .reflections = 0, .softParticles = false, .mirrors = 0.4f, .mirrorCount = 1, .textures = 1024};
        case Level::Medium: return {.samples = 2, .scale = 0.85f, .sunShadows = 1536, .sunRanges = 3, .distance = 0.75f, .plants = 0.75f, .lightShadows = 768, .softShadows = 10, .fogSteps = 48, .occlusion = 2, .reflections = 14, .mirrors = 0.5f, .mirrorCount = 2, .textures = 2048};
        case Level::VeryHigh: return {.samples = 8, .sunShadows = 3072, .plants = 1.4f, .lightShadows = 1536, .softShadows = 28, .fogSteps = 96, .occlusion = 4, .reflections = 40, .fineOcclusion = true, .mirrors = 1.0f, .mirrorCount = 4};
        default: return {};
    }
}

Quality Quality::withoutSteady() const {
    Quality q = *this;
    q.steady  = false;
    if (q.samples == 1) q.samples = 2;
    else if (q.scale == of(Level::Medium).scale) q.scale = 1.0f;
    return q;
}

Quality Quality::scaled(double by, bool withFsr) const {
    Quality q = *this;
    q.scale *= static_cast<float>(std::clamp(by, 0.25, 1.0));
    q.fsr = q.steady && withFsr;
    if (q.fsr) q.samples = 1;  // it smooths the edges itself
    return q;
}

const char* Quality::name(Level level) {
    switch (level) {
        case Level::Low: return "Low";
        case Level::Medium: return "Medium";
        case Level::High: return "High";
        default: return "Very high";
    }
}

std::optional<Quality::Level> Quality::find(const std::string& name) {
    for (int i = 0; i < static_cast<int>(Level::Count); ++i) if (name == Quality::name(static_cast<Level>(i))) return static_cast<Level>(i);
    return std::nullopt;
}

Quality Quality::chosen(const GameSettings& settings, Level suggested) {
    Level level = suggested;
    if (const auto name = settings.value(GameSettings::kQuality)) {
        if (const auto exact = find(std::get<std::string>(*name))) level = *exact;
        else {
            int best = 100;
            for (const std::string& o : settings.find(GameSettings::kQuality)->options) {
                const auto offered = find(o);
                if (!offered) continue;
                const int away = static_cast<int>(*offered) - static_cast<int>(suggested), cost = away > 0 ? away * 10 : -away;  // rather a lower one
                if (cost < best) best = cost, level = *offered;
            }
        }
    }
    Quality q = of(level);
    if (!settings.on(GameSettings::kSteady)) q = q.withoutSteady();
    const auto upscaling = settings.value(GameSettings::kUpscaling);
    return q.scaled(settings.number(GameSettings::kRenderScale, 1.0), upscaling && std::get<std::string>(*upscaling) == GameSettings::kFsr);
}

Quality::Level Quality::suggested(bool integrated, uint64_t videoMemory) {
    const uint64_t gigabytes = (videoMemory + (512ull << 20)) >> 30;
    if (integrated || gigabytes < 3) return Level::Low;
    if (gigabytes < 6) return Level::Medium;
    return gigabytes < 12 ? Level::High : Level::VeryHigh;
}
