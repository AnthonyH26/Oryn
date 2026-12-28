// From light, which has no upper end, to what a screen can show. `peak` is the brightest that it can show, where 1 is white paper:
// 1 on normal screens, more on HDR screens. Must match ToneMapping in Runtime/scene/Scene.h.
const int TONE_NEUTRAL = 0, TONE_FILMIC = 1, TONE_NONE = 2;

// Leaves everything as it is up to 3/4 of white, and squeezes only what is brighter (after Khronos PBR Neutral).
const float NEUTRAL_START = 0.76;
vec3 neutral(vec3 c, float peak) {
    float start = max(NEUTRAL_START, 0.5 * peak), brightest = max(c.r, max(c.g, c.b));
    if (brightest <= start) return c;
    float d = peak - start, now = peak - d * d / (brightest + d - start);
    vec3  each = mix(c, peak - d * d / (max(c, vec3(start)) + d - start), greaterThan(c, vec3(start)));
    // Very bright colours go towards white, by way of the colours in between: a fire from orange to yellow, not to pink.
    return mix(c * (now / brightest), each, 1.0 - 1.0 / (0.8 * (brightest - now) / peak + 1.0));
}
// More contrast, and highlights that fade like on film (after ACES, as fitted by Krzysztof Narkowicz).
const vec4  FILMIC   = vec4(2.51, 0.03, 2.43, 0.59);
const float FILMIC_E = 0.14, FILMIC_SCALE = 0.7;
vec3 filmic(vec3 c, float peak) {
    c *= FILMIC_SCALE / peak;
    return clamp(c * (FILMIC.x * c + FILMIC.y) / (c * (FILMIC.z * c + FILMIC.w) + FILMIC_E), 0.0, 1.0) * peak;
}
vec3 toneMap(vec3 c, int mode, float peak) {
    c = max(c, vec3(0.0));
    if (mode == TONE_NEUTRAL) return neutral(c, peak);
    if (mode == TONE_FILMIC) return filmic(c, peak);
    return min(c, vec3(peak));
}

// The light that looks like this colour (sRGB) in the end, for lines and other helpers that are drawn along with the scene.
vec3 lightOf(vec3 srgb, int mode) {
    vec3 c = min(pow(max(srgb, vec3(0.0)), vec3(2.2)), vec3(0.9));
    if (mode == TONE_FILMIC) {
        vec3 a = FILMIC.x - c * FILMIC.z, b = FILMIC.y - c * FILMIC.w;
        return (-b + sqrt(max(b * b + 4.0 * a * c * FILMIC_E, vec3(0.0)))) / (2.0 * a * FILMIC_SCALE);
    }
    float brightest = max(c.r, max(c.g, c.b));
    if (mode == TONE_NONE || brightest <= NEUTRAL_START) return c;
    float d = 1.0 - NEUTRAL_START;
    return c * ((d * d / (1.0 - brightest) - d + NEUTRAL_START) / brightest);
}
