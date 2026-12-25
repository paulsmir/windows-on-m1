/* raw and structured buffer arrays that fit the slots, indexed at run time
 * (dxc cs_6_0 main) */
struct Item { float4 a; uint4 b; };
ByteAddressBuffer raw[4] : register(t2, space0);
StructuredBuffer<Item> items[5] : register(t0, space1);
cbuffer Root : register(b0) { uint first; };
RWByteAddressBuffer result : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint bytes, count, stride;
    raw[first].GetDimensions(bytes);
    items[NonUniformResourceIndex(id.x % 5)].GetDimensions(count, stride);
    Item i = items[NonUniformResourceIndex(id.x % 5)][id.x];
    result.Store4(id.x * 48, asuint(i.a));
    result.Store4(id.x * 48 + 16, i.b + raw[first].Load4(id.x * 16) + raw[3].Load(4));
    result.Store4(id.x * 48 + 32, uint4(bytes, count, stride, raw[NonUniformResourceIndex(id.x & 3)].Load(id.x * 4)));
}
