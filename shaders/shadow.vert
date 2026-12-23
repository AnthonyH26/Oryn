#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 2) in vec2 inUv;
layout(location = 4) in vec4 inColor;

layout(location = 0) out vec2  vUv;
layout(location = 1) out float vAlpha;

void main() {
    vUv    = inUv * pc.extra.x;
    vAlpha = inColor.a;
    int layer   = int(floor(pc.params.x + 0.5));
    mat4 toClip = layer < 0 ? frame.lightViewProj : frame.shadowViewProj[layer];
    gl_Position = toClip * pc.model * vec4(inPosition, 1.0);
}
