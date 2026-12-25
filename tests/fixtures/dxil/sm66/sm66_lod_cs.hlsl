/* SM 6.6 CalculateLevelOfDetail in compute: refused, not approximated (dxc cs_6_6 main) */
Texture2D<float4> tex : register(t0);
SamplerState samp : register(s0);
RWByteAddressBuffer result : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
    result.Store(index * 4, asuint(tex.CalculateLevelOfDetail(samp, float2(id.xy) * 0.125)));
}
