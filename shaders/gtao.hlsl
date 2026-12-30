// Ambient occlusion for each pixel by XeGTAO of Intel. One file for its passes: PASS is 0 for depths at several sizes, 1 for the search, 2 for smoothing, 3 for what mesh.frag reads. 4 comes before
// all others if only every fourth pixel is worked out.
#define VA_SATURATE saturate
#if PASS == 0
#define XE_GTAO_USE_HALF_FLOAT_PRECISION 0  // it writes into pictures, which have to be declared like the numbers
#endif
#define XE_GTAO_GENERATE_NORMALS_INPLACE
#include "XeGTAO.h"
#include "XeGTAO.hlsli"

[[vk::push_constant]] ConstantBuffer<GTAOConstants> consts;
[[vk::binding(0)]] Texture2D<float> depths;     // of the projection; for passes 1 and 3 the first result of pass 0
[[vk::binding(1)]] Texture2D<uint>  term;
[[vk::binding(2)]] Texture2D<lpfloat> edges;
[[vk::binding(3)]] SamplerState nearest;

[[vk::constant_id(0)]] const int SLICES = 3;  // directions

#if PASS == 0
[[vk::binding(4)]] [[vk::image_format("r16f")]] RWTexture2D<lpfloat> size0;
[[vk::binding(5)]] [[vk::image_format("r16f")]] RWTexture2D<lpfloat> size1;
[[vk::binding(6)]] [[vk::image_format("r16f")]] RWTexture2D<lpfloat> size2;
[[vk::binding(7)]] [[vk::image_format("r16f")]] RWTexture2D<lpfloat> size3;
[[vk::binding(8)]] [[vk::image_format("r16f")]] RWTexture2D<lpfloat> size4;

[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID, uint2 inGroup : SV_GroupThreadID) {
    XeGTAO_PrefilterDepths16x16(id, inGroup, consts, depths, nearest, size0, size1, size2, size3, size4);
}
#elif PASS == 1
[[vk::binding(9)]] Texture2D<lpfloat> near_;
[[vk::binding(4)]] [[vk::image_format("r8ui")]] RWTexture2D<uint> found;
[[vk::binding(5)]] [[vk::image_format("r8")]] RWTexture2D<unorm float> foundEdges;

[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
    uint     index = HilbertIndex(id.x % 64, id.y % 64) + 288 * (consts.NoiseIndex % 64);
    lpfloat2 noise = lpfloat2(frac(0.5 + index * float2(0.75487766624669276005, 0.5698402909980532659114)));
    XeGTAO_MainPass(id, SLICES, 3, noise, lpfloat3(0, 0, 0), consts, near_, nearest, found, foundEdges);
}
#elif PASS == 2
[[vk::binding(4)]] [[vk::image_format("r8ui")]] RWTexture2D<uint> smooth;

[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) { XeGTAO_Denoise(id * uint2(2, 1), consts, term, edges, nearest, smooth, consts.Padding0 > 0.5); }
#elif PASS == 4
[[vk::binding(4)]] [[vk::image_format("r32f")]] RWTexture2D<float> small;

[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
    uint2 size;
    depths.GetDimensions(size.x, size.y);
    small[id] = depths[min(id * 2, size - 1)];
}
#else
[[vk::binding(4)]] [[vk::image_format("rg16f")]] RWTexture2D<float2> result;

[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
    result[id] = float2(term[id] / 255.0, depths[id]);
}
#endif
