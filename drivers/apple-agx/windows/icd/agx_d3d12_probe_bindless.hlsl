/* Descriptor arrays indexed at run time (agx_d3d12_probe_bindless.h). Entry points: RANGES (binding tier 1), HEAPCBV and
 * WIDE (tier 3), DIRECT (SM 6.6), MANY (tier 2), ARRAYS. Four uint4 per thread go to u0. Sizes are asked for with one index
 * for all threads: WARP answers a non-uniform one with the size that thread 0 names. Build lines: agx_d3d12_probe_bindless.build.txt */
struct Item { uint4 a, b; };
struct Rows { uint4 r[32]; };
cbuffer Root : register(b0) { uint first; };
RWByteAddressBuffer result : register(u0);
void store(uint id, uint4 a, uint4 b, uint4 c, uint4 d) {
    result.Store4(id * 64, a); result.Store4(id * 64 + 16, b); result.Store4(id * 64 + 32, c); result.Store4(id * 64 + 48, d);
}
#if defined(RANGES)
ByteAddressBuffer raw[4] : register(t2, space0);
StructuredBuffer<Item> items[5] : register(t0, space1);
ConstantBuffer<Rows> three[3] : register(b1, space0);
[numthreads(8, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {
    const uint id = t.x;
    uint bytes, count, stride;
    raw[first].GetDimensions(bytes);
    items[first + 2].GetDimensions(count, stride);
    store(id, raw[first].Load4(id * 16), items[NonUniformResourceIndex(id % 5)][id & 7].b,
          three[NonUniformResourceIndex(id % 3)].r[(id * 3) & 15],
          uint4(bytes, count, stride, raw[NonUniformResourceIndex(id & 3)].Load(id * 4)));
}
#elif defined(HEAPCBV)
ConstantBuffer<Rows> many[] : register(b0, space1);
ConstantBuffer<Rows> twenty[20] : register(b2, space2);
[numthreads(8, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {
    const uint id = t.x;
    store(id, many[NonUniformResourceIndex(first + id)].r[(id * 3) & 15], twenty[NonUniformResourceIndex(id * 2 + 5)].r[id],
          twenty[19].r[2] + many[5].r[1], many[NonUniformResourceIndex(first + id)].r[16 + id]); /* past the view: 0 */
}
#elif defined(WIDE)
struct Wide { uint64_t2 q[8]; uint a; uint64_t b; row_major uint3x3 m; uint3 v; uint w; };
ConstantBuffer<Wide> many[] : register(b0, space1);
uint4 words(uint64_t2 v) { return uint4((uint)v.x, (uint)(v.x >> 32), (uint)v.y, (uint)(v.y >> 32)); }
[numthreads(8, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {
    const uint id = t.x, n = NonUniformResourceIndex(first + id);
    store(id, words(many[n].q[id]), uint4(many[n].a, (uint)many[n].b, (uint)(many[n].b >> 32), many[n].w),
          uint4(many[n].m[id % 3], many[n].v.y), words(many[n].q[(id * 5) & 7]));
}
#elif defined(MANY) || defined(ARRAYS)
#define TEN(h, t) M(h##t##0) M(h##t##1) M(h##t##2) M(h##t##3) M(h##t##4) M(h##t##5) M(h##t##6) M(h##t##7) M(h##t##8) M(h##t##9)
#define FIFTY(h) TEN(h, 0) TEN(h, 1) TEN(h, 2) TEN(h, 3) TEN(h, 4)
#define HUNDRED(h) FIFTY(h) TEN(h, 5) TEN(h, 6) TEN(h, 7) TEN(h, 8) TEN(h, 9)
#if defined(MANY)
/* 304 buffers, each declared by itself: t100-t403 */
#define M(n) ByteAddressBuffer b##n : register(t##n, space3);
HUNDRED(1) HUNDRED(2) HUNDRED(3) M(400) M(401) M(402) M(403)
#undef M
#define M(n) result.Store((n - 100) * 4, b##n.Load(first * 4));
[numthreads(1, 1, 1)] void main() { HUNDRED(1) HUNDRED(2) HUNDRED(3) M(400) M(401) M(402) M(403) }
#else
/* 80 local arrays written and read at run-time indices: x0-x79 in DXBC */
#define EIGHTY TEN(1, 0) TEN(1, 1) TEN(1, 2) TEN(1, 3) TEN(1, 4) TEN(1, 5) TEN(1, 6) TEN(1, 7)
[numthreads(8, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {
    const uint id = t.x;
#define M(n) uint a##n[4] = {n << 16 | id, n << 16 | 100 + id, n << 16 | 200 + id, n << 16 | 300 + id}; a##n[(id + n) & 3] += 0x1000;
    EIGHTY
#undef M
#define M(n) result.Store((id * 80 + n - 100) * 4, a##n[(id + first) & 3]);
    EIGHTY
}
#endif
#elif defined(DIRECT)
[numthreads(8, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {
    const uint id = t.x;
    ByteAddressBuffer raw = ResourceDescriptorHeap[NonUniformResourceIndex(first + (id & 1))];
    StructuredBuffer<Item> items = ResourceDescriptorHeap[NonUniformResourceIndex(4 + id % 5)];
    ConstantBuffer<Rows> rows = ResourceDescriptorHeap[NonUniformResourceIndex(32 + first + id)];
    uint bytes, count, stride;
    ByteAddressBuffer one = ResourceDescriptorHeap[first];
    StructuredBuffer<Item> two = ResourceDescriptorHeap[first + 5];
    one.GetDimensions(bytes);
    two.GetDimensions(count, stride);
    store(id, raw.Load4(id * 16), items[id & 7].b, rows.r[(id * 3) & 15], uint4(bytes, count, stride, raw.Load(id * 4)));
}
#endif
