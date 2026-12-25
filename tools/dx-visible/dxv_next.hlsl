/* dx-visible, the cases "next-": shaders of dxv_next.c; dxv_next_shaders.h is
 * made from this file by build-next-shaders.ps1. Every result is exact by the
 * specification: integers, texels of one-coloured levels, small whole floats. */
struct Rows { uint4 v[4]; };
struct Item { uint4 a; uint b; };
cbuffer Root : register(b0) { uint cbvs, texture_at, mips, items, raw, typed, image, sampler_at; };
RWByteAddressBuffer result : register(u0);
ConstantBuffer<Rows> table[] : register(b0, space1);
Texture2D<uint> bound : register(t0, space2);

[numthreads(64, 1, 1)]
void tier3(uint i : SV_DispatchThreadID) {
    result.Store4(i * 16, table[NonUniformResourceIndex(i * 7 % 20)].v[i & 3]);
}

[numthreads(64, 1, 1)]
void barriers(uint i : SV_DispatchThreadID) {
    result.Store(i * 4, result.Load(i * 4) * 3 + bound[uint2(i & 15, i >> 4)] + i);
}

#if __SHADER_TARGET_MINOR >= 6
[numthreads(64, 1, 1)]
void heap(uint i : SV_DispatchThreadID) {
    Texture2D<uint> t = ResourceDescriptorHeap[texture_at];
    Texture2D<float4> m = ResourceDescriptorHeap[mips];
    StructuredBuffer<Item> s = ResourceDescriptorHeap[items];
    ByteAddressBuffer r = ResourceDescriptorHeap[raw];
    Buffer<uint> b = ResourceDescriptorHeap[typed];
    RWTexture2D<uint> w = ResourceDescriptorHeap[image];
    ConstantBuffer<Rows> c = ResourceDescriptorHeap[NonUniformResourceIndex(cbvs + i % 20)];
    SamplerState p = SamplerDescriptorHeap[sampler_at];
    uint2 at = uint2(i & 15, i >> 4), size;
    uint3 level = uint3(m.SampleLevel(p, 0.5, i & 7).rgb * 255 + 0.5);
    m.GetDimensions(size.x, size.y);
    w[at] = w[at] + i + t[at];
    result.Store4(i * 32, uint4(t[at], s[i].a.y + s[i].b, r.Load(i * 4), b[i]));
    result.Store4(i * 32 + 16, uint4(c.v[i & 3].z, level.x | level.y << 8 | level.z << 16, size.x + size.y, w[at]));
}

void quad(uint index, uint2 p, uint group) {
    Texture2D<float4> m = ResourceDescriptorHeap[mips];
    SamplerState s = SamplerDescriptorHeap[sampler_at];
    float2 f = p, uv = f * exp2(group) / 128;
    float a = f.x * f.x + 3 * f.y * f.y;
    uint3 plain = uint3(m.Sample(s, uv).rgb * 255 + 0.5), biased = uint3(m.SampleBias(s, uv, 1).rgb * 255 + 0.5);
    uint at = (group * 64 + index) * 32;
    result.Store4(at, asuint(int4(ddx_coarse(a), ddy_coarse(a), ddx_fine(f.x * f.y), ddy_fine(f.x * f.y))));
    result.Store4(at + 16, uint4(plain.x | plain.y << 8 | plain.z << 16, biased.x | biased.y << 8 | biased.z << 16,
                                 IsHelperLane(), QuadReadAcrossDiagonal(index)));
}
[numthreads(8, 8, 1)]
void quads(uint index : SV_GroupIndex, uint3 thread : SV_GroupThreadID, uint3 group : SV_GroupID) { quad(index, thread.xy, group.x); }
/* a group of one dimension: a quad is four consecutive threads, 0 1 over 2 3 */
[numthreads(64, 1, 1)]
void row(uint index : SV_GroupIndex, uint3 group : SV_GroupID) { quad(index, uint2(index & 1, index >> 1 & 1), group.x); }

float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1); }
uint4 ps(float4 position : SV_Position) : SV_Target {
    uint2 at = uint2(position.xy);
    uint tile = at.x / 8 + at.y / 8 * 8;
    Texture2D<uint> t = ResourceDescriptorHeap[texture_at];
    Texture2D<float4> m = ResourceDescriptorHeap[mips];
    SamplerState p = SamplerDescriptorHeap[sampler_at];
    ConstantBuffer<Rows> c = ResourceDescriptorHeap[NonUniformResourceIndex(cbvs + tile % 20)];
    uint3 level = uint3(m.SampleLevel(p, 0.5, tile & 7).rgb * 255 + 0.5);
    return uint4(c.v[tile & 3].x, level.x | level.y << 8 | level.z << 16, t[at & 15], tile);
}
#endif
