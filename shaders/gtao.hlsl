// Ambient occlusion for each pixel by XeGTAO of Intel. One file for its passes: PASS is 0 for depths at several sizes, 1 for the search, 2 for smoothing, 3 for what mesh.frag reads. 4 comes before
// all others if only every fourth pixel is worked out.
#define VA_SATURATE saturate
#if PASS == 0
#define XE_GTAO_USE_HALF_FLOAT_PRECISION 0  // it writes into pictures, which have to be declared like the numbers
#endif
#define XE_GTAO_GENERATE_NORMALS_INPLACE
#include "XeGTAO.h"
#include "XeGTAO.hlsli"

#if PASS == 3
struct Before {
    float4x4 back;   // from this picture to the last one, in both as x, y and depth of the projection
    float2   pixel, depth;  // size of one; distance = depth.y / (that of the projection + depth.x)
    float    known;  // 1 if there is a last picture
    float3   none;
};
[[vk::push_constant]] ConstantBuffer<Before> consts;
#else
[[vk::push_constant]] ConstantBuffer<GTAOConstants> consts;
#endif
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
[[vk::binding(4)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> result;  // open part of the sky, distance, how many pictures are in it
[[vk::binding(9)]] Texture2D<float4> last;

// The search looks elsewhere in each picture. Its spots are so wide that the mixing of whole pictures takes them for something new, so they are averaged here.
[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
    int2 size;
    term.GetDimensions(size.x, size.y);
    if (any(int2(id) >= size)) return;
    float open = term[id] / 255.0, away = depths[id], count = 0.0;
    if (consts.known > 0.5) {
        float4 there = mul(consts.back, float4((id + 0.5) * consts.pixel * 2.0 - 1.0, consts.depth.y / away - consts.depth.x, 1.0));
        float2 at = (there.xy / there.w * 0.5 + 0.5) * size - 0.5;
        if (there.w > 0.0 && all(at > -1.0) && all(at < size)) {
            float  distance = consts.depth.y / (there.z / there.w + consts.depth.x), total = 0.0;
            int2   first = int2(floor(at));
            float2 f = at - first, old = 0.0;
            for (int i = 0; i < 4; ++i) {
                int2   to = int2(i & 1, i >> 1);
                float4 h  = last[clamp(first + to, 0, size - 1)];
                float  w  = (to.x ? f.x : 1.0 - f.x) * (to.y ? f.y : 1.0 - f.y) * saturate(2.0 - abs(h.g - distance) / (0.02 * distance + 0.005));
                old += h.rb * w, total += w;
            }
            if (total > 0.05) {
                old /= total;
                // Something may have moved: it has to be about what is found around it now.
                float mean = 0.0, square = 0.0;
                for (int y = -2; y <= 2; y += 2) for (int x = -2; x <= 2; x += 2) {
                    float v = term[clamp(int2(id) + int2(x, y), 0, size - 1)] / 255.0;
                    mean += v, square += v * v;
                }
                mean /= 9.0;
                float spread = 2.0 * sqrt(max(square / 9.0 - mean * mean, 0.0)) + 0.06, kept = clamp(old.x, mean - spread, mean + spread);
                count = min(old.y * (1.0 - saturate(abs(kept - old.x) * 8.0)) + 1.0, 24.0);
                open  = lerp(kept, open, 1.0 / (count + 1.0));
            }
        }
    }
    result[id] = float4(open, away, count, 0.0);
}
#endif
