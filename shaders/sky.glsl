// Light from a picture of the whole sky. Needs frame.glsl.
layout(set = 0, binding = 19) uniform samplerCube skyLights;  // the rougher, the smaller the level

// The picture can be turned around the vertical axis.
vec3 toSky(vec3 d) { return vec3(d.x * frame.skyMap.x - d.z * frame.skyMap.y, d.y, d.x * frame.skyMap.y + d.z * frame.skyMap.x); }
vec2 skyPlace(vec3 d) { return vec2(atan(d.z, d.x) / 6.28318530718 + 0.5, acos(clamp(d.y, -1.0, 1.0)) / 3.14159265359); }

// What arrives at a surface from everywhere, worked out in SkyMap.cpp.
vec3 skyDiffuse(vec3 d) {
    d = toSky(d);
    vec3 c = frame.skyShape[0].rgb + frame.skyShape[1].rgb * d.y + frame.skyShape[2].rgb * d.z + frame.skyShape[3].rgb * d.x + frame.skyShape[4].rgb * d.x * d.y +
             frame.skyShape[5].rgb * d.y * d.z + frame.skyShape[6].rgb * (3.0 * d.z * d.z - 1.0) + frame.skyShape[7].rgb * d.x * d.z + frame.skyShape[8].rgb * (d.x * d.x - d.y * d.y);
    return max(c, vec3(0.0));
}
vec3 skyReflection(vec3 d, float roughness) { return textureLod(skyLights, toSky(d), roughness * frame.skyMap.w).rgb; }
