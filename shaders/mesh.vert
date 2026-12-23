#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;

layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec3 vObjectPos;

void main() {
    vec4 world = pc.model * vec4(inPosition, 1.0);
    vWorldPos  = world.xyz;
    vNormal    = mat3(transpose(inverse(pc.model))) * inNormal;
    vObjectPos = inPosition;
    gl_Position = frame.viewProj * world;
}
