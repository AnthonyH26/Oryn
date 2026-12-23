#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;
layout(location = 4) in vec4 inColor;

layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec3 vObjectPos;
layout(location = 3) out vec2 vUv;
layout(location = 4) out vec4 vTangent;
layout(location = 5) out vec4 vColor;

void main() {
    vec4 world = pc.model * vec4(inPosition, 1.0);
    vWorldPos  = world.xyz;
    vNormal    = mat3(transpose(inverse(pc.model))) * inNormal;
    vObjectPos = inPosition;
    vUv        = inUv * pc.extra.x;
    vTangent   = vec4(mat3(pc.model) * inTangent.xyz, inTangent.w);
    vColor     = inColor;
    gl_Position = frame.viewProj * world;
}
