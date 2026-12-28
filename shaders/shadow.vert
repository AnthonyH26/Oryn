#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"
#include "vertex.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 2) in vec2 inUv;
layout(location = 4) in vec4 inColor;

layout(location = 0) out vec2  vUv;
layout(location = 1) out float vAlpha;
layout(location = 2) flat out uint vInstance;

void main() {
    uint i    = instanceIndex();
    vInstance = i;
    vUv       = inUv * instances[i].extra.x;
    vAlpha    = inColor.a;
    vec3 position = inPosition, normal = vec3(0, 1, 0);
    vec4 tangent  = vec4(0);
    applyPose(i, position, normal, tangent);
    vec4 world = vec4(worldPosition(i, position), 1.0);
    if (pc.view < 0) gl_Position = frame.sunViewProj[-1 - pc.view] * world;
    else gl_Position = frame.shadowViewProj[pc.view] * world;
}
