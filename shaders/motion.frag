#version 450
layout(location = 0) in vec4 now;
layout(location = 1) in vec4 before;
layout(location = 0) out vec2 way;  // back to where it was, in parts of the picture

void main() { way = before.w > 0.0 ? (before.xy / before.w - now.xy / now.w) * 0.5 : vec2(4.0); }
