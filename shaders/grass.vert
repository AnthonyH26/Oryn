#version 450
#extension GL_GOOGLE_include_directive : require
// Grass: several blades for each tuft, made here from nothing. Must match GpuPlants.h.
#include "frame.glsl"
#include "wind.glsl"

struct Tuft {
    vec3 position;
    uint look;
};
layout(std430, set = 0, binding = 22) readonly buffer Tufts { Tuft tufts[]; };

layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec3 vObjectPos;
layout(location = 3) out vec2 vUv;
layout(location = 4) out vec4 vTangent;
layout(location = 5) out vec4 vColor;
layout(location = 6) flat out uint vInstance;

const uint BLADES = 5u;

float hash(uint x) {
    x = (x ^ (x >> 15)) * 0x2c1b3c6du;
    x = (x ^ (x >> 12)) * 0x297a2d39u;
    return float((x ^ (x >> 15)) >> 8) / 16777216.0;
}

void main() {
    // pc: view = the instance with the settings, instanceCount = all tufts of the cell, viewCount = corners of a blade, commandCount = the first tuft
    uint i    = uint(pc.view);
    Tuft tuft = tufts[gl_InstanceIndex];
    vec4 look = unpackUnorm4x8(tuft.look);
    uint both = tuft.look >> 24;
    float size = float(both & 15u) / 7.5, tint = float(both >> 4) / 15.0;
    uint  seed = uint(gl_InstanceIndex) * 8u + uint(gl_VertexIndex) / pc.viewCount;
    uint  corner = uint(gl_VertexIndex) % pc.viewCount;

    float reach = instances[i].params.w, away = distance(tuft.position, frame.cameraPos.xyz);
    // Farther away there are fewer and wider ones, and in the end none. The last tufts of a cell vanish first.
    float keep = mix(1.0, 0.3, clamp(away / reach, 0.0, 1.0)), rank = float(uint(gl_InstanceIndex) - pc.commandCount) / float(max(pc.instanceCount, 1u));
    float left = clamp((keep - rank) * 8.0, 0.0, 1.0) * clamp((1.0 - away / reach) * 5.0, 0.0, 1.0);
    // Those beside the picture or behind the camera are no work either.
    vec4  middle = frame.viewProj * vec4(tuft.position, 1.0);
    float around = 1.0 + 3.0 * instances[i].scale.y;
    vec2  beside = abs(middle.xy) - vec2(abs(middle.w)) - around * (1.0 + abs(frame.lens.xy));
    if (max(beside.x, beside.y) > 0.0 || middle.w < -around) left = 0.0;
    if (left <= 0.0) { gl_Position = vec4(0.0, 0.0, -1.0, 1.0); gl_ClipDistance[0] = 1.0; vInstance = i; vWorldPos = vNormal = vObjectPos = vec3(0); vUv = vec2(0); vTangent = vColor = vec4(0); return; }

    float a      = look.z * 6.2831853 + float(seed & 7u) * 2.4 + hash(seed) * 0.9;
    vec3  out_   = vec3(cos(a), 0.0, sin(a)), side = vec3(-out_.z, 0.0, out_.x);
    float height = instances[i].scale.y * size * (0.55 + 0.45 * hash(seed + 77u)) * left;
    float width  = (0.006 + 0.012 * instances[i].scale.y) * (0.8 + 0.5 * hash(seed + 31u)) * (1.0 + away * 0.07) / sqrt(keep);
    // Up to two steps and a tip; those far away are single triangles.
    float s, x;
    if (pc.viewCount == 5u) {
        const float S[5] = float[](0.0, 0.0, 0.55, 0.55, 1.0), X[5] = float[](-1.0, 1.0, -0.8, 0.8, 0.0);  // three triangles, see Renderer.cpp
        s = S[corner], x = X[corner];
    } else {
        s = corner == 2u ? 1.0 : 0.0, x = corner == 2u ? 0.0 : corner == 0u ? -1.0 : 1.0;
    }
    vec2  slope  = look.xy * 2.0 - 1.0;
    vec3  ground = vec3(slope.x, sqrt(max(1.0 - dot(slope, slope), 0.05)), slope.y);
    vec3  root   = tuft.position + out_ * (0.02 + 0.2 * hash(seed + 13u)) * min(0.6 + instances[i].scale.y, 2.0);
    root.y -= dot(root.xz - tuft.position.xz, ground.xz) / ground.y + 0.02;
    float lean   = height * (0.15 + 0.35 * hash(seed + 5u));
    vec3  wind   = windAt(tuft.position, hash(seed + 3u)) * instances[i].params.y * 0.075 * height;
    wind         = wind * min(1.0, 0.9 * height / max(length(wind), 1e-4));
    vec3  bend   = out_ * lean + wind;
    vec3  p      = root + vec3(0.0, height * s, 0.0) + bend * s * s;
    p.y -= dot(bend, bend) * s * s * 0.45 / max(height, 1e-3);
    p += side * width * x;

    vWorldPos   = p;
    vNormal     = normalize(ground + out_ * 0.25 + side * x * 0.35);
    vObjectPos  = vec3(0.0);
    vUv         = vec2(x, s);
    vTangent    = vec4(0.0);
    vColor      = vec4(mix(instances[i].color.rgb, instances[i].emissive.rgb, s) * (0.8 + 0.4 * tint) * mix(0.8, 1.05, s), 1.0);
    vInstance   = i;
    gl_Position = frame.viewProj * vec4(p, 1.0);
    gl_ClipDistance[0] = dot(frame.clipPlane, vec4(p, 1.0));
}
