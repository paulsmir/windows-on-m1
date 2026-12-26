// D3D12 SRV2 probe: buffer views that start between two multiples of 16 bytes.
// fxc /enable_unbounded_descriptor_tables /T cs_5_1 /E main /Vn g_agx_d3d12_probe_cs_srv2 /Fh agx_d3d12_probe_cs_srv2.h
// dxc -T cs_6_0 -E main -Vn g_agx_d3d12_probe_cs_srv2_dxil -Fh agx_d3d12_probe_cs_srv2_dxil.h
Buffer<uint> typed4 : register(t0);           // R32_UINT, byte 20
Buffer<uint2> typed8 : register(t1);          // R32G32_UINT, byte 24
Buffer<uint3> typed12 : register(t2);         // R32G32B32_UINT, byte 12
Buffer<uint> typed2 : register(t3);           // R16_UINT, byte 6
StructuredBuffer<uint3> high : register(t17); // stride 12, byte 60: past the slots SRV-1 reads as storage buffers
StructuredBuffer<uint3> table_views[] : register(t0, space1); // chosen by a root constant
RWByteAddressBuffer output : register(u0);
RWBuffer<uint> write4 : register(u1);         // R32_UINT, 4 bytes past a multiple of 16
RWBuffer<uint2> write8 : register(u2);        // R32G32_UINT, 8 bytes past a multiple of 16
cbuffer Root : register(b0) { uint pick; };

[numthreads(32, 1, 1)]
void main(uint i : SV_GroupIndex)
{
    const uint at = i * 64;
    output.Store(at, typed4[i]);
    output.Store2(at + 4, typed8[i]);
    output.Store3(at + 12, typed12[i]);
    output.Store(at + 24, typed2[i]);
    output.Store3(at + 28, high[i]);
    output.Store3(at + 40, table_views[pick][i]);
    write4[i] = 0xB0000000 + i;
    write8[i] = uint2(0xC0000000 + i, 0xD0000000 + i);
    output.Store(at + 52, write4[i]);
}
