/* every kind of descriptor array of tier 2, indexed at run time, beside
 * single registers (dxc cs_6_0 main) */
struct Item { float4 a; uint4 b; };
ConstantBuffer<Item> cb[3] : register(b1);
cbuffer Root : register(b0) { uint first; };
StructuredBuffer<uint> one : register(t0);
StructuredBuffer<uint> some[3] : register(t1);
Buffer<uint4> typed[3] : register(t4);
Texture2D<float4> tex[3] : register(t7);
RWStructuredBuffer<uint> out0 : register(u0);
RWStructuredBuffer<uint> outs[3] : register(u1);
RWStructuredBuffer<uint> counted[2] : register(u4);
RWTexture2D<float4> images[2] : register(u6);
RWByteAddressBuffer raws[2] : register(u8);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint n = NonUniformResourceIndex((first + id.x) % 3);
    uint v = one[id.x] + some[n][id.x] + typed[n][id.x].y + cb[n].b.z + (uint)(tex[n].Load(int3(id.xy, 0)).x * 255);
    out0[id.x] = v;
    outs[n][id.x] = v + 1;
    InterlockedAdd(outs[first][0], v);
    counted[first][counted[first].IncrementCounter()] = v;
    images[first][id.xy] = v / 255.0;
    uint old;
    raws[id.x & 1].InterlockedAdd(4 * id.x, v, old);
}
