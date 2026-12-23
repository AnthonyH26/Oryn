// For vertex shaders: which instance is being drawn.
layout(std430, set = 0, binding = 4) readonly buffer Visible { uint visible[]; };

uint instanceIndex() { return pc.direct == 1u ? uint(gl_InstanceIndex) : visible[gl_InstanceIndex]; }

vec3 worldPosition(uint i, vec3 p) { return rotate(instances[i].rotation, p * instances[i].scale) + instances[i].position; }

// ---- Models that move: joints and morph targets. Must match Mesh.h and AnimationPose. ----
struct SkinVertex {
    vec3  position;
    uint  joints01;
    vec3  normal;
    uint  joints23;
    vec4  tangent;
    uvec2 weights;
    uint  firstMorph, morphCount;
};
struct MorphDelta {
    vec3  position;
    uint  target;
    vec3  normal;
    float pad;
};
// For each model: the index of the morph weights in the first component, then 3 rows of a matrix for each joint, then the
// morph weights.
layout(std430, set = 0, binding = 9) readonly buffer Palettes { vec4 palettes[]; };
layout(std430, set = 0, binding = 10) readonly buffer Skins { SkinVertex skins[]; };
layout(std430, set = 0, binding = 11) readonly buffer Morphs { MorphDelta morphs[]; };

void applyPose(uint i, inout vec3 position, inout vec3 normal, inout vec4 tangent) {
    uint pose = instances[i].pose;
    if (pose == NO_POSE) return;
    SkinVertex v = skins[uint(gl_VertexIndex) + instances[i].skinOffset];
    vec3 p = v.position, n = v.normal;
    if (v.morphCount > 0u) {
        uint first = pose + floatBitsToUint(palettes[pose].x);
        for (uint m = v.firstMorph; m < v.firstMorph + v.morphCount; ++m) {
            float w = palettes[first + morphs[m].target / 4u][morphs[m].target % 4u];
            p += morphs[m].position * w;
            n += morphs[m].normal * w;
        }
    }
    uvec4 joints  = uvec4(v.joints01 & 0xffffu, v.joints01 >> 16, v.joints23 & 0xffffu, v.joints23 >> 16);
    vec4  weights = vec4(unpackUnorm2x16(v.weights.x), unpackUnorm2x16(v.weights.y));
    weights /= weights.x + weights.y + weights.z + weights.w;
    vec4 r0 = vec4(0), r1 = vec4(0), r2 = vec4(0);
    for (int k = 0; k < 4; ++k) {
        if (weights[k] == 0.0) continue;
        uint at = pose + 1u + joints[k] * 3u;
        r0 += palettes[at] * weights[k];
        r1 += palettes[at + 1u] * weights[k];
        r2 += palettes[at + 2u] * weights[k];
    }
    position = vec3(dot(r0, vec4(p, 1)), dot(r1, vec4(p, 1)), dot(r2, vec4(p, 1)));
    // The cofactor matrix is the inverse transpose up to a factor.
    float mirror = dot(r0.xyz, cross(r1.xyz, r2.xyz)) < 0.0 ? -1.0 : 1.0;
    n = mirror * vec3(dot(cross(r1.xyz, r2.xyz), n), dot(cross(r2.xyz, r0.xyz), n), dot(cross(r0.xyz, r1.xyz), n));
    normal = dot(n, n) > 0.0 ? normalize(n) : vec3(0, 1, 0);
    if (v.tangent.w != 0.0) {
        vec3 t = vec3(dot(r0.xyz, v.tangent.xyz), dot(r1.xyz, v.tangent.xyz), dot(r2.xyz, v.tangent.xyz));
        tangent = vec4(dot(t, t) > 0.0 ? normalize(t) : t, v.tangent.w * mirror);
    }
}
