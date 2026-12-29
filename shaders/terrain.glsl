// The ground of terrains. Must match GpuTerrains.h. Needs the array `textures`.
const int TERRAIN_LAYERS = 8;
struct TerrainLayer {
    vec4  color;   // linear; w = repetitions per metre
    vec4  params;  // roughness, metallic, whether it has a normal map, variation
    uvec4 maps;    // colour, normal, metallic/roughness
};
struct TerrainGround {
    vec4  rotation, position;  // w = metres between two samples
    vec4  scale;               // w = samples along a side
    uint  layers, painted, pad0, pad1;
    uvec4 maps;                // heights, slopes, layers 1 to 4, layers 5 to 8
    TerrainLayer layer[TERRAIN_LAYERS];
};
layout(std430, set = 0, binding = 21) readonly buffer Terrains { TerrainGround terrains[]; };
