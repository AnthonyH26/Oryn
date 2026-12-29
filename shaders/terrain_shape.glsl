// For vertex shaders: puts the patches of a terrain at their heights.
#include "terrain.glsl"

float terrainHeight(uint t, vec2 at) { return texelFetch(textures[nonuniformEXT(terrains[t].maps.x)], ivec2(at), 0).r; }
vec3  terrainPlace(uint t, vec2 at, float height) {
    vec3 local = vec3((at.x - 0.5 * (terrains[t].scale.w - 1.0)) * terrains[t].position.w, height, (at.y - 0.5 * (terrains[t].scale.w - 1.0)) * terrains[t].position.w);
    return rotate(terrains[t].rotation, local * terrains[t].scale.xyz) + terrains[t].position.xyz;
}

// `corner` counts the squares of the patch. Towards the end of the distance of its level, every second corner moves to its neighbour, until the
// patch looks like one of the next level, which has squares of twice the size. At the edges, too, both have the same corners then.
vec3 terrainVertex(uint i, vec2 corner, out vec2 at) {
    uint  t    = instances[i].maps.x;
    vec4  part = instances[i].color;  // first sample, samples per square, distance
    float last = terrains[t].scale.w - 1.0;
    vec2  own  = min(part.xy + corner * part.z, vec2(last)), next = min(part.xy + floor(corner * 0.5) * 2.0 * part.z, vec2(last));
    float h    = terrainHeight(t, own);
    vec3  p    = terrainPlace(t, own, h);
    float k    = clamp((distance(p, frame.cameraPos.xyz) / part.w - 0.88) / 0.11, 0.0, 1.0);
    at = own;
    if (k <= 0.0 || own == next) return p;
    at = mix(own, next, k);
    return terrainPlace(t, at, mix(h, terrainHeight(t, next), k));
}
