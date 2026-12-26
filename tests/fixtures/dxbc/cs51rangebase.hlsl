// Ranges at run-time indices beside neighbours of other kinds. fxc: /T cs_5_1 /enable_unbounded_descriptor_tables /E main (cs51rangebase.dxbc)
struct Item { uint4 a, b; };
struct Rows { uint4 r[16]; };
cbuffer Root : register(b0) { uint back; };
cbuffer Near : register(b4000) { uint4 near[16]; };
StructuredBuffer<uint4> lead : register(t1000);
StructuredBuffer<Item> items[5] : register(t1003);
ByteAddressBuffer raw[4] : register(t2009);
ByteAddressBuffer open[] : register(t5000, space1);
Texture2D<uint4> tex[3] : register(t3014);
ConstantBuffer<Rows> rows[3] : register(b4004);
RWByteAddressBuffer result : register(u0);
[numthreads(3, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {
    const uint id = t.x, i = NonUniformResourceIndex(id + back);
    uint n, stride, w, h, l;
    items[i].GetDimensions(n, stride);
    tex[i].GetDimensions(0, w, h, l);
    result.Store4(id * 80, items[i][id].b);
    result.Store4(id * 80 + 16, raw[i].Load4(id * 16));
    result.Store4(id * 80 + 32, rows[i].r[id]);
    result.Store4(id * 80 + 64, open[i].Load4(id * 16));
    result.Store4(id * 80 + 48, uint4(n, w, l, lead[id].x + near[id].y));
}
