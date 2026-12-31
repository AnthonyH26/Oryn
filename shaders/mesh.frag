#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "frame.glsl"
#include "tone.glsl"
#include "sky.glsl"
#include "fog.glsl"
#include "pattern.glsl"

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec3 vObjectPos;
layout(location = 3) in vec2 vUv;
layout(location = 4) in vec4 vTangent;  // w = 0 if unknown
layout(location = 5) in vec4 vColor;
layout(location = 6) flat in uint vInstance;

layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 1) uniform sampler2DArrayShadow shadowMap;
layout(set = 0, binding = 2) uniform sampler2DArrayShadow lightShadowMaps;

layout(set = 0, binding = 17) uniform sampler2D occlusionMap;
layout(set = 0, binding = 18) uniform sampler2D sceneDepth;  // of what one doesn't see through
layout(set = 0, binding = 27) uniform sampler2DArray shadowDepths;
layout(set = 0, binding = 28) uniform sampler2DArray lightShadowDepths;

layout(std430, set = 0, binding = 6) readonly buffer Cells { Cell cells[]; };
layout(std430, set = 0, binding = 26) readonly buffer DecalCells { DecalCell decalCells[]; };

// All textures. The first is white and the second a flat normal, for materials without one.
layout(set = 1, binding = 0) uniform sampler2D textures[];

// Without cut-outs, the GPU can skip hidden pixels before running this shader.
layout(constant_id = 0) const bool CUTOUT = false;
layout(constant_id = 1) const bool TERRAIN = false;
layout(constant_id = 2) const bool GRASS = false;
layout(constant_id = 3) const bool BLEND = false;  // only then can it be clear

vec3 shadowAt;  // where this place is in the shadow maps: plants stand still there
#include "terrain_surface.glsl"

#define material instances[vInstance]
vec4 map(uint index) { return texture(textures[nonuniformEXT(index)], vUv, frame.steady.y); }

const float TAU = 6.28318530718;

vec3 hsv2rgb(vec3 c) {
    vec4 K = vec4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0);
    vec3 p = abs(fract(c.xxx + K.xyz) * 6.0 - K.www);
    return c.z * mix(K.xxx, clamp(p - K.xxx, 0.0, 1.0), c.y);
}

// Hue from the angle around the object's vertical axis, so the rainbow wraps
// continuously around the whole shape, twisted slightly with height.
vec3 rainbow(vec3 p) {
    float hue    = atan(p.z, p.x) / TAU + 0.5 + p.y * 0.35;
    float height = clamp(p.y + 0.5, 0.0, 1.0);
    return hsv2rgb(vec3(fract(hue), 0.9 - 0.25 * height, 0.65 + 0.35 * height));
}

vec3 toLinear(vec3 c) { return pow(c, vec3(2.2)); }

// The light of the sky map; without one, a soft sky-to-ground gradient. For reflections, with the roughness of the surface; for all the
// light that arrives, with -1.
vec3 sky(vec3 dir, float roughness) {
    if (frame.screen.w > 0.5) return (roughness < 0.0 ? skyDiffuse(dir) : skyReflection(dir, roughness)) * frame.params.x;
    return mix(vec3(0.20, 0.18, 0.16), vec3(0.50, 0.58, 0.72), dir.y * 0.5 + 0.5) * 0.45 * frame.params.x;
}

// Shadows of lights that have a size: the farther away what casts them is, the softer.
const int MOST_BLOCKERS = 14;
float turned() { return TAU * fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy) + frame.steady.x, vec2(0.06711056, 0.00583715)))); }
vec2  onDisk(int i, int count, float turn) {
    float r = sqrt((float(i) + 0.5) / float(count)), a = float(i) * 2.39996323 + turn;
    return vec2(cos(a), sin(a)) * r;
}

// With parallel light. `m` takes the world to the map; `p` is the place in it, `slope` how the depth of the surface changes there.
float softShadow(sampler2DArrayShadow map, sampler2DArray depths, mat4 m, vec3 p, float layer, vec3 N, float size) {
    vec3  X = vec3(m[0].x, m[1].x, m[2].x), Y = vec3(m[0].y, m[1].y, m[2].y), Z = vec3(m[0].z, m[1].z, m[2].z);
    vec3  s = vec3(length(X), length(Y), length(Z)), n = vec3(dot(N, X) / s.x, dot(N, Y) / s.y, dot(N, Z) / s.z);
    vec2  slope = clamp(-n.xy / (abs(n.z) > 0.05 ? n.z : 0.05 * (n.z < 0.0 ? -1.0 : 1.0)), -6.0, 6.0) * s.z;  // depth per metre
    int   count = int(frame.counts.z), search = min(count, MOST_BLOCKERS);
    vec2  uv = p.xy * 0.5 + 0.5, pixels = vec2(textureSize(depths, 0).xy);
    float texel = 2.0 / (s.x * pixels.x), turn = turned();
    float reach = clamp(size * min(p.z / s.z, 25.0) * 0.5, 2.0 * texel, 60.0 * texel);  // metres
    float sum = 0.0, found = 0.0;
    for (int i = 0; i < search; ++i) {
        vec2  d = onDisk(i, search, turn) * reach;
        float z = texelFetch(depths, ivec3(clamp((uv + d * s.xy * 0.5) * pixels, vec2(0.0), pixels - 1.0), int(layer)), 0).r;
        if (z < p.z + dot(slope, d) - texel * s.z) sum += z, found += 1.0;
    }
    if (found == 0.0) {  // nothing, or too thin
        if (textureGrad(map, vec4(uv, layer, p.z - texel * s.z), vec2(0.0), vec2(0.0)) > 0.99) return 1.0;
        sum = p.z, found = 1.0;
    }
    float radius = clamp((p.z - sum / found) / s.z * size * 0.5, 1.2 * texel, 60.0 * texel);
    float seen = 0.0;
    for (int i = 0; i < count; ++i) {
        vec2 d = onDisk(i, count, turn) * radius;
        seen += textureGrad(map, vec4(uv + d * s.xy * 0.5, layer, p.z + min(dot(slope, d), 0.0) - texel * s.z * 0.5), vec2(0.0), vec2(0.0));
    }
    return seen / float(count);
}

// Of a lamp. `away` = distance along the direction of the map, `metre` = how large one is in it, there.
float softShadow(vec2 uv, int layer, float depth, float away, float metre, float range, float size) {
    int   count = int(frame.counts.z), search = min(count, MOST_BLOCKERS);
    vec2  pixels = vec2(textureSize(lightShadowDepths, 0).xy);
    float texel = 1.0 / pixels.x, turn = turned(), sum = 0.0, found = 0.0, first = min(0.05, range * 0.5);
    float reach = clamp(size * metre * 2.0, 2.0 * texel, 40.0 * texel);
    for (int i = 0; i < search; ++i) {
        vec2  at = (uv + onDisk(i, search, turn) * reach) * pixels;
        float z  = texelFetch(lightShadowDepths, ivec3(clamp(at, vec2(0.0), pixels - 1.0), layer), 0).r;
        float d  = first * range / (range - z * (range - first));
        if (d < away * 0.985 - 0.01) sum += d, found += 1.0;
    }
    if (found == 0.0) {
        if (textureGrad(lightShadowMaps, vec4(uv, float(layer), depth), vec2(0.0), vec2(0.0)) > 0.99) return 1.0;
        sum = away, found = 1.0;
    }
    float between = sum / found, radius = clamp((away - between) / between * size * 0.5 * metre, 1.2 * texel, 40.0 * texel), seen = 0.0;
    float nearer = away - away * radius / texel * 0.0012;  // a wide look would otherwise find the surface itself
    depth = min(depth, (range - first * range / max(nearer, first)) / (range - first));
    for (int i = 0; i < count; ++i) seen += textureGrad(lightShadowMaps, vec4(uv + onDisk(i, count, turn) * radius, float(layer), depth), vec2(0.0), vec2(0.0));
    return seen / float(count);
}

// The average of 3 x 3 lookups, each of which mixes four pixels of the map. Of the 4 x 4 pixels in it, those in the middle count fully and those
// at the edges in part, so that 2 x 2 lookups between the right pixels give the same.
float around(sampler2DArrayShadow map, vec2 uv, float layer, float depth) {
    if (GRASS) return textureGrad(map, vec4(uv, layer, depth), vec2(0.0), vec2(0.0));  // nobody sees where exactly a shadow ends on blades
    vec2 size = vec2(textureSize(map, 0).xy), at = uv * size - 0.5, first = floor(at), f = at - first;
    vec2 wa = 2.0 - f, wb = 1.0 + f, a = (first - 0.5 + 1.0 / wa) / size, b = (first + 1.5 + f / wb) / size;
    return (textureGrad(map, vec4(a, layer, depth), vec2(0.0), vec2(0.0)) * wa.x * wa.y + textureGrad(map, vec4(b.x, a.y, layer, depth), vec2(0.0), vec2(0.0)) * wb.x * wa.y
          + textureGrad(map, vec4(a.x, b.y, layer, depth), vec2(0.0), vec2(0.0)) * wa.x * wb.y + textureGrad(map, vec4(b, layer, depth), vec2(0.0), vec2(0.0)) * wb.x * wb.y) / 9.0;
}

// Fraction of sunlight that reaches the surface (1 = fully lit), with 3x3 filtering.
float sunVisibility(vec3 N, float NdotL) {
    if (frame.toSun.w < 0.5 || NdotL <= 0.0) return 1.0;
    float seen = 0.0, left = 1.0;
    // The first map that contains the place, and near its edge a mixture with the next one.
    for (int i = 0; i < int(frame.params.z) && left > 0.0; ++i) {
        // Look up slightly off the surface, more at grazing angles, to avoid self-shadowing.
        vec3  p      = (frame.sunViewProj[i] * vec4(shadowAt + N * frame.sunTexels[i] * (1.0 + 2.0 * (1.0 - NdotL)), 1.0)).xyz;
        float inside = clamp((0.99 - max(max(abs(p.x), abs(p.y)), p.z)) * 12.0, 0.0, 1.0);  // also not behind it
        if (inside <= 0.0) continue;
        float sum = 0.0;
        if (!GRASS && frame.counts.z > 0u && frame.sunColor.w > 0.0) sum = softShadow(shadowMap, shadowDepths, frame.sunViewProj[i], p, float(i), N, frame.sunColor.w);
        else sum = around(shadowMap, p.xy * 0.5 + 0.5, float(i), p.z);
        seen += min(inside, left) * sum;
        left -= min(inside, left);
    }
    return seen + left;
}

// The same for the lights of the scene. `fromLight` points from the light to the surface.
float lightVisibility(int i, vec3 N, vec3 fromLight, float NdotL) {
    int layer = int(floor(lights[i].params.y + 0.5));
    if (layer < 0 || NdotL <= 0.0) return 1.0;
    int   type  = int(lights[i].color.w + 0.5);
    float texel = lights[i].params.z;
    if (type != LIGHT_DIRECTIONAL) texel *= length(fromLight);
    if (type == LIGHT_POINT) {  // six layers: +X -X +Y -Y +Z -Z
        vec3 a = abs(fromLight);
        if (a.x >= a.y && a.x >= a.z) layer += fromLight.x > 0.0 ? 0 : 1;
        else if (a.y >= a.z) layer += fromLight.y > 0.0 ? 2 : 3;
        else layer += fromLight.z > 0.0 ? 4 : 5;
    }
    vec4 clip = frame.shadowViewProj[layer] * vec4(shadowAt + N * texel * (1.0 + 2.0 * (1.0 - NdotL)), 1.0);
    if (clip.w <= 0.0) return 1.0;
    vec3 p  = clip.xyz / clip.w;
    vec2 uv = p.xy * 0.5 + 0.5;
    if (p.z > 1.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return 1.0;
    if (!GRASS && frame.counts.z > 0u && lights[i].params.w > 0.0) {
        if (type == LIGHT_DIRECTIONAL) return softShadow(lightShadowMaps, lightShadowDepths, frame.shadowViewProj[layer], p, float(layer), N, lights[i].params.w);
        return softShadow(uv, layer, p.z, clip.w, 1.0 / (lights[i].params.z * float(textureSize(lightShadowMaps, 0).x) * clip.w), lights[i].positionRange.w, lights[i].params.w);
    }
    return around(lightShadowMaps, uv, float(layer), p.z);
}

// Light that passes through skin, wax or leaves. What the light has to go through is known from the shadow maps, which show where it gets in.
vec4 scatter = vec4(0.0);  // the colour, times its strength; w = how many metres it gets
vec3 left(float way) { return exp(-way / (scatter.w * (0.25 + scatter.rgb / max(max(scatter.r, max(scatter.g, scatter.b)), 1e-3)))); }

// `m` takes the world to a map of parallel light.
vec3 leftInMap(sampler2DArray depths, mat4 m, vec3 p, int layer) {
    vec2  pixels = vec2(textureSize(depths, 0).xy);
    float metre  = length(vec3(m[0].z, m[1].z, m[2].z)), texel = 2.0 / (length(vec3(m[0].x, m[1].x, m[2].x)) * pixels.x), turn = turned();
    vec3  sum    = vec3(0.0);
    for (int i = 0; i < 6; ++i) {
        float z = texelFetch(depths, ivec3(clamp((p.xy * 0.5 + 0.5) * pixels + onDisk(i, 6, turn) * 2.0, vec2(0.0), pixels - 1.0), layer), 0).r;
        sum += left(max((p.z - z) / metre - texel, 0.0));
    }
    return sum / 6.0;
}
vec3 sunLeft(float NdotL) {
    if (frame.toSun.w > 0.5) {
        for (int i = 0; i < int(frame.params.z); ++i) {
            vec3 p = (frame.sunViewProj[i] * vec4(shadowAt, 1.0)).xyz;
            if (max(max(abs(p.x), abs(p.y)), p.z) < 0.97) return leftInMap(shadowDepths, frame.sunViewProj[i], p, i);
        }
    }
    return left(max(-NdotL, 0.0) * scatter.w * 4.0);  // nobody knows
}
vec3 lightLeft(int i, vec3 fromLight, float NdotL) {
    int layer = int(floor(lights[i].params.y + 0.5)), type = int(lights[i].color.w + 0.5);
    if (layer >= 0) {
        if (type == LIGHT_POINT) {
            vec3 a = abs(fromLight);
            if (a.x >= a.y && a.x >= a.z) layer += fromLight.x > 0.0 ? 0 : 1;
            else if (a.y >= a.z) layer += fromLight.y > 0.0 ? 2 : 3;
            else layer += fromLight.z > 0.0 ? 4 : 5;
        }
        vec4 clip = frame.shadowViewProj[layer] * vec4(shadowAt, 1.0);
        vec3 p    = clip.xyz / max(clip.w, 1e-5);
        if (clip.w > 0.0 && p.z <= 1.0 && all(lessThan(abs(p.xy), vec2(1.0)))) {
            if (type == LIGHT_DIRECTIONAL) return leftInMap(lightShadowDepths, frame.shadowViewProj[layer], p, layer);
            float range = lights[i].positionRange.w, first = min(0.05, range * 0.5), turn = turned();
            vec2  pixels = vec2(textureSize(lightShadowDepths, 0).xy);
            vec3  sum = vec3(0.0);
            for (int k = 0; k < 6; ++k) {
                float z = texelFetch(lightShadowDepths, ivec3(clamp((p.xy * 0.5 + 0.5) * pixels + onDisk(k, 6, turn) * 2.0, vec2(0.0), pixels - 1.0), layer), 0).r;
                sum += left(max(clip.w * 0.995 - first * range / (range - z * (range - first)), 0.0));
            }
            return sum / 6.0;
        }
    }
    return left(max(-NdotL, 0.0) * scatter.w * 4.0);
}
// What of it arrives at the camera: soft where the light turns away, and bright when one looks towards it.
vec3 passed(vec3 N, vec3 V, vec3 L, vec3 albedo) {
    float seen = max(dot(-V, L), 0.0), NdotL = dot(N, L), side = NdotL > 0.0 ? 0.3 * (1.0 - NdotL) * (1.0 - NdotL) : 0.3 - 0.2 * NdotL;
    return scatter.rgb * mix(vec3(1.0), albedo, 0.5) * (side + 0.6 * seen * seen * seen);
}

// How much of the sky this place sees: from a smaller picture, without mixing in what is much nearer or farther away.
float openSky(float depth) {
    if (frame.screen.x <= 0.0) return 1.0;
    vec2 uv = gl_FragCoord.xy / frame.clusters.xy, f = fract(uv * vec2(textureSize(occlusionMap, 0)) - 0.5);
    vec4 near = abs(textureGather(occlusionMap, uv, 1) - depth) / (0.05 * depth);
    vec4 w    = vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y)) * max(1.0 - near, 0.0) + 1e-4;
    return pow(dot(textureGather(occlusionMap, uv, 0), w) / dot(w, vec4(1.0)), frame.screen.x);
}

vec3 finish(vec3 color) {
    vec4 fog = fogAt(vWorldPos, vec4(gl_FragCoord.xy / frame.clusters.xy * 2.0 - 1.0, 0.0, 1.0));
    return min((color * fog.a + fog.rgb) * frame.params.w, vec3(60000.0));
}

// Lambert diffuse + GGX specular. Light colours are scaled so that a white surface facing a light
// of intensity 1 is white, hence no division by pi.
vec3 shade(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 F0, float metallic, float alpha) {
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0) return vec3(0.0);
    vec3  H     = normalize(L + V);
    float NdotV = max(dot(N, V), 1e-3);
    float NdotH = max(dot(N, H), 0.0);
    float a2    = alpha * alpha;
    float d     = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float D     = a2 / (d * d);
    float vis   = 0.5 / (NdotL * sqrt(NdotV * NdotV * (1.0 - a2) + a2) + NdotV * sqrt(NdotL * NdotL * (1.0 - a2) + a2));
    vec3  F     = F0 + (1.0 - F0) * pow(1.0 - max(dot(V, H), 0.0), 5.0);
    return (albedo * (1.0 - metallic) * (1.0 - F) + F * D * vis) * NdotL;
}

// The normal of the surface with the normal map applied. Takes derivatives, so call it unconditionally.
vec3 surfaceNormal() {
    vec3 N = normalize(vNormal);
    // Directions in which the texture coordinates grow, for meshes without tangents.
    vec3  px = dFdx(vWorldPos), py = dFdy(vWorldPos);
    vec2  ux = dFdx(vUv), uy = dFdy(vUv);
    float det = ux.x * uy.y - uy.x * ux.y;
    if (material.params.w == 0.0) return N;

    vec3 T, B;
    if (vTangent.w != 0.0) {
        T = normalize(vTangent.xyz - N * dot(N, vTangent.xyz));
        B = cross(N, T) * sign(vTangent.w);
    } else {
        if (abs(det) < 1e-20) return N;
        T = (px * uy.y - py * ux.y) * sign(det);
        B = (px * uy.x - py * ux.x) * sign(det);  // -dP/dv: v grows downwards, but +Y in a normal map is up
        T -= N * dot(N, T);
        if (dot(T, T) < 1e-20) return N;
        T = normalize(T);
        B = cross(N, T) * (dot(cross(N, T), B) < 0.0 ? -1.0 : 1.0);
    }
    vec3 n = map(material.maps.z).xyz * 2.0 - 1.0;
    n.xy *= material.params.w;
    return normalize(T * n.x + B * n.y + N * max(n.z, 1e-3));
}

// What is seen through the surface, times how much of it gets here, and how much of the own colour covers it.
vec3 through = vec3(0.0), covered = vec3(1.0);

vec2 placeInPicture(vec3 at) {
    vec4 p = frame.viewProj * vec4(at, 1.0);
    return p.xy / max(p.w, 1e-4) * 0.5 + 0.5;
}

// The slope of small waves, which run with the wind and a little across it. Those that are smaller than a pixel are left out.
vec3 withWaves(vec3 N, vec2 at, float pixel, float strength) {
    float speed = length(frame.wind.xy), blows = speed > 0.01 ? atan(frame.wind.y, frame.wind.x) : 0.6;
    vec2  slope = vec2(0.0);
    float size  = 5.3, turn = 0.35;
    for (int i = 0; i < 7; ++i) {
        vec2  d    = vec2(cos(blows + turn), sin(blows + turn));
        float k    = TAU / size, phase = dot(d, at) * k - sqrt(9.81 * k) * frame.wind.w + float(i) * 1.7;
        phase     += 0.8 * sin(dot(vec2(-d.y, d.x), at) * k * 0.37 + float(i));  // no straight lines
        slope     += d * cos(phase) * smoothstep(1.0, 3.0, size / max(pixel, 1e-5));
        size      *= 0.61;
        turn       = -turn * 1.35;
    }
    return normalize(N + vec3(-slope.x, 0.0, -slope.y) * strength * 0.09);
}

// What a flat mirror shows, and how much of the reflection it is.
vec4 mirrored(vec3 N, vec3 V, float roughness) {
    uint which = (material.emissiveMap >> 28) & 7u;
    if (which == 0u) return vec4(0.0);
    vec4 plane = frame.mirrorPlanes[which - 1u];
    vec3 flatN = normalize(vNormal);
    if (abs(dot(flatN, plane.xyz)) < 0.99 || abs(dot(plane, vec4(vWorldPos, 1.0))) > 0.02) return vec4(0.0);  // another side of it
    // Follows the light a little further, and looks for that place in the picture.
    vec3 at = vWorldPos + reflect(-V, N) * 6.0;
    vec2 uv = gl_FragCoord.xy / frame.clusters.xy;
    if (dot(N, plane.xyz) < 0.99999) uv = placeInPicture(at - 2.0 * dot(plane, vec4(at, 1.0)) * plane.xyz);
    uv = clamp(vec2(1.0 - uv.x, uv.y), 0.001, 0.999);
    float level = min(9.0 * pow(roughness, 1.3) - 0.2, float(frame.behind.z) - 1.0);
    return vec4(textureLod(textures[nonuniformEXT(frame.mirrorSlots[which - 1u])], uv, max(level, 0.0)).rgb / max(frame.params.w, 1e-4), 1.0 - smoothstep(0.45, 0.8, roughness));
}

// Of what is seen at this place of the picture (-1 to 1), relative to the camera.
vec3 seenAt(vec2 at) {
    float d = distanceOf(textureLod(sceneDepth, at * 0.5 + 0.5, 0.0).r);
    vec2  s = (at + frame.lens.zw) / frame.lens.xy * (frame.cameraPos.w > 0.5 ? d : 1.0);
    return frame.cameraForward.xyz * d + frame.cameraRight.xyz * s.x + frame.cameraUp.xyz * s.y;
}

// What the light that is reflected here has come from, as far as it is in the picture, and how much of the reflection it is.
vec4 reflected(vec3 N, vec3 V, float roughness, float strength, bool current) {
    vec3 R    = reflect(-V, N);
    strength *= frame.cameraForward.w * (1.0 - smoothstep(0.3, 0.6, roughness)) * (1.0 - smoothstep(0.4, 0.8, dot(R, V)));  // what is reflected back shows the sides of things that aren't seen
    if (frame.behind.w == 0u || strength < 0.02) return vec4(0.0);
    float here  = max(dot(vWorldPos - frame.cameraPos.xyz, frame.cameraForward.xyz), 0.01);
    vec3  start = vWorldPos + N * here * 0.004;
    float reach = max(30.0, here * 2.0), forward = dot(R, frame.cameraForward.xyz);
    if (forward < 0.0) reach = min(reach, 0.95 * here / -forward);  // not to behind the camera
    vec4 a = frame.viewProj * vec4(start, 1.0), b = frame.viewProj * vec4(start + R * reach, 1.0);
    vec3 from = a.xyz / a.w, way = b.xyz / b.w - from;
    // A line in the picture, up to its edge.
    vec2  edge = (sign(way.xy) - from.xy) / (abs(way.xy) + 1e-6) * sign(way.xy);
    float most = clamp(min(edge.x, edge.y), 0.0, 1.0);
    int   steps  = int(frame.behind.w);
    float jitter = fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy) + frame.steady.x, vec2(0.06711056, 0.00583715))));
    float before = 0.0, last = here;
    for (int i = 0; i < steps; ++i) {
        float t    = most * pow((float(i) + 0.6 + 0.4 * jitter) / float(steps), 1.4);
        vec3  p    = from + way * t;
        float ray  = distanceOf(p.z), there = distanceOf(textureLod(sceneDepth, p.xy * 0.5 + 0.5, 0.0).r);
        float behind = ray - there, thick = abs(ray - last) + 0.02 * ray + 0.1;
        if (behind > 0.0 && behind < thick) {
            float low = before, high = t;
            for (int k = 0; k < 6; ++k) {
                float middle = 0.5 * (low + high);
                p = from + way * middle;
                if (distanceOf(p.z) > distanceOf(textureLod(sceneDepth, p.xy * 0.5 + 0.5, 0.0).r)) high = middle; else low = middle;
            }
            p   = from + way * high;
            ray = distanceOf(p.z);
            if (ray - distanceOf(textureLod(sceneDepth, p.xy * 0.5 + 0.5, 0.0).r) < 0.02 * ray + 0.05) {
                // Its other side is what would have to be reflected, but that isn't in the picture.
                vec2 pixel = 2.0 / frame.clusters.xy;
                vec3 c = seenAt(p.xy), u = seenAt(p.xy + vec2(pixel.x, 0.0)) - c, u2 = c - seenAt(p.xy - vec2(pixel.x, 0.0)), v = seenAt(p.xy + vec2(0.0, pixel.y)) - c, v2 = c - seenAt(p.xy - vec2(0.0, pixel.y));
                vec3 side = cross(dot(u, u) < dot(u2, u2) ? u : u2, dot(v, v) < dot(v2, v2) ? v : v2);
                side     *= sign(dot(side, frame.cameraPos.w > 0.5 ? -c : -frame.cameraForward.xyz));  // towards the camera
                strength *= smoothstep(0.02, -0.12, dot(normalize(side + 1e-9), R));
                float along = reach * high * a.w / mix(b.w, a.w, high);  // in the world
                vec4  then  = (current ? frame.viewProj : frame.lastViewProj) * vec4(start + R * along, 1.0);
                vec2  uv    = then.xy / then.w * 0.5 + 0.5, border = min(min(uv, 1.0 - uv), 0.5 - 0.5 * abs(p.xy));
                float seen  = clamp(min(border.x, border.y) * 12.0, 0.0, 1.0) * (1.0 - smoothstep(0.7, 1.0, along / reach));
                if (then.w <= 0.0 || seen <= 0.0) return vec4(0.0);
                float spread = roughness * roughness * along * abs(frame.lens.y) * frame.clusters.y / (frame.cameraPos.w > 0.5 ? ray : 1.0);
                float level  = min(log2(max(spread, 1.0)), float(frame.behind.y) - 1.0);
                return vec4(textureLod(textures[nonuniformEXT(frame.behind.x)], uv, level).rgb / max(frame.params.w, 1e-4), min(strength, 1.0) * seen);
            }
        }
        before = t, last = ray;
    }
    return vec4(0.0);
}

// Finds out what is behind something clear, bent by its surface.
void seeThrough(vec3 N, vec3 V, vec3 albedo, float roughness) {
    float opacity = material.clear.x, bends = material.clear.y, clarity = material.clear.w, thick = material.emissive.w;
    vec2  uv      = gl_FragCoord.xy / frame.clusters.xy;
    float here    = dot(vWorldPos - frame.cameraPos.xyz, frame.cameraForward.xyz), slant = max(dot(-V, frame.cameraForward.xyz), 0.05);
    float far     = max(distanceOf(textureLod(sceneDepth, uv, 0.0).r) - here, 0.0) / slant;  // up to what is behind it
    if (bends > 1.001) {
        vec3  into = refract(-V, N, 1.0 / bends);
        float way  = clarity > 0.0 ? min(far, 6.0) : min(far, thick);
        vec2  bent = clamp(placeInPicture(vWorldPos + into * way), 0.001, 0.999);
        float there = max(distanceOf(textureLod(sceneDepth, bent, 0.0).r) - here, 0.0) / slant;
        if (there > 0.0) uv = bent, far = there;  // not what is in front of it
    }
    vec3 seen = textureLod(textures[nonuniformEXT(frame.behind.x)], uv, min(9.0 * pow(max(roughness - 0.05, 0.0), 1.2), float(frame.behind.y) - 1.0)).rgb / max(frame.params.w, 1e-4);
    vec3 left = vec3(1.0 - opacity);
    if (clarity > 0.0) left *= exp(-(thick > 0.0 ? min(far, thick / slant) : far) / clarity * (1.4 - albedo));  // its own colour gets the furthest
    else left *= mix(vec3(1.0), albedo, min(thick * 8.0 + 0.5, 1.0));
    covered = 1.0 - (clarity > 0.0 ? left : vec3(1.0 - opacity));
    through = seen * left;
}

uint cellAt(float depth) {
    float slice = log(max(depth, 1e-4) / frame.clusters.z) / log(frame.clusters.w / frame.clusters.z) * float(GRID.z);
    uvec3 at    = min(uvec3(gl_FragCoord.xy / frame.clusters.xy * vec2(GRID.xy), max(slice, 0.0)), GRID - 1u);
    return at.x + GRID.x * (at.y + GRID.y * at.z);
}

// What lies on the surface: changes what it is made of. `px` and `py` are the derivatives of the position.
void cover(vec3 px, vec3 py, inout vec3 N, inout vec3 albedo, inout float roughness, inout float metallic, inout float occlusion, inout vec3 glow) {
    vec3 outside = normalize(vNormal) * (gl_FrontFacing ? 1.0 : -1.0);
    uint cell    = cellAt(dot(vWorldPos - frame.cameraPos.xyz, frame.cameraForward.xyz));
    bool moving  = (material.emissiveMap & MOVING) != 0u;
    vec3 bent    = N;
    for (uint k = decalCells[cell].count; k > 0u; --k) {
        uint i = decalCells[cell].decals[k - 1u], target = decals[i].target;
        if (target == DECAL_STILL ? moving : target != DECAL_ALL && target != material.entity) continue;
        vec4 back = vec4(-decals[i].rotation.xyz, decals[i].rotation.w);
        vec3 size = decals[i].halfSize.xyz, p = rotate(back, vWorldPos - decals[i].position.xyz) / size;
        if (any(greaterThan(abs(p), vec3(1.0)))) continue;
        float limit = decals[i].halfSize.w;
        float a = decals[i].position.w * smoothstep(limit, min(limit + 0.15, 1.0), dot(outside, rotate(decals[i].rotation, vec3(0, 0, 1)))) * min((1.0 - abs(p.z)) * 8.0, 1.0);
        if (a <= 0.0) continue;
        vec2 fit = vec2(0.5, -0.5) * decals[i].color.w, uv = p.xy * fit + 0.5 * decals[i].color.w;
        vec2 dx  = rotate(back, px).xy / size.xy * fit, dy = rotate(back, py).xy / size.xy * fit;
        if (decals[i].color.w == 1.0) {  // so that its edges don't show what is at the opposite ones
            vec2 inset = min(0.5 * max(abs(dx), abs(dy)) + 0.5 / vec2(textureSize(textures[nonuniformEXT(decals[i].maps.x)], 0)), 0.5);
            uv = clamp(uv, inset, 1.0 - inset);
        }
        vec4 color = textureGrad(textures[nonuniformEXT(decals[i].maps.x)], uv, dx, dy);
        a *= color.a;
        if (a < 0.002) continue;
        vec3 mr = textureGrad(textures[nonuniformEXT(decals[i].maps.y)], uv, dx, dy).rgb;
        color.rgb *= decals[i].color.rgb;
        albedo    = mix(albedo, color.rgb, a);
        roughness = mix(roughness, clamp(decals[i].params.x * mr.g, 0.05, 1.0), a);
        metallic  = mix(metallic, clamp(decals[i].params.y * mr.b, 0.0, 1.0), a);
        if (decals[i].params.w > 0.5) occlusion *= mix(1.0, textureGrad(textures[nonuniformEXT(decals[i].maps.w)], uv, dx, dy).r, a);
        vec3 shine = decals[i].emissive.rgb * textureGrad(textures[nonuniformEXT(decals[i].emissiveMap)], uv, dx, dy).rgb + color.rgb * decals[i].emissive.w;
        glow = mix(glow, shine, a);
        if (decals[i].params.z > 0.5) {
            vec3 n    = textureGrad(textures[nonuniformEXT(decals[i].maps.z)], uv, dx, dy).xyz * 2.0 - 1.0;
            vec3 bump = rotate(decals[i].rotation, vec3(n.xy, 0.0)) + N * max(n.z, 1e-3);
            bent = mix(bent, normalize(bump), a);
        }
    }
    N = normalize(bent);
}

// Everything that arrives at the camera from a surface.
// Soft shadows look at different places in each pixel. The four of a block that is shaded together know of each other, which makes four times as many samples.
vec3 inBlock(vec3 x) {
    if (frame.counts.z == 0u || GRASS || material.emissive.w > 0.0) return x;  // where pixels can be cut out, there may be no neighbour
    vec2 side = 0.5 - vec2(ivec2(gl_FragCoord.xy) & 1);
    x += side.x * dFdxFine(x);
    return clamp(x + side.y * dFdyFine(x), vec3(0.0), vec3(1.0));
}

vec3 lit(vec3 N, vec3 albedo, float roughness, float metallic, float occlusion, bool transparent, vec3 glow) {
    float own       = material.clear.y > 1.0 ? pow((material.clear.y - 1.0) / (material.clear.y + 1.0), 2.0) : 0.04;
    vec3  F0        = mix(vec3(own), albedo, metallic);
    float alpha     = roughness * roughness;

    if (!GRASS && !gl_FrontFacing) N = -N;  // two-sided (planes seen from below)
    vec3  V     = normalize(toEye(vWorldPos));
    float depth = dot(vWorldPos - frame.cameraPos.xyz, frame.cameraForward.xyz);
    if (!transparent) occlusion *= openSky(depth);  // what is transparent isn't in that picture

    // Ambient: diffuse sky light plus a cheap reflection of the same sky.
    vec3 fresnel = F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(1.0 - max(dot(N, V), 0.0), 5.0);
    vec3 R       = mix(reflect(-V, N), N, roughness);
    vec4 mirror  = !TERRAIN && !GRASS ? mirrored(N, V, roughness) : vec4(0.0);
    if (!GRASS && mirror.a <= 0.0) mirror = reflected(N, V, roughness, min(max(fresnel.r, max(fresnel.g, fresnel.b)) * 12.0, 1.0), BLEND && material.extra.w == CLEAR);
    albedo      *= covered;
    vec3 above   = sky(N, -1.0), color;
    if (GRASS) color = (albedo + fresnel) * above * occlusion;  // too rough to reflect anything that one could make out
    else color = (albedo * (1.0 - metallic) * above + fresnel * mix(sky(R, roughness), mirror.rgb, mirror.a)) * occlusion;
    color       += through * (1.0 - fresnel);

    vec3 L = frame.toSun.xyz;
    color += shade(N, V, L, albedo, F0, metallic, alpha) * frame.sunColor.rgb * inBlock(vec3(sunVisibility(N, dot(N, L)))).x;
    if (scatter.w > 0.0 && frame.sunColor.r + frame.sunColor.g + frame.sunColor.b > 0.0) color += passed(N, V, L, albedo) * sunLeft(dot(N, L)) * frame.sunColor.rgb;

    for (int i = 0; i < int(frame.counts.x); ++i) {
        vec3 D = -lights[i].direction.xyz;
        color += shade(N, V, D, albedo, F0, metallic, alpha) * lights[i].color.rgb * lightVisibility(i, N, -D, dot(N, D));
        if (scatter.w > 0.0) color += passed(N, V, D, albedo) * lightLeft(i, -D, dot(N, D)) * lights[i].color.rgb;
    }

    uint  cell  = cellAt(depth);
    uint  count = cells[cell].count;
    vec3  arrives = vec3(0.0), seen = vec3(0.0);  // without shadows, and with them
    for (uint k = 0u; k < count; ++k) {
        int   i       = int(cells[cell].lights[k]);
        int   type    = int(lights[i].color.w + 0.5);
        vec3  toLight = lights[i].positionRange.xyz - vWorldPos;
        float dist    = length(toLight);
        float x       = dist / lights[i].positionRange.w;
        float window  = clamp(1.0 - x * x * x * x, 0.0, 1.0);  // reaches exactly zero at the range
        float falloff = window * window / (dist * dist + 1.0);
        vec3  dir     = toLight / max(dist, 1e-4);
        if (type == LIGHT_SPOT) falloff *= smoothstep(lights[i].direction.w, lights[i].params.x, dot(-dir, lights[i].direction.xyz));
        if (falloff > 0.0) {
            vec3 light = shade(N, V, dir, albedo, F0, metallic, alpha) * lights[i].color.rgb * falloff;
            arrives += light;
            seen    += light * lightVisibility(i, N, -toLight, dot(N, dir));
            if (scatter.w > 0.0) color += passed(N, V, dir, albedo) * lightLeft(i, -toLight, dot(N, dir)) * lights[i].color.rgb * falloff;
        }
    }

    vec3 part = inBlock(mix(seen / max(arrives, vec3(1e-6)), vec3(1.0), lessThan(arrives, vec3(1e-6))));
    return finish(color + arrives * part + glow);
}

void main() {
    int mode = int(material.params.x + 0.5);
    vec3 px = vec3(0.0), py = vec3(0.0);
    if (frame.counts.y > 0u) px = dFdx(vWorldPos) * exp2(frame.steady.y), py = dFdy(vWorldPos) * exp2(frame.steady.y);
    shadowAt = vWorldPos;
    if (!TERRAIN && !GRASS && material.pose == NO_POSE && material.skinOffset != 0u) {
        vec3 p = vObjectPos * material.scale;
        vec4 q = material.rotation;
        shadowAt = p + 2.0 * cross(q.xyz, cross(q.xyz, p) + q.w * p) + material.position;
    }
    if (GRASS) {
        // Some of the light from behind comes through the blades.
        vec3  V = normalize(toEye(vWorldPos));
        float through = pow(max(dot(-V, frame.toSun.xyz), 0.0), 3.0) * vUv.y * 0.5;
        // Those that are turned away would otherwise be black.
        vec3  N = normalize(vNormal);
        N       = normalize(N + V * max(0.3 - dot(N, V), 0.0));
        outColor = vec4(lit(N, vColor.rgb, 0.75, 0.0, mix(0.6, 1.0, vUv.y), true, vColor.rgb * frame.sunColor.rgb * through), 1.0);
        return;
    }
    if (TERRAIN) {
        uint t  = material.maps.x;
        vec3 at = vWorldPos - terrains[t].position.xyz;
        vec4 q  = terrains[t].rotation;
        Ground g = groundAt(t, vUv, rotate(vec4(-q.xyz, q.w), at));
        vec3   shine = vec3(0.0);
        if (frame.counts.y > 0u) cover(px, py, g.normal, g.color, g.roughness, g.metallic, g.occlusion, shine);
        outColor = vec4(lit(g.normal, g.color, g.roughness, g.metallic, g.occlusion, false, shine), 1.0);
        return;
    }
    if (mode == MODE_PLAIN) {
        outColor = vec4(lightOf(material.color.rgb, int(frame.screen.z + 0.5)), 1.0);
        return;
    }

    vec4 base = material.color * vColor * map(material.maps.x);
    vec3 N    = surfaceNormal();
    float pixel = max(length(dFdx(vWorldPos.xz)), length(dFdy(vWorldPos.xz)));
    vec3 mr   = map(material.maps.y).rgb;
    vec3 glow = material.emissive.rgb * map(material.emissiveMap & MAP_BITS).rgb;
    float occlusion = mix(1.0, map(material.maps.w & 0xffffu).r, material.extra.y);
    bool  clear = BLEND && material.extra.w == CLEAR;
    if (clear && material.emissive.w > 0.0 && !gl_FrontFacing) discard;  // only its near side
    if (material.clear.z > 0.0 && abs(vNormal.y) > 0.7 * length(vNormal)) N = withWaves(N, vWorldPos.xz, pixel, material.clear.z);
    if (CUTOUT && base.a < material.emissive.w) discard;
    if (mode == MODE_RAINBOW) base.rgb = toLinear(rainbow(vObjectPos));
    float opacity = material.extra.w > 0.5 && !clear ? base.a : 1.0;
    if (mode == MODE_UNLIT) {
        outColor = vec4(finish(base.rgb + glow), opacity);
        return;
    }

    glow += base.rgb * material.extra.z;
    float roughness = clamp(material.params.y * mr.g, 0.05, 1.0), metallic = clamp(material.params.z * mr.b, 0.0, 1.0);
    uint look = TERRAIN || GRASS ? 0u : material.maps.w >> 16u;
    if (look != 0u) {
        Look k = looks[look - 1u];
        if (k.pattern.x > 0.5) {
            // In metres, but as part of the object, so that it moves along with it.
            vec3  dx = dFdx(vWorldPos), dy = dFdy(vWorldPos), outside = normalize(vNormal) * (gl_FrontFacing ? 1.0 : -1.0);
            float some = patternAt(k, vObjectPos * material.scale + (clear ? 0.0 : material.clear.w), max(length(dx), length(dy)), outside.y);
            N          = raised(N, dx, dy, some * k.more.y);
            base.rgb   = mix(base.rgb, k.color.rgb, some);
            roughness  = mix(roughness, clamp(k.color.w, 0.05, 1.0), some);
            metallic   = mix(metallic, k.more.x, some);
        }
        scatter = vec4(k.scatter.rgb * k.more.w * (1.0 - metallic), k.more.w > 0.0 ? k.scatter.w : 0.0);
    }
    if (frame.counts.y > 0u && material.extra.w < 0.5) cover(px, py, N, base.rgb, roughness, metallic, occlusion, glow);
    if (clear) seeThrough(gl_FrontFacing ? N : -N, normalize(toEye(vWorldPos)), base.rgb, roughness);
    outColor = vec4(lit(N, base.rgb, roughness, metallic, occlusion, material.extra.w > 0.5, glow), opacity);
}
