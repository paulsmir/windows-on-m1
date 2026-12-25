/* Descriptor arrays indexed at run time: what a texture reports about itself (one array in slots, one in the heap) and an
 * index past the end of a constant buffer array. range_queries_cs.dxil: dxc cs_6_0; cs51rangequeries.dxbc: fxc cs_5_1
 * /enable_unbounded_descriptor_tables */
struct Rows { uint4 r[32]; };
cbuffer Root : register(b0) { uint first; };
Texture2D<uint4> slots[4] : register(t0);
Texture2D<uint4> heap[] : register(t0, space1);
ConstantBuffer<Rows> three[3] : register(b1);
RWByteAddressBuffer result : register(u0);
[numthreads(8, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {
    const uint id = t.x;
    uint3 a, b;
    slots[NonUniformResourceIndex(id & 3)].GetDimensions(0, a.x, a.y, a.z);
    heap[NonUniformResourceIndex(first + id)].GetDimensions(0, b.x, b.y, b.z);
    result.Store4(id * 48, uint4(a, 0));
    result.Store4(id * 48 + 16, uint4(b, 0));
    result.Store4(id * 48 + 32, three[NonUniformResourceIndex(first + id)].r[1]);
}
