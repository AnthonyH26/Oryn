// For vertex shaders: which instance is being drawn.
layout(std430, set = 0, binding = 4) readonly buffer Visible { uint visible[]; };

uint instanceIndex() { return pc.direct == 1u ? uint(gl_InstanceIndex) : visible[gl_InstanceIndex]; }

vec3 worldPosition(uint i, vec3 p) { return rotate(instances[i].rotation, p * instances[i].scale) + instances[i].position; }
