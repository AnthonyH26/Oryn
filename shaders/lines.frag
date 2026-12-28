#version 460
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"
#include "tone.glsl"
layout(location = 0) flat in vec4 color;
layout(location = 0) out vec4 result;

void main() { result = vec4(lightOf(color.rgb, int(frame.screen.z + 0.5)), pc.direct == 1u ? color.a * 0.22 : color.a); }  // direct: the part behind something
