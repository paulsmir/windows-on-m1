/* binding tier 3: an unbounded CBV range and one above 14 registers
 * (dxc cs_6_0 main) */
struct Item { float4 a; uint4 b; float4x4 m; float2 t[3]; };
ConstantBuffer<Item> many[] : register(b0, space1);
ConstantBuffer<Item> twenty[20] : register(b0, space2);
cbuffer Root : register(b0) { uint first; };
RWByteAddressBuffer result : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    ConstantBuffer<Item> i = many[NonUniformResourceIndex(first + id.x)];
    result.Store4(id.x * 32, asuint(i.a + mul(i.m, float4(1, 2, 3, id.x)) + i.t[id.x % 3].xyxy));
    result.Store4(id.x * 32 + 16, i.b + twenty[19].b + twenty[id.x].b);
}
