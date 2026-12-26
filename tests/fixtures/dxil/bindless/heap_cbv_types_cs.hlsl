/* binding tier 3: every scalar size a heap constant buffer load can have
 * (dxc cs_6_2 -enable-16bit-types main) */
struct Item {
    uint16_t3 s; float16_t h; uint16_t t; float3 f; float16_t4 m[3]; int64_t l; uint64_t2 q;
    row_major float3x3 r; float16_t2x3 hm; uint e[2];
};
ConstantBuffer<Item> many[] : register(b0, space1);
cbuffer Root : register(b0) { uint first; };
RWByteAddressBuffer result : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint n = NonUniformResourceIndex(first + id.x);
    uint4 v = uint4(many[n].s, many[n].t);
    v += asuint(float4(many[n].f, many[n].h));
    v += asuint((float4)many[n].m[id.x % 3]);
    v.xy += uint2(many[n].l, many[n].l >> 32);
    v += uint4(many[n].q, many[n].q >> 32);
    v.xyz += asuint(many[n].r[id.x % 3]);
    v.xyz += asuint((float3)many[n].hm[id.x & 1]);
    v.w += many[n].e[id.x & 1];
    result.Store4(id.x * 16, v);
}
