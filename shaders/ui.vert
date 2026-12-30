#version 460
// The user interface of games: one rectangle per instance, over the finished picture. Must match UiQuad in GameUi.h.
struct Quad {
    vec4 rect;    // pixels
    vec4 uv;
    vec4 color;
    vec4 params;  // radius or sharpness, kind, texture slot, line width
    vec4 clip;    // pixels: nothing outside of this is drawn
};
layout(std430, set = 0, binding = 12) readonly buffer Quads { Quad quads[]; };
layout(push_constant) uniform Push { ivec2 window; } pc;

layout(location = 0) out vec2 uv;
layout(location = 1) out vec2 place;  // from the centre, in pixels
layout(location = 2) flat out vec2 halfSize;
layout(location = 3) flat out vec4 color;
layout(location = 4) flat out vec4 params;

void main() {
    const vec2 corners[6] = vec2[](vec2(0, 0), vec2(1, 0), vec2(1, 1), vec2(0, 0), vec2(1, 1), vec2(0, 1));
    const Quad q          = quads[gl_InstanceIndex];
    const vec2 c          = corners[gl_VertexIndex];
    const vec2 at         = clamp(q.rect.xy + c * q.rect.zw, q.clip.xy, q.clip.zw);
    const vec2 part       = (at - q.rect.xy) / max(q.rect.zw, vec2(1e-6));
    uv          = mix(q.uv.xy, q.uv.zw, part);
    halfSize    = q.rect.zw * 0.5;
    place       = (part - 0.5) * q.rect.zw;
    color       = q.color;
    params      = q.params;
    gl_Position = vec4(at / vec2(pc.window) * 2.0 - 1.0, 0.0, 1.0);
}
