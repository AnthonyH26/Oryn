#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "frame.glsl"
#include "vertex.glsl"

layout(set = 1, binding = 0) uniform sampler2D textures[];
layout(constant_id = 1) const bool TERRAIN = false;
#include "terrain_shape.glsl"
#include "wind.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;
layout(location = 4) in vec4 inColor;

invariant gl_Position;  // the same depth in each pass that uses this shader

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
    if (TERRAIN) {
        vec2 at;
        vWorldPos  = terrainVertex(i, inPosition.xz, at);
        vNormal    = vec3(0, 1, 0);
        vObjectPos = vec3(0);
        vUv        = at;
        vTangent   = vec4(0);
        vColor     = vec4(1);
        gl_Position = frame.viewProj * vec4(vWorldPos, 1.0);
        gl_ClipDistance[0] = dot(frame.clipPlane, vec4(vWorldPos, 1.0));
        return;
    }
    vec3 position = inPosition, normal = inNormal;
    vec4 tangent  = inTangent;
    applyPose(i, position, normal, tangent);
    vWorldPos  = worldPosition(i, position);
    if (instances[i].pose == NO_POSE && instances[i].skinOffset != 0u) {  // metres that the top moves for each m/s, and 1 / the height in the units of the mesh
        vec2  plant = unpackHalf2x16(instances[i].skinOffset);
        float up    = clamp(position.y * plant.y + 0.5, 0.0, 1.0);
        vWorldPos += windAt(instances[i].position, 0.0) * plant.x * up * up;
        vWorldPos += windAt(vWorldPos * 3.0, 2.0) * plant.x * 0.12 * up * clamp(length(position.xz) * plant.y * 4.0, 0.0, 1.0);  // leaves
    }
    vNormal    = rotate(instances[i].rotation, normal / instances[i].scale);
    vObjectPos = inPosition;
    vUv        = inUv * instances[i].extra.x;
    vTangent   = vec4(rotate(instances[i].rotation, tangent.xyz * instances[i].scale), tangent.w);
    vColor     = inColor;
    gl_Position = frame.viewProj * vec4(vWorldPos, 1.0);
    gl_ClipDistance[0] = dot(frame.clipPlane, vec4(vWorldPos, 1.0));
}
