#version 460
#extension GL_GOOGLE_include_directive : require
// Lines in the world, such as collision shapes: a thin rectangle on the screen for each instance. Must match DebugLine.h.
#include "frame.glsl"

layout(location = 0) in vec3 from;
layout(location = 1) in vec4 colorIn;
layout(location = 2) in vec3 to;
layout(location = 3) in float width;

layout(location = 0) flat out vec4 color;

void main() {
    // A little nearer than the surfaces that they lie on.
    vec4 a = frame.viewProj * vec4(mix(from, frame.cameraPos.xyz, 0.002), 1.0);
    vec4 b = frame.viewProj * vec4(mix(to, frame.cameraPos.xyz, 0.002), 1.0);
    color  = colorIn;
    // Only the part in front of the camera.
    const float near = 1e-3;
    if (a.w < near && b.w < near) {
        gl_Position = vec4(0.0, 0.0, -1.0, 1.0);
        return;
    }
    if (a.w < near) a = mix(a, b, (near - a.w) / (b.w - a.w));
    if (b.w < near) b = mix(b, a, (near - b.w) / (a.w - b.w));

    const vec2 size   = frame.clusters.xy;
    const vec2 p      = a.xy / a.w * size, q = b.xy / b.w * size;  // in half pixels
    const vec2 along  = distance(p, q) > 1e-3 ? normalize(q - p) : vec2(1.0, 0.0);
    const vec2 across = vec2(-along.y, along.x) * width;
    const vec2 corners[6] = vec2[](vec2(0, -1), vec2(1, -1), vec2(1, 1), vec2(0, -1), vec2(1, 1), vec2(0, 1));
    const vec2 c      = corners[gl_VertexIndex];
    const vec4 at     = c.x < 0.5 ? a : b;
    gl_Position       = at + vec4(across * c.y / size * at.w, 0.0, 0.0);
}
