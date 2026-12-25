/* SM 6.6 dynamic resources: every descriptor class straight from the heaps
 * (dxc cs_6_6 main) */
struct Item { float4 a; uint b; };
struct Index { uint tex, cube, buf, raw, typed, rwtex, rwbuf, counter, cb, samp; };
ConstantBuffer<Index> index : register(b0);
RWByteAddressBuffer result : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    Texture2D<float4> tex = ResourceDescriptorHeap[index.tex];
    TextureCubeArray<float4> cube = ResourceDescriptorHeap[index.cube];
    StructuredBuffer<Item> buf = ResourceDescriptorHeap[index.buf];
    ByteAddressBuffer raw = ResourceDescriptorHeap[NonUniformResourceIndex(index.raw + id.x)];
    Buffer<float4> typed = ResourceDescriptorHeap[index.typed];
    RWTexture2D<float4> rwtex = ResourceDescriptorHeap[index.rwtex];
    RWStructuredBuffer<Item> rwbuf = ResourceDescriptorHeap[index.rwbuf];
    RWStructuredBuffer<uint> counted = ResourceDescriptorHeap[index.counter];
    ConstantBuffer<Item> cb = ResourceDescriptorHeap[index.cb + (id.x & 1)];
    SamplerState samp = SamplerDescriptorHeap[index.samp];
    float2 uv = id.xy / 8.0;
    float4 c = tex.SampleLevel(samp, uv, 0) + cube.SampleLevel(samp, float4(uv, 1, 1), 0) + buf[id.x].a + typed[id.x] + cb.a;
    c += rwtex[id.xy];
    rwtex[id.xy] = c;
    Item item = rwbuf[id.x];
    item.b += raw.Load(id.x * 4) + cb.b;
    rwbuf[id.x] = item;
    uint n = counted.IncrementCounter();
    counted[n] = id.x;
    InterlockedAdd(rwbuf[0].b, 1);
    uint w, h;
    tex.GetDimensions(w, h);
    result.Store4(id.x * 16, uint4(asuint(c.x), asuint(c.y), w + h, n));
}
