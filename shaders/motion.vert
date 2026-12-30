#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"
#include "vertex.glsl"

// Where something that moves was in the last picture. Each has two instances: as it is now, and as it was.
layout(location = 0) in vec3 inPosition;
layout(location = 0) out vec4 now;
layout(location = 1) out vec4 before;

vec4 place(uint i, mat4 camera) {
    vec3 position = inPosition, normal = vec3(0, 1, 0);
    vec4 tangent  = vec4(0);
    applyPose(i, position, normal, tangent);
    return camera * vec4(worldPosition(i, position), 1.0);
}

void main() {
    uint i      = uint(gl_InstanceIndex);
    now         = place(i, frame.stillViewProj);
    before      = place(i + 1u, frame.lastStillViewProj);
    gl_Position = place(i, frame.viewProj);
}
