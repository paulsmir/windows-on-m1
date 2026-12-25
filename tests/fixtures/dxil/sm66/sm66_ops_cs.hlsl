/* SM 6.6 without a cap of its own: WaveSize, derivatives and implicit-lod
 * sampling in compute, pack/unpack, float exchange and bitwise compares
 * (dxc cs_6_6 main) */
Texture2D<float4> tex : register(t0);
SamplerState samp : register(s0);
RWByteAddressBuffer result : register(u0);
RWStructuredBuffer<float> f : register(u1);
groupshared float shared_float;
[WaveSize(32)]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
    float2 uv = float2(id.xy) * float2(0.125, 0.25);
    float4 c = tex.Sample(samp, uv);
    float4 biased = tex.SampleBias(samp, uv, 1.0);
    uint4 u = unpack_u8u32(id.x * 0x01010101u);
    int4 s = unpack_s8s32(0x80ff7f01u + id.x);
    uint packed = pack_u8(u) ^ pack_s8(s) ^ pack_clamp_u8(s) ^ pack_clamp_s8(s);
    float old;
    InterlockedExchange(f[0], uv.x, old);
    InterlockedCompareStoreFloatBitwise(f[1], 0.0, uv.y);
    float old2;
    InterlockedCompareExchangeFloatBitwise(f[2], 0.0, uv.y, old2);
    InterlockedExchange(shared_float, uv.x, old2);
    result.Store4(index * 32, asuint(float4(ddx(uv.x), ddy(uv.y), ddx_fine(uv.x * uv.x), biased.y)));
    result.Store4(index * 32 + 16, uint4(packed, asuint(c.x), asuint(old + old2), WaveGetLaneCount()));
}
