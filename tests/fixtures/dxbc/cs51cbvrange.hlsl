/* SM 5.1 constant-buffer ranges (fxc cs_5_1): one of three registers and one
 * of twenty indexed at run time, one unbounded (binding tier 3) */
struct Item { float4 a; uint4 b[4]; };
cbuffer Root : register(b0) { uint first; };
ConstantBuffer<Item> three[3] : register(b1);
#ifndef TIER2
ConstantBuffer<Item> twenty[20] : register(b2, space2);
ConstantBuffer<Item> many[] : register(b0, space1);
#endif
RWByteAddressBuffer result : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint4 v = three[2].b[1] + three[NonUniformResourceIndex(id.x % 3)].b[id.x & 3];
#ifndef TIER2
    v += asuint(many[NonUniformResourceIndex(first + id.x)].a) + many[5].b[id.x & 3];
    v += twenty[19].b[1] + twenty[NonUniformResourceIndex(id.x)].b[2];
#endif
    result.Store4(id.x * 16, v);
}
