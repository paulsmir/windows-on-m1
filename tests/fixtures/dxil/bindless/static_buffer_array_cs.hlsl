/* a raw buffer range indexed by constants only (dxc cs_6_0 main) */
ByteAddressBuffer raw[4] : register(t0);
RWByteAddressBuffer result : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) { result.Store4(id.x * 16, raw[1].Load4(id.x * 16) + raw[3].Load4(id.x * 16)); }
