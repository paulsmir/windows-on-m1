// D3D12 SRV1 probe: raw and structured buffer SRVs, inside, across and past the end of the view, and null views.
// fxc /T cs_5_0 /E main /Vn g_agx_d3d12_probe_cs_srv1 /Fh agx_d3d12_probe_cs_srv1.h
// dxc -T cs_6_0 -E main -Vn g_agx_d3d12_probe_cs_srv1_dxil -Fh agx_d3d12_probe_cs_srv1_dxil.h
struct S20 { uint a; uint4 v; };              // stride 20: v lies at 4, not 16-byte aligned
ByteAddressBuffer raw : register(t0);         // view with an offset, 37 words
StructuredBuffer<uint3> s12 : register(t1);   // stride 12, offset 5 elements, 9 elements
StructuredBuffer<S20> s20 : register(t2);     // offset 7 elements, 6 elements
ByteAddressBuffer raw_null : register(t3);
StructuredBuffer<S20> s20_null : register(t4);
RWByteAddressBuffer output : register(u0);
cbuffer Root : register(b0) { uint raw_base; uint raw_step; uint base12; uint base20; uint slot; };

[numthreads(64, 1, 1)]
void main(uint i : SV_GroupIndex)
{
    const uint off = raw_base + raw_step * i, i12 = base12 + i, i20 = base20 + i, at = (slot * 64 + i) * 128;
    const S20 e = s20[i20], n = s20_null[i];
    output.Store4(at, raw.Load4(off));
    output.Store3(at + 16, raw.Load3(off));
    output.Store(at + 28, raw.Load(off));
    output.Store3(at + 32, s12[i12]);
    output.Store(at + 44, e.a);
    output.Store4(at + 48, e.v);
    output.Store4(at + 64, raw_null.Load4(off));
    output.Store(at + 80, n.a);
    output.Store4(at + 84, n.v);
    output.Store2(at + 100, raw.Load2(off));
    output.Store(at + 108, s20[i20].v[i & 3]);
    uint bytes, count12, stride12, null_bytes, null_count, null_stride;
    raw.GetDimensions(bytes);
    s12.GetDimensions(count12, stride12);
    raw_null.GetDimensions(null_bytes);
    s20_null.GetDimensions(null_count, null_stride);
    output.Store4(at + 112, uint4(bytes, count12, null_bytes, null_count));
}
