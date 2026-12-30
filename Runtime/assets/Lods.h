#pragma once

#include "render/Mesh.h"

// Makes simpler versions of a mesh for drawing it from further away, and orders its triangles so that the GPU transforms
// fewer vertices. Small meshes get none. Also finds out what is closed. Runs on all cores.
void buildLods(MeshData& mesh);
