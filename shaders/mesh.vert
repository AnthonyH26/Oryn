#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"
#include "vertex.glsl"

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
layout(location = 6) flat out uint vInstance;

void main() {
    uint i     = instanceIndex();
    vInstance  = i;
    vec3 position = inPosition, normal = inNormal;
    vec4 tangent  = inTangent;
    applyPose(i, position, normal, tangent);
    vWorldPos  = worldPosition(i, position);
    vNormal    = rotate(instances[i].rotation, normal / instances[i].scale);
    vObjectPos = inPosition;
    vUv        = inUv * instances[i].extra.x;
    vTangent   = vec4(rotate(instances[i].rotation, tangent.xyz * instances[i].scale), tangent.w);
    vColor     = inColor;
    gl_Position = frame.viewProj * vec4(vWorldPos, 1.0);
}
