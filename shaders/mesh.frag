#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec3 vObjectPos;
layout(location = 3) in vec2 vUv;
layout(location = 4) in vec4 vTangent;  // w = 0 if unknown
layout(location = 5) in vec4 vColor;

layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 1) uniform sampler2DShadow shadowMap;
layout(set = 0, binding = 2) uniform sampler2DArrayShadow lightShadowMaps;

// White, or a flat normal, where the material has no texture.
layout(set = 1, binding = 0) uniform sampler2D baseColorMap;
layout(set = 1, binding = 1) uniform sampler2D metallicRoughnessMap;
layout(set = 1, binding = 2) uniform sampler2D normalMap;
layout(set = 1, binding = 3) uniform sampler2D occlusionMap;
layout(set = 1, binding = 4) uniform sampler2D emissiveMap;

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

// The swapchain is UNORM (so ImGui colours are correct); we do gamma ourselves.
vec3 toLinear(vec3 c) { return pow(c, vec3(2.2)); }
vec3 toSrgb(vec3 c)   { return pow(c, vec3(1.0 / 2.2)); }

// Soft sky-to-ground gradient, used as ambient light and in reflections.
vec3 sky(vec3 dir) {
    return mix(vec3(0.20, 0.18, 0.16), vec3(0.50, 0.58, 0.72), dir.y * 0.5 + 0.5) * 0.45 * frame.params.x;
}

// Fraction of sunlight that reaches the surface (1 = fully lit), with 3x3 filtering.
float sunVisibility(vec3 N, float NdotL) {
    if (frame.toSun.w < 0.5 || NdotL <= 0.0) return 1.0;
    // Look up slightly off the surface, more at grazing angles, to avoid self-shadowing.
    vec3 offset = N * frame.params.z * (1.0 + 2.0 * (1.0 - NdotL));
    vec4 clip   = frame.lightViewProj * vec4(vWorldPos + offset, 1.0);
    vec2 uv     = clip.xy * 0.5 + 0.5;
    if (clip.z > 1.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return 1.0;
    vec2  texel = 1.0 / vec2(textureSize(shadowMap, 0));
    float sum   = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) sum += texture(shadowMap, vec3(uv + vec2(x, y) * texel, clip.z));
    }
    return sum / 9.0;
}

// The same for the lights of the scene. `fromLight` points from the light to the surface.
float lightVisibility(int i, vec3 N, vec3 fromLight, float NdotL) {
    int layer = int(floor(frame.lights[i].params.y + 0.5));
    if (layer < 0 || NdotL <= 0.0) return 1.0;
    int   type  = int(frame.lights[i].color.w + 0.5);
    float texel = frame.lights[i].params.z;
    if (type != LIGHT_DIRECTIONAL) texel *= length(fromLight);
    if (type == LIGHT_POINT) {  // six layers: +X -X +Y -Y +Z -Z
        vec3 a = abs(fromLight);
        if (a.x >= a.y && a.x >= a.z) layer += fromLight.x > 0.0 ? 0 : 1;
        else if (a.y >= a.z) layer += fromLight.y > 0.0 ? 2 : 3;
        else layer += fromLight.z > 0.0 ? 4 : 5;
    }
    vec4 clip = frame.shadowViewProj[layer] * vec4(vWorldPos + N * texel * (1.0 + 2.0 * (1.0 - NdotL)), 1.0);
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

vec3 finish(vec3 color) {
    float seen = exp(-frame.fog.w * length(frame.cameraPos.xyz - vWorldPos));
    return toSrgb(mix(frame.fog.rgb, color, seen) * frame.params.w);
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
    if (pc.params.w == 0.0) return N;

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
    vec3 n = texture(normalMap, vUv).xyz * 2.0 - 1.0;
    n.xy *= pc.params.w;
    return normalize(T * n.x + B * n.y + N * max(n.z, 1e-3));
}

void main() {
    int mode = int(pc.params.x + 0.5);
    if (mode == MODE_PLAIN) {
        outColor = vec4(pc.color.rgb, 1.0);
        return;
    }

    vec4 base = pc.color * vColor * texture(baseColorMap, vUv);
    vec3 N    = surfaceNormal();
    vec3 mr   = texture(metallicRoughnessMap, vUv).rgb;
    vec3 glow = pc.emissive.rgb * texture(emissiveMap, vUv).rgb;
    float occlusion = mix(1.0, texture(occlusionMap, vUv).r, pc.extra.y);
    if (base.a < pc.emissive.w) discard;
    if (mode == MODE_RAINBOW) base.rgb = toLinear(rainbow(vObjectPos));
    float opacity = pc.extra.w > 0.5 ? base.a : 1.0;
    if (mode == MODE_UNLIT) {
        outColor = vec4(finish(base.rgb + glow), opacity);
        return;
    }

    vec3  albedo    = base.rgb;
    float roughness = clamp(pc.params.y * mr.g, 0.05, 1.0);
    float metallic  = clamp(pc.params.z * mr.b, 0.0, 1.0);
    vec3  F0        = mix(vec3(0.04), albedo, metallic);
    float alpha     = roughness * roughness;

    if (!gl_FrontFacing) N = -N;  // two-sided (planes seen from below)
    vec3 V = normalize(frame.cameraPos.xyz - vWorldPos);

    // Ambient: diffuse sky light plus a cheap reflection of the same sky.
    vec3 fresnel = F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(1.0 - max(dot(N, V), 0.0), 5.0);
    vec3 R       = mix(reflect(-V, N), N, roughness);
    vec3 color   = (albedo * (1.0 - metallic) * sky(N) + fresnel * sky(R)) * occlusion;

    vec3 L = frame.toSun.xyz;
    color += shade(N, V, L, albedo, F0, metallic, alpha) * frame.sunColor.rgb * sunVisibility(N, dot(N, L));

    int count = int(frame.params.y + 0.5);
    for (int i = 0; i < count; ++i) {
        int type = int(frame.lights[i].color.w + 0.5);
        if (type == LIGHT_DIRECTIONAL) {
            vec3 D = -frame.lights[i].direction.xyz;
            color += shade(N, V, D, albedo, F0, metallic, alpha) * frame.lights[i].color.rgb * lightVisibility(i, N, -D, dot(N, D));
            continue;
        }
        vec3  toLight = frame.lights[i].positionRange.xyz - vWorldPos;
        float dist    = length(toLight);
        float x       = dist / frame.lights[i].positionRange.w;
        float window  = clamp(1.0 - x * x * x * x, 0.0, 1.0);  // reaches exactly zero at the range
        float falloff = window * window / (dist * dist + 1.0);
        vec3  dir     = toLight / max(dist, 1e-4);
        if (type == LIGHT_SPOT) falloff *= smoothstep(frame.lights[i].direction.w, frame.lights[i].params.x, dot(-dir, frame.lights[i].direction.xyz));
        if (falloff > 0.0) {
            color += shade(N, V, dir, albedo, F0, metallic, alpha) * frame.lights[i].color.rgb * falloff * lightVisibility(i, N, -toLight, dot(N, dir));
        }
    }

    color += albedo * pc.extra.z + glow;
    outColor = vec4(finish(color), opacity);
}
