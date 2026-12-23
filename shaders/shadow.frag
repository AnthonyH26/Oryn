#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"

// Only for materials with cut-outs: leaves holes in the shadow.
layout(location = 0) in vec2  vUv;
layout(location = 1) in float vAlpha;

layout(set = 1, binding = 0) uniform sampler2D baseColorMap;

void main() {
    if (texture(baseColorMap, vUv).a * pc.color.a * vAlpha < pc.emissive.w) discard;
}
