#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec3 vObjectPos;

layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 1) uniform sampler2DShadow shadowMap;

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

void main() {
    int mode = int(pc.params.x + 0.5);
    if (mode == 2) {
        outColor = vec4(pc.color.rgb, 1.0);
        return;
    }

    vec3  albedo    = toLinear(mode == 1 ? rainbow(vObjectPos) : pc.color.rgb);
    float roughness = clamp(pc.params.y, 0.05, 1.0);
    float metallic  = pc.params.z;
    vec3  F0        = mix(vec3(0.04), albedo, metallic);
    float alpha     = roughness * roughness;

    vec3 N = normalize(vNormal);
    if (!gl_FrontFacing) N = -N;  // two-sided (planes seen from below)
    vec3 V = normalize(frame.cameraPos.xyz - vWorldPos);

    // Ambient: diffuse sky light plus a cheap reflection of the same sky.
    vec3 fresnel = F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(1.0 - max(dot(N, V), 0.0), 5.0);
    vec3 R       = mix(reflect(-V, N), N, roughness);
    vec3 color   = albedo * (1.0 - metallic) * sky(N) + fresnel * sky(R);

    vec3 L = frame.toSun.xyz;
    color += shade(N, V, L, albedo, F0, metallic, alpha) * frame.sunColor.rgb * sunVisibility(N, dot(N, L));

    int count = int(frame.params.y + 0.5);
    for (int i = 0; i < count; ++i) {
        vec3  toLight = frame.lights[i].positionRange.xyz - vWorldPos;
        float dist    = length(toLight);
        float x       = dist / frame.lights[i].positionRange.w;
        float window  = clamp(1.0 - x * x * x * x, 0.0, 1.0);  // reaches exactly zero at the range
        float falloff = window * window / (dist * dist + 1.0);
        if (falloff > 0.0) {
            color += shade(N, V, toLight / max(dist, 1e-4), albedo, F0, metallic, alpha) * frame.lights[i].color.rgb * falloff;
        }
    }

    color += albedo * pc.params.w;
    outColor = vec4(toSrgb(color), 1.0);
}
