#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vColor;
layout(location = 2) flat in vec4 vLook;
layout(location = 3) flat in uint vTexture;
layout(location = 4) flat in float vSize;

layout(location = 0, index = 0) out vec4 outColor;  // multiplied with its opacity
layout(location = 0, index = 1) out vec4 outOver;   // how much of what is behind it is covered; a = how little pictures from before say about it, see steady.comp

layout(set = 0, binding = 18) uniform sampler2D sceneDepth;
layout(set = 1, binding = 0) uniform sampler2D textures[];

float hash(vec2 p) {
    vec3 q = fract(p.xyx * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}

void main() {
    float wide  = 2.0 / max(fwidth(vUv.x) + fwidth(vUv.y), 1e-4);  // in pixels, about
    vec3  color = vColor.rgb;
    float alpha = vColor.a;
    if (vTexture != 0u) {
        vec4 map = texture(textures[nonuniformEXT(vTexture)], vec2(vUv.x, -vUv.y) * 0.5 + 0.5);
        color *= map.rgb;
        alpha *= map.a;
    } else {
        float inside = 1.0 - dot(vUv, vUv);
        if (inside <= 0.0) discard;
        if (vLook.z > 0.0) {  // eaten away from the edges, more and more
            vec2  at    = vUv * 1.6 + vLook.w * 71.0;
            float rough = noise(at) * 0.6 + noise(at * 2.7 + vLook.x * 1.5) * 0.4;
            inside      = clamp(inside - vLook.z * rough * (0.75 + 0.5 * vLook.x), 0.0, 1.0);
        }
        alpha *= inside * inside * (3.0 - 2.0 * inside);
    }
    // Fades where it comes close to what is behind it, instead of being cut off there.
    if (frame.screen.y > 0.5) alpha *= clamp((distanceOf(texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r) - distanceOf(gl_FragCoord.z)) / (vSize * 0.6 + 0.02), 0.0, 1.0);
    if (alpha < 0.002) discard;  // mixing it in would cost as much as if it could be seen
    color = max(color, vec3(0.0));
    float seen = clamp(alpha, 0.0, 1.0);
    if (vLook.y > 0.5) outColor = vec4(color * pow(alpha, 1.5) * 2.0, 0.0);  // shining: adds up where it is dense
    else outColor = vec4(color * alpha, alpha);
    outOver = vec4(outColor.aaa, seen * mix(1.0, 0.25, smoothstep(4.0, 40.0, wide)));
}
