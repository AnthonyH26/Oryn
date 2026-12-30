// The sky by the height of the sun: air that scatters light, haze, clouds, and the night. Both GLSL and C++ (render/DaySky.cpp), so that the light that
// surfaces get is that of the sky one sees: only what both know, and all numbers with an f.
const float AIR_RADIUS = 6360.0f, AIR_TOP = 60.0f;                   // km
const vec3  AIR_BLUE   = vec3(5.8e-3f, 13.5e-3f, 33.1e-3f);          // scattered per km at the ground
const vec3  AIR_OZONE  = vec3(0.65e-3f, 1.88e-3f, 0.085e-3f);
const float AIR_HAZE   = 3.5e-3f, AIR_SUN = 11.0f;

// How much more air is on the way to the sun than straight up.
float airMass(float c) { return 1.0f / (max(c, 0.0f) + 0.025f * exp(-11.0f * max(c, 0.0f))); }

// What is left of the light of the sun at the ground: white at noon, red in the evening.
vec3 sunLeft(float height) {
    float m = airMass(height);
    return exp(-(AIR_BLUE * 8.0f + AIR_HAZE * 1.3f + AIR_OZONE * 15.0f) * m) * smoothstep(-0.025f, 0.02f, height);
}

// Light of the sun that the air scatters to the eye.
vec3 airLight(vec3 d, vec3 sun) {
    float up = max(d.y, 0.0f), mu = clamp(dot(d, sun), -1.0f, 1.0f);
    float end = sqrt(AIR_RADIUS * AIR_RADIUS * up * up + 2.0f * AIR_RADIUS * AIR_TOP + AIR_TOP * AIR_TOP) - AIR_RADIUS * up;
    vec3  passed = vec3(0.0f), blue = vec3(0.0f), haze = vec3(0.0f), again = vec3(0.0f);
    const int STEPS = 12;
    for (int i = 0; i < STEPS; ++i) {
        float s = (float(i) + 0.5f) / float(STEPS), t = end * s * s, step = end * 2.0f * s / float(STEPS);
        float h = sqrt(AIR_RADIUS * AIR_RADIUS + t * t + 2.0f * AIR_RADIUS * t * up) - AIR_RADIUS;
        float c = (sun.y * AIR_RADIUS + t * mu) / (AIR_RADIUS + h), m = airMass(c);
        float seen = smoothstep(-0.03f, 0.03f, c + sqrt(2.0f * h / AIR_RADIUS));  // of the sun from there
        vec3  dense = vec3(exp(-h / 8.0f), exp(-h / 1.2f), max(1.0f - abs(h - 25.0f) / 15.0f, 0.0f));
        vec3  before = passed;
        passed += dense * step;
        vec3 way = 0.5f * (before + passed) + vec3(dense.x * 8.0f, dense.y * 1.2f, 15.0f * (1.0f - smoothstep(15.0f, 40.0f, h))) * m;
        vec3 left = exp(-(AIR_BLUE * way.x + vec3(AIR_HAZE * 1.1f * way.y) + AIR_OZONE * way.z)) * (seen * step);
        blue += left * dense.x;
        haze += left * dense.y;
        again += exp(-0.3f * (AIR_BLUE * way.x + vec3(AIR_HAZE * way.y) + AIR_OZONE * way.z)) * (seen * step * dense.x);  // light that has been scattered more than once gets farther
    }
    float straight = 0.0796f * 0.51f / pow(1.49f - 1.4f * mu, 1.5f);  // haze scatters mostly forwards
    return AIR_SUN * (blue * AIR_BLUE * 0.0597f * (1.0f + mu * mu) + again * AIR_BLUE * 0.045f + haze * AIR_HAZE * (straight + 0.02f));
}

// Of whole numbers, and with them, so that neighbours agree exactly.
float skyHash(vec2 p) {
    uint h = uint(int(p.x)) * 374761393u + uint(int(p.y)) * 668265263u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return float((h ^ (h >> 16u)) & 0xffffffu) / 16777216.0f;
}
float skyNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0f - 2.0f * f);
    return mix(mix(skyHash(i), skyHash(i + vec2(1.0f, 0.0f)), f.x), mix(skyHash(i + vec2(0.0f, 1.0f)), skyHash(i + vec2(1.0f, 1.0f)), f.x), f.y);
}
float cloudNoise(vec2 p, int octaves) {
    float sum = 0.0f, part = 0.5f;
    for (int i = 0; i < octaves; ++i) {
        sum += part * skyNoise(p);
        p    = vec2(p.x * 1.6f - p.y * 1.2f, p.x * 1.2f + p.y * 1.6f) + 17.3f;
        part *= 0.5f;
    }
    return sum;
}

// rgb = their colour, a = how much they cover. `amount` from 0 to 1; `drift` = how far the wind has moved them.
vec4 cloudsAt(vec3 d, vec3 sun, float amount, vec2 drift, vec3 behind) {
    if (amount <= 0.0f || d.y <= 0.01f) return vec4(0.0f, 0.0f, 0.0f, 0.0f);
    vec2  p     = vec2(d.x, d.z) / (d.y + 0.15f) * 1.7f - drift;
    float from  = mix(0.68f, 0.18f, amount), dense = cloudNoise(p, 6) - from;
    if (dense <= 0.0f) return vec4(0.0f, 0.0f, 0.0f, 0.0f);
    vec2  aside = vec2(sun.x, sun.z) / (abs(sun.y) + 0.4f) * 0.25f;
    float thick = max(cloudNoise(p + aside, 4) - from, 0.0f) + dense * 0.5f;  // what the light has to pass
    float mu    = max(dot(d, sun), 0.0f);
    float light = exp(-thick * 4.5f) * (0.75f + 1.5f * pow(mu, 12.0f)) + 0.12f;
    vec3  color = sunLeft(sun.y + 0.03f) * vec3(1.0f, 1.08f, 1.22f) * light * 1.1f + behind * 0.35f + vec3(0.004f, 0.005f, 0.008f);
    return vec4(color.x, color.y, color.z, smoothstep(0.0f, 0.16f, dense) * smoothstep(0.01f, 0.14f, d.y));
}

// `beyond` = sun, moon and stars, which clouds hide.
vec3 daySky(vec3 d, vec3 sun, float amount, vec2 drift, vec3 beyond) {
    vec3 air   = airLight(d, sun) + vec3(0.0035f, 0.0055f, 0.011f) * (1.4f - 0.6f * max(d.y, 0.0f));
    air = mix(air, vec3(dot(air, vec3(0.3f, 0.55f, 0.15f)) * 0.6f), 0.85f * smoothstep(0.6f, 1.0f, amount));  // nothing is blue or bright below thick clouds
    vec4 cloud = cloudsAt(d, sun, amount, drift, air);
    vec3 above = mix(air + beyond, vec3(cloud.x, cloud.y, cloud.z), cloud.w);
    if (d.y >= 0.0f) return above;
    vec3 ground = vec3(0.24f, 0.22f, 0.19f) * (sunLeft(sun.y) * max(sun.y, 0.0f) + vec3(0.25f, 0.3f, 0.36f) * smoothstep(-0.2f, 0.3f, sun.y) + 0.006f);
    return mix(above, ground, smoothstep(0.0f, 0.06f, -d.y));
}
