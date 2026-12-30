#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "frame.glsl"
#include "tone.glsl"
#include "sky.glsl"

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

layout(std430, set = 0, binding = 6) readonly buffer Cells { Cell cells[]; };
layout(std430, set = 0, binding = 26) readonly buffer DecalCells { DecalCell decalCells[]; };

// All textures. The first is white and the second a flat normal, for materials without one.
layout(set = 1, binding = 0) uniform sampler2D textures[];

// Without cut-outs, the GPU can skip hidden pixels before running this shader.
layout(constant_id = 0) const bool CUTOUT = false;
layout(constant_id = 1) const bool TERRAIN = false;
layout(constant_id = 2) const bool GRASS = false;

vec3 shadowAt;  // where this place is in the shadow maps: plants stand still there
#include "terrain_surface.glsl"

#define material instances[vInstance]
vec4 map(uint index) { return texture(textures[nonuniformEXT(index)], vUv); }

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

// Fraction of sunlight that reaches the surface (1 = fully lit), with 3x3 filtering.
float sunVisibility(vec3 N, float NdotL) {
    if (frame.toSun.w < 0.5 || NdotL <= 0.0) return 1.0;
    vec2  texel = 1.0 / vec2(textureSize(shadowMap, 0).xy);
    float seen = 0.0, left = 1.0;
    // The first map that contains the place, and near its edge a mixture with the next one.
    for (int i = 0; i < int(frame.params.z) && left > 0.0; ++i) {
        // Look up slightly off the surface, more at grazing angles, to avoid self-shadowing.
        vec3  p      = (frame.sunViewProj[i] * vec4(shadowAt + N * frame.sunTexels[i] * (1.0 + 2.0 * (1.0 - NdotL)), 1.0)).xyz;
        float inside = clamp((0.99 - max(max(abs(p.x), abs(p.y)), p.z)) * 12.0, 0.0, 1.0);  // also not behind it
        if (inside <= 0.0) continue;
        float sum = 0.0;
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) sum += textureGrad(shadowMap, vec4(p.xy * 0.5 + 0.5 + vec2(x, y) * texel, float(i), p.z), vec2(0.0), vec2(0.0));
        }
        seen += min(inside, left) * sum / 9.0;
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
    vec2  size = 1.0 / vec2(textureSize(lightShadowMaps, 0).xy);
    float sum  = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) sum += texture(lightShadowMaps, vec4(uv + vec2(x, y) * size, float(layer), p.z));
    }
    return sum / 9.0;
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
    float seen = exp(-frame.fog.w * length(frame.cameraPos.xyz - vWorldPos));
    return min(mix(frame.fog.rgb, color, seen) * frame.params.w, vec3(60000.0));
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
vec3 lit(vec3 N, vec3 albedo, float roughness, float metallic, float occlusion, bool transparent, vec3 glow) {
    vec3  F0        = mix(vec3(0.04), albedo, metallic);
    float alpha     = roughness * roughness;

    if (!GRASS && !gl_FrontFacing) N = -N;  // two-sided (planes seen from below)
    vec3  V     = normalize(frame.cameraPos.xyz - vWorldPos);
    float depth = dot(vWorldPos - frame.cameraPos.xyz, frame.cameraForward.xyz);
    if (!transparent) occlusion *= openSky(depth);  // what is transparent isn't in that picture

    // Ambient: diffuse sky light plus a cheap reflection of the same sky.
    vec3 fresnel = F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(1.0 - max(dot(N, V), 0.0), 5.0);
    vec3 R       = mix(reflect(-V, N), N, roughness);
    vec3 color   = (albedo * (1.0 - metallic) * sky(N, -1.0) + fresnel * sky(R, roughness)) * occlusion;

    vec3 L = frame.toSun.xyz;
    color += shade(N, V, L, albedo, F0, metallic, alpha) * frame.sunColor.rgb * sunVisibility(N, dot(N, L));

    for (int i = 0; i < int(frame.counts.x); ++i) {
        vec3 D = -lights[i].direction.xyz;
        color += shade(N, V, D, albedo, F0, metallic, alpha) * lights[i].color.rgb * lightVisibility(i, N, -D, dot(N, D));
    }

    uint  cell  = cellAt(depth);
    uint  count = cells[cell].count;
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
            color += shade(N, V, dir, albedo, F0, metallic, alpha) * lights[i].color.rgb * falloff * lightVisibility(i, N, -toLight, dot(N, dir));
        }
    }

    return finish(color + glow);
}

void main() {
    int mode = int(material.params.x + 0.5);
    vec3 px = vec3(0.0), py = vec3(0.0);
    if (frame.counts.y > 0u) px = dFdx(vWorldPos), py = dFdy(vWorldPos);
    shadowAt = vWorldPos;
    if (!TERRAIN && !GRASS && material.pose == NO_POSE && material.skinOffset != 0u) {
        vec3 p = vObjectPos * material.scale;
        vec4 q = material.rotation;
        shadowAt = p + 2.0 * cross(q.xyz, cross(q.xyz, p) + q.w * p) + material.position;
    }
    if (GRASS) {
        // Some of the light from behind comes through the blades.
        vec3  V = normalize(frame.cameraPos.xyz - vWorldPos);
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
    vec3 mr   = map(material.maps.y).rgb;
    vec3 glow = material.emissive.rgb * map(material.emissiveMap & ~MOVING).rgb;
    float occlusion = mix(1.0, map(material.maps.w).r, material.extra.y);
    if (CUTOUT && base.a < material.emissive.w) discard;
    if (mode == MODE_RAINBOW) base.rgb = toLinear(rainbow(vObjectPos));
    float opacity = material.extra.w > 0.5 ? base.a : 1.0;
    if (mode == MODE_UNLIT) {
        outColor = vec4(finish(base.rgb + glow), opacity);
        return;
    }

    glow += base.rgb * material.extra.z;
    float roughness = clamp(material.params.y * mr.g, 0.05, 1.0), metallic = clamp(material.params.z * mr.b, 0.0, 1.0);
    if (frame.counts.y > 0u && material.extra.w < 0.5) cover(px, py, N, base.rgb, roughness, metallic, occlusion, glow);
    outColor = vec4(lit(N, base.rgb, roughness, metallic, occlusion, material.extra.w > 0.5, glow), opacity);
}
