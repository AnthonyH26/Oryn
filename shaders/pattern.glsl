// Patterns of materials without a texture, and light that passes through them. Must match Look in Renderer.cpp.

struct Look {
    vec4 scatter;  // linear colour of the light that passes; w = how many metres it gets
    vec4 pattern;  // which one (0 = none), 1 / metres, how much is covered, how sharp its edges are
    vec4 color;    // linear; w = roughness
    vec4 more;     // metallic, how far it stands out, only where it faces up, strength of the light that passes
};
layout(std430, set = 0, binding = 32) readonly buffer Looks { Look looks[]; };

uvec3 scramble(uvec3 v) {  // pcg3d
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z, v.y += v.z * v.x, v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z, v.y += v.z * v.x, v.z += v.x * v.y;
    return v;
}
float corner(ivec3 cell, vec3 from) { return dot(vec3(scramble(uvec3(cell)) >> 8u) / 8388608.0 - 1.0, from); }

// About -1 to 1. One hill or hollow is about 1 wide.
float hills(vec3 p) {
    ivec3 i = ivec3(floor(p));
    vec3  f = p - vec3(i), u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float a = mix(corner(i, f), corner(i + ivec3(1, 0, 0), f - vec3(1, 0, 0)), u.x), b = mix(corner(i + ivec3(0, 1, 0), f - vec3(0, 1, 0)), corner(i + ivec3(1, 1, 0), f - vec3(1, 1, 0)), u.x);
    float c = mix(corner(i + ivec3(0, 0, 1), f - vec3(0, 0, 1)), corner(i + ivec3(1, 0, 1), f - vec3(1, 0, 1)), u.x), d = mix(corner(i + ivec3(0, 1, 1), f - vec3(0, 1, 1)), corner(i + ivec3(1, 1, 1), f - vec3(1, 1, 1)), u.x);
    return 1.3 * mix(mix(a, b, u.y), mix(c, d, u.y), u.z);
}
// Several of them, each half as large. Those that are smaller than a pixel are left out.
float layers(vec3 p, int count, float pixel) {
    float sum = 0.0, strength = 1.0, total = 0.0;
    for (int i = 0; i < count && (i == 0 || pixel < 0.7); ++i) {
        sum      += hills(p) * strength * clamp(1.4 - pixel * 2.0, 0.0, 1.0);
        total    += strength;
        strength *= 0.55;
        p         = vec3(p.x * 1.6 + p.y * 1.2, p.y * 1.6 - p.x * 1.2, p.z * 2.0) + 17.3;
        pixel    *= 2.0;
    }
    return sum / total;
}

// How much of the pattern is at this place, from 0 to 1. `p` is in metres, `pixel` as large as one is there, `up` from the normal.
float patternAt(Look k, vec3 p, float pixel, float up) {
    p     *= k.pattern.y;
    pixel *= k.pattern.y;
    int   kind = int(k.pattern.x + 0.5);
    float soft = mix(0.5, 0.02, k.pattern.w), amount = k.pattern.z * mix(1.0, smoothstep(0.15, 0.85, up), k.more.z);  // less of it on slopes, and none on walls
    if (amount <= 0.0) return 0.0;
    if (kind == 3) {  // specks: at most one in each cell, wherever it fits into it
        float found = 0.0;
        for (int i = 0; i < 2; ++i) {
            vec3  at = p * (i == 0 ? 4.0 : 6.7) + float(i) * 31.7, cell = floor(at);
            vec3  r  = vec3(scramble(uvec3(ivec3(cell))) >> 8u) / 16777216.0;
            float size = 0.12 + 0.36 * r.x * sqrt(amount), wide = pixel * (i == 0 ? 4.0 : 6.7);
            vec3  centre = mix(vec3(size), vec3(1.0 - size), fract(r.yzx * 7.13 + r.zxy * 3.7));
            float there  = 1.0 - smoothstep(size * (1.0 - soft * 1.6) - wide, size + wide, distance(at - cell, centre));
            found = max(found, fract(r.y * 13.7 + r.z) < amount ? there * clamp(1.5 - wide, 0.0, 1.0) : 0.0);
        }
        return found;
    }
    float v;
    if (kind == 2) {  // veins: where a warped pattern passes zero
        p += 0.7 * vec3(layers(p * 1.1 + 5.2, 2, pixel), layers(p * 1.1 + 47.9, 2, pixel), layers(p * 1.1 + 91.3, 2, pixel));
        v  = 1.0 - smoothstep(0.0, 0.5, abs(layers(p, 3, pixel)));
    } else {
        v = smoothstep(-0.5, 0.5, layers(p, 5, pixel));
    }
    soft = max(soft, min(fwidth(v), 0.5));
    float from = mix(1.0 + soft, -soft, amount);
    return smoothstep(from - soft, from + soft, v);
}

// A normal for a surface that is this much higher, in metres. Takes derivatives.
vec3 raised(vec3 N, vec3 px, vec3 py, float height) {
    vec3  a = cross(py, N), b = cross(N, px);
    float det = dot(px, a);
    return normalize(abs(det) * N - sign(det) * (dFdx(height) * a + dFdy(height) * b));
}
